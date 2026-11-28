#include "api.h"
#include "appinst.h"
#include "tiny-json.h"
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

struct task {
    int id;
    bool started;
    char url[2049];
    char content_id[APPINST_CONTENT_ID_SIZE];
};
static struct task tasks[32];
static int last_id;
static pthread_mutex_t task_lock = PTHREAD_MUTEX_INITIALIZER;

static void reply(sb_Stream *stream, int status, const char *reason, const char *body)
{
    sb_send_status(stream, status, reason);
    sb_send_header(stream, "Content-Type", "application/json");
    sb_send_header(stream, "Access-Control-Allow-Origin", "*");
    sb_send_header(stream, "Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    sb_send_header(stream, "Access-Control-Allow-Headers", "Content-Type");
    sb_write(stream, body, strlen(body));
}

static bool valid_url(const char *url)
{
    const char *host;
    if (strncasecmp(url, "http://", 7) == 0)
        host = url + 7;
    else if (strncasecmp(url, "https://", 8) == 0)
        host = url + 8;
    else
        return false;
    if (!*host || strcspn(host, "/?#") == 0 || strlen(url) >= sizeof(tasks[0].url))
        return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
        if (*p <= ' ' || *p == 127 || *p == '\\')
            return false;
    return true;
}

static void register_task(sb_Stream *stream, const json_t *request)
{
    const json_t *type = json_getProperty(request, "type");
    const json_t *packages = json_getProperty(request, "packages");
    const json_t *piece = packages && json_getType(packages) == JSON_ARRAY
                        ? json_getChild(packages) : NULL;
    if (!type || json_getType(type) != JSON_TEXT || strcmp(json_getValue(type), "direct") ||
        !piece || json_getSibling(piece) || json_getType(piece) != JSON_TEXT ||
        !valid_url(json_getValue(piece)) || json_getProperty(request, "ssl_verify")) {
        reply(stream, 400, "Bad Request",
              "{\"status\":\"fail\",\"error\":\"Expected one direct HTTP(S) package URL using system TLS settings\"}");
        return;
    }
    /* Preserve all pending registrations. Reuse the oldest submitted slot
       only when the table fills. IDs stay unique for the entire session. */
    struct task *slot = NULL;
    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); ++i) {
        if (!tasks[i].id) {
            slot = &tasks[i];
            break;
        }
        if (tasks[i].started && (!slot || tasks[i].id < slot->id))
            slot = &tasks[i];
    }
    if (!slot || last_id == INT_MAX) {
        reply(stream, 503, "Service Unavailable", "{\"status\":\"fail\",\"error\":\"Task table full\"}");
        return;
    }
    slot->id = ++last_id;
    slot->started = false;
    slot->content_id[0] = 0;
    strcpy(slot->url, json_getValue(piece));
    char result[96];
    snprintf(result, sizeof(result), "{\"status\":\"success\",\"task_id\":%d,\"title\":\"RPI\"}", slot->id);
    reply(stream, 200, "OK", result);
}

enum task_operation { START, UNREGISTER, PROGRESS };

static void installer_error(sb_Stream *stream, int error)
{
    char result[144];
    snprintf(result, sizeof(result),
             "{\"status\":\"fail\",\"error\":\"PS5 installer returned 0x%08X\",\"error_code\":%u}",
             (unsigned)error, (unsigned)error);
    reply(stream, 200, "OK", result);
}

static void task_progress(sb_Stream *stream, const struct task *task)
{
    char result[512];
    if (!task->started || !task->content_id[0]) {
        snprintf(result, sizeof(result),
                 "{\"status\":\"success\",\"state\":\"%s\",\"progress_available\":false,"
                 "\"transferred_total\":0,\"length_total\":0,\"error\":0}",
                 task->started ? "submitted" : "registered");
    } else {
        struct appinst_status status = {0};
        int error = rpi_get_status(task->content_id, &status);
        if (error != 0) {
            installer_error(stream, error);
            return;
        }
        // AppInst supplies a fixed-width state string. Keep it JSON-safe.
        char state[sizeof(status.state) + 1] = {0};
        for (size_t i = 0; i < sizeof(status.state) && status.state[i]; ++i) {
            unsigned char c = status.state[i];
            state[i] = c >= 32 && c <= 126 && c != '"' && c != '\\' ? c : '_';
        }
        snprintf(result, sizeof(result),
                 "{\"status\":\"success\",\"state\":\"%s\",\"progress_available\":true,"
                 "\"error\":%d,\"length_total\":%llu,\"transferred_total\":%llu,"
                 "\"rest_sec_total\":%u,\"promote_progress\":%u,\"local_copy_percent\":%d}",
                 state, status.error.code, (unsigned long long)status.total,
                 (unsigned long long)status.downloaded, status.remaining_seconds,
                 status.promote_percent, status.local_copy_percent);
    }
    reply(stream, 200, "OK", result);
}

static void task_action(sb_Stream *stream, const json_t *request, enum task_operation operation)
{
    const json_t *field = json_getProperty(request, "task_id");
    if (!field || json_getType(field) != JSON_INTEGER) {
        reply(stream, 400, "Bad Request", "{\"status\":\"fail\",\"error\":\"Expected integer task_id\"}");
        return;
    }
    int64_t id = json_getInteger(field);
    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); ++i) {
        struct task *task = &tasks[i];
        if (id <= 0 || task->id != id)
            continue;
        if (operation == PROGRESS) {
            task_progress(stream, task);
            return;
        }
        if (operation == UNREGISTER && task->started) {
            reply(stream, 409, "Conflict", "{\"status\":\"fail\",\"error\":\"Task already submitted to PS5\"}");
            return;
        }
        if (operation == UNREGISTER) {
            task->id = 0;
        } else if (!task->started) {
            int error = rpi_submit(task->url, task->content_id);
            if (error != 0) {
                installer_error(stream, error);
                return;
            }
            task->started = true;
        }
        reply(stream, 200, "OK", "{\"status\":\"success\"}");
        return;
    }
    reply(stream, 404, "Not Found", "{\"status\":\"fail\",\"error\":\"Unknown task_id\"}");
}

int rpi_request(sb_Event *event)
{
    if (event->type != SB_EV_REQUEST)
        return SB_RES_OK;
    sb_Stream *stream = event->stream;
    bool install = strcmp(event->path, "/api/install") == 0;
    enum task_operation operation = START;
    if (strcmp(event->path, "/api/unregister_task") == 0)
        operation = UNREGISTER;
    else if (strcmp(event->path, "/api/get_task_progress") == 0)
        operation = PROGRESS;
    else if (!install && strcmp(event->path, "/api/start_task") != 0) {
        reply(stream, 404, "Not Found", "{\"status\":\"fail\",\"error\":\"Unknown endpoint\"}");
        return SB_RES_OK;
    }
    if (strcmp(event->method, "OPTIONS") == 0) {
        reply(stream, 200, "OK", "{}");
        return SB_RES_OK;
    }
    char query[2049];
    char *body = NULL;
    if (strcmp(event->method, "GET") == 0) {
        if (sb_get_var(stream, "data", query, sizeof(query)) == SB_ESUCCESS)
            body = query;
    } else if (strcmp(event->method, "POST") == 0) {
        if (stream->data_idx && stream->expected_recv_len > stream->data_idx) {
            body = stream->recv_buf.s + stream->data_idx;
            if (memchr(body, 0, stream->expected_recv_len - stream->data_idx))
                body = NULL;
        }
    } else {
        reply(stream, 405, "Method Not Allowed", "{\"status\":\"fail\",\"error\":\"Use GET or POST\"}");
        return SB_RES_OK;
    }
    json_t fields[32];
    const json_t *request = body ? json_create(body, fields, 32) : NULL;
    if (!request) {
        reply(stream, 400, "Bad Request", "{\"status\":\"fail\",\"error\":\"Invalid JSON request\"}");
        return SB_RES_OK;
    }
    pthread_mutex_lock(&task_lock);
    if (install)
        register_task(stream, request);
    else
        task_action(stream, request, operation);
    pthread_mutex_unlock(&task_lock);
    return SB_RES_OK;
}

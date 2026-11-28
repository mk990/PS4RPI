#include "power_api.h"
#include <stdio.h>
#include <string.h>

static bool controller_matches(const char *address, const char *controller_path)
{
    if (!address || !*address)
        return false;

    /* An IPv4 address takes at most 15 bytes, plus an optional CRLF. */
    char controller[18];
    FILE *file = fopen(controller_path, "r");
    if (!file)
        return false;
    size_t length = fread(controller, 1, sizeof(controller), file);
    bool complete = (feof)(file) && !(ferror)(file);
    fclose(file);
    if (!complete)
        return false;
    if (length > 0 && controller[length - 1] == '\n') {
        --length;
        if (length > 0 && controller[length - 1] == '\r')
            --length;
    }
    return length == strlen(address) && memcmp(address, controller, length) == 0;
}

bool power_api_handle(sb_Event *event, const char *controller_path, int (*request_power)(bool restart))
{
    if (event->type != SB_EV_REQUEST)
        return false;
    bool restart = strcmp(event->path, "/api/restart") == 0;
    if (!restart && strcmp(event->path, "/api/shutdown") != 0)
        return false;

    sb_Stream *stream = event->stream;
    char browser_header[2];
    if (strcmp(event->method, "POST") != 0) {
        sb_send_status(stream, 405, "Method Not Allowed");
        sb_send_header(stream, "Allow", "POST");
    /* Browser requests can originate from a page open on the allowed host. */
    } else if (sb_get_header(stream, "Origin", browser_header, sizeof(browser_header)) != SB_ENOTFOUND ||
               sb_get_header(stream, "Sec-Fetch-Site", browser_header, sizeof(browser_header)) != SB_ENOTFOUND ||
               !controller_matches(event->address, controller_path)) {
        sb_send_status(stream, 403, "Forbidden");
    } else {
        int result = request_power(restart);
        sb_send_status(stream, result ? 503 : 202, result ? "Service Unavailable" : "Accepted");
        sb_send_header(stream, "Content-Type", "application/json");
        if (result)
            sb_writef(stream, "{\"status\":\"fail\",\"error_code\":%d}", result);
        else
            sb_writef(stream, "{\"status\":\"success\"}");
    }
    return true;
}

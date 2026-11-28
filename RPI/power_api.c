#include "power_api.h"
#include <stdio.h>
#include <string.h>

static bool authorized(sb_Stream *stream, const char *token_path)
{
    char expected[72] = "Bearer ";
    char supplied[sizeof(expected)];
    char token[68];
    FILE *file = fopen(token_path, "r");
    if (!file)
        return false;
    size_t bytes = fread(token, 1, sizeof(token), file);
    bool end = fgetc(file) == EOF && !(ferror)(file);
    fclose(file);
    if (!end)
        return false;
    if (bytes > 0 && token[bytes - 1] == '\n') {
        --bytes;
        if (bytes > 0 && token[bytes - 1] == '\r')
            --bytes;
    }
    size_t length = 64;
    if (bytes != length)
        return false;
    for (size_t i = 0; i < length; ++i)
        if (!token[i] || !strchr("0123456789abcdefABCDEF", token[i]))
            return false;
    memcpy(expected + 7, token, length);
    if (sb_get_header(stream, "Authorization", supplied, sizeof(supplied)) != SB_ESUCCESS ||
        strlen(supplied) != 7 + length)
        return false;
    unsigned difference = 0;
    for (size_t i = 0; i < 7 + length; ++i)
        difference |= (unsigned char)expected[i] ^ (unsigned char)supplied[i];
    return difference == 0;
}

bool power_api_handle(sb_Event *event, const char *token_path, int (*request_power)(bool restart))
{
    if (event->type != SB_EV_REQUEST)
        return false;
    bool restart = strcmp(event->path, "/api/restart") == 0;
    if (!restart && strcmp(event->path, "/api/shutdown") != 0)
        return false;

    sb_Stream *stream = event->stream;
    if (strcmp(event->method, "POST") != 0) {
        sb_send_status(stream, 405, "Method Not Allowed");
        sb_send_header(stream, "Allow", "POST");
    } else if (!authorized(stream, token_path)) {
        sb_send_status(stream, 401, "Unauthorized");
        sb_send_header(stream, "WWW-Authenticate", "Bearer");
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

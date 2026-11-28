#include "power_api.h"
#include <string.h>

bool power_api_handle(sb_Event *event, int (*request_power)(bool restart))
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

#include "console_share.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

void KernelPrintOut(const char *format, ...) { (void)format; }
void Notify(const char *format, ...) { (void)format; }
int sceSystemServiceRequestPowerOff(void) { return -1; }
int sceSystemServiceRequestReboot(void) { return -1; }

static int power(bool restart)
{
    puts(restart ? "restart" : "shutdown");
    fflush(stdout);
    return restart ? 0 : -7;
}

static int shared_request(sb_Event *event)
{
    int result;
    if (console_share_handle(event, event->udata, &result))
        return result;
    if (event->type != SB_EV_REQUEST)
        return SB_RES_OK;
    if (!strcmp(event->path, "/api/install"))
        return sb_writef(event->stream, "installer route");
    return sb_send_status(event->stream, 404, "Not Found");
}

int main(int argc, char **argv)
{
    if (argc != 5)
        return 2;
    char port[6];
    snprintf(port, sizeof(port), "%u", 20000 + (unsigned)getpid() % 40000);
    struct console_share share = {argv[1], argv[2], argv[3], argv[4], power};
    sb_Options options = {
        .handler = shared_request, .udata = &share,
        .host = "127.0.0.1", .port = port
    };
    sb_Server *server = sb_new_server(&options);
    if (!server)
        return 1;
    puts(port);
    fflush(stdout);
    while (sb_poll_server(server) == SB_RES_OK)
        usleep(1000);
    sb_close_server(server);
    return 1;
}

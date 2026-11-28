#include "console_share.h"

#include <stdio.h>
#include <orbis/libkernel.h>
#include <unistd.h>

void KernelPrintOut(const char *format, ...) { (void)format; }
void Notify(const char *format, ...) { (void)format; }
uint32_t sceKernelLoadStartModule(const char *path, size_t size, const void *args,
                                 uint32_t flags, void *options, void *result)
{
    return (uint32_t)-1;
}
int sceKernelDlsym(int module, const char *name, void **address) { return -1; }

static int power(bool restart)
{
    puts(restart ? "restart" : "shutdown");
    fflush(stdout);
    return restart ? 0 : -7;
}

int main(int argc, char **argv)
{
    if (argc != 6)
        return 2;
    char port[6];
    snprintf(port, sizeof(port), "%u", 20000 + (unsigned)getpid() % 40000);
    struct console_share share = {argv[1], argv[2], argv[3], argv[4], argv[5], power};
    sb_Options options = {
        .handler = console_share_request, .udata = &share,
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

#include "api.h"
#include "appinst.h"
#include <assert.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

void KernelPrintOut(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
}

static int initialize(void)
{
    return 0;
}

static int submit(struct install_metadata *meta, struct package_info *package,
                  struct playgo_info *playgo)
{
    static int attempts;
    assert(package->content_id[0] == 0 && package->platform == 0);
    assert(playgo->languages[0][0] == 0 && playgo->reserved[809] == 0);
    assert(strcmp(meta->title, "RPI") == 0);
    puts(meta->url);
    fflush(stdout);
    if (attempts++ == 0)
        return -7;
    strcpy(package->content_id, "TEST-CONTENT-ID");
    return 0;
}

static int get_status(const char *content_id, struct appinst_status *status)
{
    static unsigned polls;
    assert(strcmp(content_id, "TEST-CONTENT-ID") == 0);
    if (polls++ == 0)
        return -9;
    strcpy(status->state, "downloading");
    status->downloaded = UINT64_C(5000000000);
    status->total = UINT64_C(9000000000);
    status->remaining_seconds = 40;
    status->promote_percent = 8;
    status->local_copy_percent = 30;
    return 0;
}

static int resolve(int module, const char *name, void *symbol)
{
    assert(module == 1);
    if (!strcmp(name, "sceAppInstUtilInitialize"))
        *(int (**)(void))symbol = initialize;
    else if (!strcmp(name, "sceAppInstUtilInstallByPackage"))
        *(int (**)(struct install_metadata *, struct package_info *, struct playgo_info *))symbol = submit;
    else if (!strcmp(name, "sceAppInstUtilGetInstallStatus"))
        *(int (**)(const char *, struct appinst_status *))symbol = get_status;
    else
        return -2;
    return 0;
}

int main(void)
{
    rpi_init_installer(-3, NULL);
    char content_id[APPINST_CONTENT_ID_SIZE];
    assert(rpi_submit("unused", content_id) == -3);
    rpi_init_installer(1, resolve);
    char port[6];
    snprintf(port, sizeof(port), "%u", 20000 + (unsigned)getpid() % 40000);
    sb_Options options = {
        .handler = rpi_request, .host = "127.0.0.1", .port = port,
        .max_request_size = "65536"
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

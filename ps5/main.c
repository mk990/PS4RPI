#include "api.h"
#include "appinst.h"
#include "power_api.h"
#include <ps5/payload_main.h>
#include <ps5/libkernel.h>
#include <stdarg.h>
#include <stdio.h>

void KernelPrintOut(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
}

static int (*turn_off)(int);
static int (*request_reboot)(int);

static int ps5_power(bool restart)
{
    int (*request)(int) = restart ? request_reboot : turn_off;
    return request ? request(0) : -1;
}

static int ps5_request(sb_Event *event)
{
    if (power_api_handle(event, "/data/rpi-power-token", ps5_power))
        return SB_RES_OK;
    return rpi_request(event);
}

int payload_main(struct payload_args *args)
{
    int module = sceKernelLoadStartModule("/system/common/lib/libSceAppInstUtil.sprx",
                                          0, NULL, 0, NULL, NULL);
    rpi_init_installer(module, args->dlsym);
    int system = sceKernelLoadStartModule("/system/common/lib/libSceSystemService.sprx",
                                         0, NULL, 0, NULL, NULL);
    if (system >= 0) {
        if (args->dlsym(system, "sceSystemStateMgrTurnOff", &turn_off) != 0 || !turn_off) {
            turn_off = NULL;
            if (args->dlsym(system, "sceSystemServiceRequestPowerOff", &turn_off) != 0)
                turn_off = NULL;
        }
        if (args->dlsym(system, "sceSystemServiceRequestReboot", &request_reboot) != 0)
            request_reboot = NULL;
    }
    const sb_Options options = {
        .handler = ps5_request, .port = "12800", .timeout = "30000",
        .max_lifetime = "120000", .max_request_size = "65536"
    };
    sb_Server *server = sb_new_server(&options);
    if (!server)
        return -1;
    int result;
    while ((result = sb_poll_server(server)) == SB_RES_OK)
        sceKernelUsleep(10000);
    sb_close_server(server);
    return result;
}

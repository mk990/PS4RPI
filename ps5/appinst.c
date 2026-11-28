#include "appinst.h"
#include <string.h>

static int (*install_by_package)(struct install_metadata *, struct package_info *,
                                 struct playgo_info *);
static int init_result = -1;
static int (*get_install_status)(const char *, struct appinst_status *);
static int status_result = -1;

int rpi_submit(const char *url, char content_id[APPINST_CONTENT_ID_SIZE])
{
    if (init_result != 0)
        return init_result;
    struct install_metadata metadata = {url, "", "", "", "RPI", ""};
    struct package_info package = {0};
    struct playgo_info playgo = {0};
    int result = install_by_package(&metadata, &package, &playgo);
    if (result == 0) {
        memcpy(content_id, package.content_id, sizeof(package.content_id));
        content_id[APPINST_CONTENT_ID_SIZE - 1] = '\0';
    }
    return result;
}

int rpi_get_status(const char *content_id, struct appinst_status *status)
{
    if (status_result != 0)
        return status_result;
    return get_install_status(content_id, status);
}

void rpi_init_installer(int module, rpi_resolver resolve)
{
    status_result = -1;
    if (module < 0) {
        init_result = module;
        return;
    }
    int (*initialize)(void) = NULL;
    init_result = resolve(module, "sceAppInstUtilInitialize", &initialize);
    if (init_result == 0)
        init_result = resolve(module, "sceAppInstUtilInstallByPackage", &install_by_package);
    if (init_result == 0)
        init_result = initialize && install_by_package ? initialize() : -1;
    if (init_result == 0) {
        get_install_status = NULL;
        status_result = resolve(module, "sceAppInstUtilGetInstallStatus", &get_install_status);
        if (status_result == 0 && !get_install_status)
            status_result = -1;
    }
}

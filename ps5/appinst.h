#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define APPINST_CONTENT_ID_SIZE 48

/* AppInst passes six string pointers, a 48-byte content ID with two output
   integers, and a zero-initialized PlayGo buffer. Keep all storage aligned. */
struct install_metadata {
    const char *url, *extended_url, *scenario, *content_id, *title, *icon;
};
struct package_info {
    char content_id[APPINST_CONTENT_ID_SIZE];
    int content_type, platform;
};
struct playgo_info {
    char languages[30][8], scenarios[64][3], content_ids[64][48];
    uint64_t reserved[810];
};
struct appinst_error_info {
    int32_t code, version;
    char description[512], type[9];
};
struct appinst_status {
    char state[16], source[8];
    uint32_t remaining_seconds;
    uint64_t downloaded, initial_chunk, total;
    uint32_t promote_percent;
    struct appinst_error_info error;
    int32_t local_copy_percent;
    bool copy_only;
};
_Static_assert(sizeof(struct install_metadata) == 48, "AppInst metadata ABI");
_Static_assert(sizeof(struct package_info) == 56, "AppInst output ABI");
_Static_assert(sizeof(struct playgo_info) == 9984, "AppInst PlayGo ABI");
_Static_assert(offsetof(struct appinst_status, downloaded) == 32, "AppInst status byte count");
_Static_assert(offsetof(struct appinst_status, error) == 60, "AppInst status error");
_Static_assert(offsetof(struct appinst_status, local_copy_percent) == 592, "AppInst status copy progress");
_Static_assert(sizeof(struct appinst_status) == 600, "AppInst status ABI");

typedef int (*rpi_resolver)(int module, const char *name, void *symbol);
void rpi_init_installer(int module, rpi_resolver resolve);
int rpi_submit(const char *url, char content_id[APPINST_CONTENT_ID_SIZE]);
int rpi_get_status(const char *content_id, struct appinst_status *status);

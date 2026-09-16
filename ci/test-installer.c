/* Mock the service's raw ABI, independently of our C structure declarations. */
#include "../RPI/installer.c"

static int service_error;
static unsigned progress_calls;
static const uint64_t large_size = UINT64_C(0x123456789a);

void KernelPrintOut(const char* fmt, ...) {}
int sceUserServiceGetForegroundUser(int* user_id) { *user_id = 1; return 0; }
bool pkg_parse_content_id(const char* id, struct pkg_content_info* info) { return true; }

int32_t sceBgftServiceIntDownloadRegisterTask(OrbisBgftDownloadParam* params, OrbisBgftTaskId* id) {
    uint64_t size;
    memcpy(&size, (const uint8_t*)params + 0x60, 8);
    assert(size == large_size); /* Must not truncate at 4 GiB. */
    *id = 28;
    return 0;
}
int32_t sceBgftServiceIntDebugDownloadRegisterPkg(OrbisBgftDownloadParam* params, OrbisBgftTaskId* id) {
    return sceBgftServiceIntDownloadRegisterTask(params, id);
}

static void put32(uint8_t* p, size_t offset, uint32_t value) { memcpy(p + offset, &value, 4); }
static void put64(uint8_t* p, size_t offset, uint64_t value) { memcpy(p + offset, &value, 8); }

int32_t sceBgftServiceDownloadGetProgress(OrbisBgftTaskId id, OrbisBgftTaskProgress* progress) {
    uint8_t wire[0x40] = {0};
    assert(id == 28);
    progress_calls++;
    if (service_error) return service_error;
    put32(wire, 0x00, 0xaabbccdd);
    put32(wire, 0x04, 0x80990015);
    put64(wire, 0x08, large_size);
    put64(wire, 0x10, large_size - 1);
    put64(wire, 0x18, large_size + 2);
    put64(wire, 0x20, large_size - 3);
    put32(wire, 0x28, 4);
    put32(wire, 0x2c, 5);
    put32(wire, 0x30, 6);
    put32(wire, 0x34, 7);
    put32(wire, 0x38, 8);
    put32(wire, 0x3c, 9);
    /* An SDK-sized 48-byte destination overflows here under ASan. */
    memcpy(progress, wire, sizeof(wire));
    return 0;
}

int main(void) {
    s_bgft_initialized = s_app_inst_util_initialized = true;
    int error = 0, id = -1;
    for (int patch = 0; patch < 2; ++patch) {
        assert(bgft_download_register_package_task("IV0001-SFIN00000_00-SFIN000000009400",
            "http://192.168.1.101:12800/static/test.json", "switchfin", NULL,
            "PS4GD", NULL, large_size, patch, &id, &error));
        assert(id == 28);
    }
    struct bgft_download_task_progress_info progress;
    for (int i = 0; i < 1000; ++i) {
        assert(bgft_download_get_task_progress(id, &progress, &error));
        assert(progress.bits == 0xaabbccdd && (uint32_t)progress.error_result == 0x80990015);
        assert(progress.length == large_size && progress.transferred == large_size - 1);
        assert(progress.length_total == large_size + 2 && progress.transferred_total == large_size - 3);
        assert(progress.num_index == 4 && progress.num_total == 5);
        assert(progress.rest_sec == 6 && progress.rest_sec_total == 7);
        assert(progress.preparing_percent == 8 && progress.local_copy_percent == 9);
    }
    service_error = -42;
    assert(!bgft_download_get_task_progress(id, &progress, &error) && error == -42);
    assert(progress.length == large_size); /* Failed reads do not publish garbage. */
    assert(!bgft_download_get_task_progress(-1, &progress, &error));
    assert(!bgft_download_get_task_progress(id, NULL, &error));
    assert(progress_calls == 1001);
    puts("BGFT: 64-byte progress responses, repeated polling, errors and 64-bit package sizes passed");
}

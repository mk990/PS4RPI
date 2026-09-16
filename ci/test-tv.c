#include "../RPI/tv.h"
#include "../RPI/installer.h"

static struct bgft_download_task_progress_info sample;
static bool unavailable, replace_task;
static unsigned calls;

bool bgft_download_get_task_progress(int task_id, struct bgft_download_task_progress_info* out, int* error) {
    calls++;
    if (replace_task) tv_task(44, "New task", "NEW", 100);
    if (unavailable) { *error = -42; return false; }
    *out = sample;
    return true;
}

int main(int argc, char** argv) {
    struct tv_status status;
    tv_poll(1);
    assert(calls == 0);
    tv_network("192.168.1.101", 12800);
    tv_task(32, "Sackboy: A Big Adventure", "UP9000-CUSA18886_00-SACKBOYADVENTURE", UINT64_C(35463495680));
    sample.local_copy_percent = 100;
    tv_poll(10);
    tv_snapshot(&status);
    assert(status.phase == TV_PREPARING && status.total == UINT64_C(35463495680));
    sample.length_total = UINT64_C(35463495680);
    sample.transferred_total = UINT64_C(12100000000);
    tv_poll(13);
    sample.transferred_total += 60 * 1024 * 1024;
    tv_poll(16);
    tv_snapshot(&status);
    assert(status.phase == TV_DOWNLOADING && status.speed == 20 * 1024 * 1024 && status.eta > 0);

    size_t pixels = (size_t)TV_WIDTH * TV_HEIGHT;
    uint32_t* memory = malloc((pixels + 2) * sizeof(*memory));
    assert(memory);
    memory[0] = memory[pixels + 1] = 0x12345678;
    tv_draw(memory + 1, &status);
    if (argc == 2) {
        FILE* fp = fopen(argv[1], "wb");
        assert(fp);
        fprintf(fp, "P6\n%d %d\n255\n", TV_WIDTH, TV_HEIGHT);
        for (size_t i = 1; i <= pixels; ++i) {
            unsigned char rgb[3] = { memory[i] >> 16, memory[i] >> 8, memory[i] };
            assert(fwrite(rgb, 1, 3, fp) == 3);
        }
        fclose(fp);
    }
    tv_action(32, "/api/pause_task");
    unsigned before = calls;
    tv_poll(20);
    assert(calls == before);
    tv_snapshot(&status);
    assert(status.phase == TV_PAUSED && status.speed == 0 && status.eta < 0);
    tv_action(32, "/api/resume_task");
    tv_poll(23);
    tv_snapshot(&status);
    assert(status.speed == 0); /* Do not average speed across the pause. */
    unavailable = true;
    tv_poll(26);
    tv_snapshot(&status);
    assert(strstr(status.detail, "Retrying") && status.speed == 0);
    unavailable = false;
    sample.error_result = (int)0x80848101;
    tv_poll(29);
    tv_action(32, "/api/unregister_task");
    tv_snapshot(&status);
    assert(status.phase == TV_FAILED && status.error == 0x80848101);
    sample.error_result = 0;
    tv_task(33, "Second", "SECOND", sample.length_total);
    sample.transferred_total = sample.length_total;
    tv_poll(32);
    tv_snapshot(&status);
    assert(status.phase == TV_COMPLETE);
    tv_task(34, "Third", "THIRD", 100);
    replace_task = true;
    tv_poll(35);
    tv_snapshot(&status);
    assert(status.task_id == 44 && status.transferred == 0); /* Ignore stale reads. */
    tv_task_error(34, 0x80848101);
    tv_snapshot(&status);
    assert(status.task_id == 44 && status.phase == TV_PREPARING);
    tv_task_error(44, 0x80848101);
    tv_action(44, "/api/unregister_task");
    tv_snapshot(&status);
    assert(status.phase == TV_FAILED && status.error == 0x80848101);
    tv_network("", 12800);
    tv_snapshot(&status);
    assert(!*status.ip);
    memset(status.title, 'W', sizeof(status.title) - 1);
    snprintf(status.detail, sizeof(status.detail), "A long error message with UTF-8: \xc3\xa9 \xe2\x9c\x93");
    for (int phase = TV_READY; phase <= TV_FAILED; ++phase) {
        status.phase = phase;
        status.total = 1;
        status.transferred = UINT64_MAX;
        tv_draw(memory + 1, &status);
        assert(memory[0] == 0x12345678 && memory[pixels + 1] == 0x12345678);
    }
    free(memory);
    puts("TV: progress, speed, pause/resume, errors, stale reads, completion and drawing bounds passed");
}

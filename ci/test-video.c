/* Exercise actual startup/presentation ordering without a PS4 display. */
#include <pthread.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <assert.h>
static FILE* test_fopen(const char* path, const char* mode);
static int test_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
static int test_join(pthread_t, void**);
#define fopen test_fopen
#define pthread_create test_create
#define pthread_join test_join
#include "../RPI/tv_video.c"
#undef fopen
#undef pthread_create
#undef pthread_join

static int fail_stage, iterations, notifications, submits, hides, presentations;
static int closes, releases, joins, creates, draws, hide_failures, submit_failures;
static bool stall, hide_done;
static int64_t last_arg;
static void* allocation;
static void* (*render_loop)(void*);
static FILE* test_fopen(const char* path, const char* mode) {
    assert(!strcmp(path, "/data/rpi-video.log"));
    return NULL; /* A missing log path must not prevent rendering. */
}
void KernelPrintOut(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char message[256]; vsnprintf(message, sizeof(message), fmt, args);
    if (strstr(message, "first frame presented")) presentations++;
    va_end(args);
}
void Notify(const char* fmt, ...) { notifications++; }
void tv_poll(double now) {}
void tv_snapshot(struct tv_status* out) { memset(out, 0, sizeof(*out)); }
void tv_draw(uint32_t* pixels, const struct tv_status* status) {
    assert(pixels == allocation || pixels == (uint32_t*)allocation + (size_t)TV_WIDTH * TV_HEIGHT);
    pixels[0] = 0xff123456;
    draws++;
}
static int test_create(pthread_t* t, const pthread_attr_t* a, void* (*fn)(void*), void* arg) {
    creates++;
    render_loop = fn;
    return fail_stage == 5 ? 12 : 0;
}
static int test_join(pthread_t t, void** result) { joins++; return 0; }
int32_t sceVideoOutOpen(int32_t user, int32_t bus, int32_t i, const void* p) {
    return fail_stage == 1 ? -1 : 42;
}
int32_t sceVideoOutClose(int32_t id) { assert(id == 42); closes++; return 0; }
size_t sceKernelGetDirectMemorySize(void) { return 64 * 1024 * 1024; }
int32_t sceKernelAllocateDirectMemory(off_t a, off_t b, size_t size, size_t align, int type, off_t* offset) {
    if (fail_stage == 2) return -2;
    *offset = 0x200000;
    return 0;
}
int32_t sceKernelMapDirectMemory(void** ptr, size_t size, int p, int f, off_t o, size_t a) {
    if (fail_stage == 3) return -3;
    *ptr = allocation = malloc(size);
    assert(allocation);
    return 0;
}
int32_t sceKernelReleaseDirectMemory(off_t offset, size_t size) {
    assert(closes == 1); /* Never release registered buffers before closing video. */
    free(allocation); allocation = NULL; releases++; return 0;
}
void sceVideoOutSetBufferAttribute(void* attr, uint32_t f, uint32_t t, uint32_t a, uint32_t w, uint32_t h, uint32_t pitch) {
    assert(w == TV_WIDTH && h == TV_HEIGHT && pitch == TV_WIDTH);
}
int32_t sceVideoOutRegisterBuffers(int32_t id, int32_t start, void* const* buffers, int32_t count, const OrbisVideoOutBufferAttribute* a) {
    assert(count == 2);
    return fail_stage == 4 ? -4 : 0;
}
int32_t sceVideoOutSetFlipRate(int32_t id, int32_t rate) { assert(rate == 0); return 0; }
int32_t sceVideoOutSubmitFlip(int32_t id, int32_t buffer, uint32_t mode, int64_t arg) {
    assert(draws > 0 && arg == submits);
    if (submit_failures > 0) { submit_failures--; return -6; }
    assert(buffer == (submits % 2));
    last_arg = arg; submits++; return 0;
}
int32_t sceVideoOutGetFlipStatus(int32_t id, OrbisVideoOutFlipStatus* status) {
    /* Model the shell withholding the first flip until splash is hidden. */
    status->flipArg = hide_done && !stall ? last_arg : -1;
    return 0;
}
int32_t sceSystemServiceHideSplashScreen(void) {
    assert(submits > 0);
    hides++;
    if (hide_failures > 0) { hide_failures--; return -7; }
    hide_done = true; return 0;
}
int32_t sceKernelUsleep(uint32_t usec) {
    assert(usec == 250000);
    if (++iterations == 25) atomic_store(&running, false);
    return 0;
}
static void reset(void) {
    iterations = notifications = submits = hides = presentations = 0;
    closes = releases = joins = creates = draws = 0;
    hide_failures = submit_failures = 0;
    stall = hide_done = false;
    last_arg = -1;
}
int main(void) {
    tv_stop();
    for (fail_stage = 1; fail_stage <= 5; ++fail_stage) {
        reset();
        assert(!tv_start());
        assert(notifications == 1 && !threaded && !allocated && video == -1);
        assert(closes == (fail_stage > 1));
        assert(releases == (fail_stage > 2));
        assert(joins == 0);
        tv_stop();
    }
    fail_stage = 0;
    for (int scenario = 0; scenario < 4; ++scenario) {
        reset();
        if (scenario == 1) hide_failures = 2;
        if (scenario == 2) submit_failures = 2;
        if (scenario == 3) stall = true;
        assert(tv_start() && tv_start());
        assert(creates == 1);
        render_loop(NULL);
        assert(hide_done && hides == (scenario == 1 ? 3 : 1));
        assert(presentations == (stall ? 0 : 1));
        assert(submits == (stall ? 1 : 25 - (scenario == 1 || scenario == 2 ? 2 : 0)));
        assert(notifications == (scenario == 0 ? 0 : 1));
        tv_stop(); tv_stop();
        assert(closes == 1 && releases == 1 && joins == 1);
    }
    puts("video: startup failure cleanup, splash release, retry, first frame and stalled flip passed");
}

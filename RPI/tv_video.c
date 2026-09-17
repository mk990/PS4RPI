#include "tv.h"
#include "KPutil.h"
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <orbis/libkernel.h>
#include <orbis/VideoOut.h>
#include <orbis/SystemService.h>

static int video = -1;
static off_t memory_offset;
static size_t memory_size;
static void* memory;
static bool allocated, threaded;
static pthread_t thread;
static atomic_bool running;

/* Keep diagnostics accessible over FTP even when the launch image hides us. */
static void video_log(const char* operation, int result) {
    FILE* log = fopen("/data/rpi-video.log", "a");
    if (log) {
        fprintf(log, "%s: 0x%08X\n", operation, (unsigned)result);
        fclose(log);
    }
    KernelPrintOut("RPI video: %s: 0x%08X\n", operation, (unsigned)result);
}

static void video_error(const char* operation, int result) {
    video_log(operation, result);
    Notify("RPI 1.06\nDisplay: %s (0x%08X). Details: /data/rpi-video.log",
           operation, (unsigned)result);
}

static double monotonic_seconds(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0) return 0;
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void* screen_thread(void* unused) {
    (void)unused;
    int buffer = 0;
    int64_t submitted = -1;
    double next_poll = 0;
    bool splash_hidden = false, first_presented = false;
    bool submit_warned = false, splash_warned = false, status_warned = false;
    unsigned stalled = 0;
    while (atomic_load(&running)) {
        double now = monotonic_seconds();
        if (now >= next_poll) { tv_poll(now); next_poll = now + 3; }
        OrbisVideoOutFlipStatus flip = {0};
        int status_result = submitted < 0 ? 0 : sceVideoOutGetFlipStatus(video, &flip);
        bool available = submitted < 0 || (status_result == 0 && flip.flipArg == submitted);
        if (status_result < 0 && !status_warned) {
            video_error("sceVideoOutGetFlipStatus", status_result);
            status_warned = true;
        }
        if (available && submitted >= 0 && !first_presented) {
            video_log("first frame presented", 0);
            first_presented = true;
        }
        if (available) stalled = 0;
        else if (++stalled == 20) video_error("waiting for frame presentation", status_result);
        if (available) {
            struct tv_status status;
            tv_snapshot(&status);
            uint32_t* pixels = (uint32_t*)memory + (size_t)buffer * TV_WIDTH * TV_HEIGHT;
            tv_draw(pixels, &status);
            /* Do not reuse a buffer until its submitted flip has completed.
               The loop remains stoppable if the app is suspended or video stalls. */
            int result = sceVideoOutSubmitFlip(video, buffer, 1, submitted + 1);
            if (result == 0) {
                ++submitted;
                buffer ^= 1;
                if (submitted == 0) video_log("first frame submitted", 0);
            } else if (!submit_warned) {
                video_error("sceVideoOutSubmitFlip", result);
                submit_warned = true;
            }
        }
        /* Release the shell's launch image after queuing a valid frame. Do not
           wait for the flip first: presentation can depend on hiding splash. */
        if (submitted >= 0 && !splash_hidden) {
            int result = sceSystemServiceHideSplashScreen();
            splash_hidden = result == 0;
            if (splash_hidden) video_log("launch image dismissed", 0);
            else if (!splash_warned) {
                video_error("sceSystemServiceHideSplashScreen", result);
                splash_warned = true;
            }
        }
        sceKernelUsleep(250000);
    }
    return NULL;
}

void tv_stop(void) {
    atomic_store(&running, false);
    if (threaded) { pthread_join(thread, NULL); threaded = false; }
    if (video >= 0) { sceVideoOutClose(video); video = -1; }
    if (allocated) { sceKernelReleaseDirectMemory(memory_offset, memory_size); allocated = false; }
    memory = NULL;
}

bool tv_start(void) {
    if (threaded) return true;
    FILE* log = fopen("/data/rpi-video.log", "w");
    if (log) { fputs("RPI 1.06 display startup\n", log); fclose(log); }
    const char* operation = "sceVideoOutOpen";
    int result;
    video = sceVideoOutOpen(0xff, 0, 0, NULL);
    result = video;
    if (video < 0) goto fail;
    const size_t alignment = 0x200000;
    memory_size = ((size_t)TV_WIDTH * TV_HEIGHT * 4 * 2 + alignment - 1) & ~(alignment - 1);
    operation = "sceKernelAllocateDirectMemory";
    result = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), memory_size,
                                          alignment, 3, &memory_offset);
    if (result < 0) goto fail;
    allocated = true;
    operation = "sceKernelMapDirectMemory";
    result = sceKernelMapDirectMemory(&memory, memory_size, 0x33, 0, memory_offset, alignment);
    if (result < 0) goto fail;
    void* buffers[2] = { memory, (uint32_t*)memory + (size_t)TV_WIDTH * TV_HEIGHT };
    OrbisVideoOutBufferAttribute attributes = {0};
    /* Linear A8R8G8B8, matching the OpenOrbis CPU graphics sample. */
    sceVideoOutSetBufferAttribute(&attributes, 0x80000000, 1, 0, TV_WIDTH, TV_HEIGHT, TV_WIDTH);
    operation = "sceVideoOutRegisterBuffers";
    result = sceVideoOutRegisterBuffers(video, 0, buffers, 2, &attributes);
    if (result < 0) goto fail;
    result = sceVideoOutSetFlipRate(video, 0);
    if (result < 0) video_error("sceVideoOutSetFlipRate", result);
    atomic_store(&running, true);
    operation = "pthread_create";
    result = pthread_create(&thread, NULL, screen_thread, NULL);
    if (result != 0) goto fail;
    threaded = true;
    return true;
fail:
    video_error(operation, result);
    tv_stop();
    return false;
}

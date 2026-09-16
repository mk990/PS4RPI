#include "tv.h"
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <orbis/libkernel.h>
#include <orbis/VideoOut.h>

static int video = -1;
static off_t memory_offset;
static size_t memory_size;
static void* memory;
static bool allocated, threaded;
static pthread_t thread;
static atomic_bool running;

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
    while (atomic_load(&running)) {
        double now = monotonic_seconds();
        if (now >= next_poll) { tv_poll(now); next_poll = now + 3; }
        OrbisVideoOutFlipStatus flip = {0};
        bool available = submitted < 0 ||
            (sceVideoOutGetFlipStatus(video, &flip) == 0 && flip.flipArg == submitted);
        if (available) {
            struct tv_status status;
            tv_snapshot(&status);
            uint32_t* pixels = (uint32_t*)memory + (size_t)buffer * TV_WIDTH * TV_HEIGHT;
            tv_draw(pixels, &status);
            /* Do not reuse a buffer until its submitted flip has completed.
               The loop remains stoppable if the app is suspended or video stalls. */
            if (sceVideoOutSubmitFlip(video, buffer, 1, submitted + 1) == 0) {
                ++submitted;
                buffer ^= 1;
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
    video = sceVideoOutOpen(0xff, 0, 0, NULL);
    if (video < 0) goto fail;
    const size_t alignment = 0x200000;
    memory_size = ((size_t)TV_WIDTH * TV_HEIGHT * 4 * 2 + alignment - 1) & ~(alignment - 1);
    if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), memory_size,
                                     alignment, 3, &memory_offset) < 0) goto fail;
    allocated = true;
    if (sceKernelMapDirectMemory(&memory, memory_size, 0x33, 0, memory_offset, alignment) < 0) goto fail;
    void* buffers[2] = { memory, (uint32_t*)memory + (size_t)TV_WIDTH * TV_HEIGHT };
    OrbisVideoOutBufferAttribute attributes = {0};
    /* Linear A8R8G8B8, matching the OpenOrbis CPU graphics sample. */
    sceVideoOutSetBufferAttribute(&attributes, 0x80000000, 1, 0, TV_WIDTH, TV_HEIGHT, TV_WIDTH);
    if (sceVideoOutRegisterBuffers(video, 0, buffers, 2, &attributes) < 0) goto fail;
    atomic_store(&running, true);
    if (pthread_create(&thread, NULL, screen_thread, NULL) != 0) goto fail;
    threaded = true;
    return true;
fail:
    tv_stop();
    return false;
}

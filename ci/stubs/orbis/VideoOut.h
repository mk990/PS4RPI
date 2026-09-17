#pragma once
#include <stdint.h>
typedef struct {
    int32_t format, tmode, aspect;
    uint32_t width, height, pixelPitch;
    uint64_t reserved[2];
} OrbisVideoOutBufferAttribute;
typedef struct {
    uint64_t num, ptime, stime;
    int64_t flipArg;
    uint64_t reserved[2];
    int32_t numGpuFlipPending, numFlipPending, currentBuffer;
    uint32_t reserved1;
} OrbisVideoOutFlipStatus;
int32_t sceVideoOutOpen(int32_t, int32_t, int32_t, const void*);
int32_t sceVideoOutClose(int32_t);
int32_t sceVideoOutRegisterBuffers(int32_t, int32_t, void* const*, int32_t, const OrbisVideoOutBufferAttribute*);
int32_t sceVideoOutSubmitFlip(int32_t, int32_t, uint32_t, int64_t);
void sceVideoOutSetBufferAttribute(void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
int32_t sceVideoOutSetFlipRate(int32_t, int32_t);
int32_t sceVideoOutGetFlipStatus(int32_t, OrbisVideoOutFlipStatus*);

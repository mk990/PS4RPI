#pragma once

#include "common.h"

/* PS4 BGFT ABI, as documented by the original flatZ interface:
 * https://github.com/flatz/ps4_stub_lib_maker_v2/blob/master/include/bgft.h
 * The bundled OpenOrbis header narrows unsigned long byte counts to uint32_t.
 * Its progress structure is 48 bytes, but the service writes 64 bytes. Keep
 * these declarations local so builds do not depend on a patched SDK. */
typedef int32_t OrbisBgftTaskId;
typedef int32_t OrbisBgftTaskSubType;
enum {
    ORBIS_BGFT_TASK_SUB_TYPE_UNKNOWN = 0,
    ORBIS_BGFT_TASK_SUB_TYPE_MAX = 13,
    ORBIS_BGFT_TASK_OPT_DISABLE_CDN_QUERY_PARAM = 0x10000,
};

typedef struct {
    void* heap;
    size_t heapSize;
} OrbisBgftInitParams;

typedef struct {
    int32_t userId;
    int32_t entitlementType;
    const char* id;
    const char* contentUrl;
    const char* contentExUrl;
    const char* contentName;
    const char* iconPath;
    const char* skuId;
    uint32_t option;
    const char* playgoScenarioId;
    const char* releaseDate;
    const char* packageType;
    const char* packageSubType;
    uint64_t packageSize;
} OrbisBgftDownloadParam;

typedef struct {
    uint32_t bits;
    int32_t errorResult;
    uint64_t length;
    uint64_t transferred;
    uint64_t lengthTotal;
    uint64_t transferredTotal;
    uint32_t numIndex;
    uint32_t numTotal;
    uint32_t restSec;
    uint32_t restSecTotal;
    int32_t preparingPercent;
    int32_t localCopyPercent;
} OrbisBgftTaskProgress;

TYPE_CHECK_SIZE(OrbisBgftInitParams, 0x10);
TYPE_CHECK_SIZE(OrbisBgftDownloadParam, 0x68);
TYPE_CHECK_FIELD_OFFSET(OrbisBgftDownloadParam, packageSize, 0x60);
TYPE_CHECK_FIELD_SIZE(OrbisBgftDownloadParam, packageSize, 8);
TYPE_CHECK_SIZE(OrbisBgftTaskProgress, 0x40);
TYPE_CHECK_FIELD_OFFSET(OrbisBgftTaskProgress, length, 0x08);
TYPE_CHECK_FIELD_OFFSET(OrbisBgftTaskProgress, transferred, 0x10);
TYPE_CHECK_FIELD_OFFSET(OrbisBgftTaskProgress, lengthTotal, 0x18);
TYPE_CHECK_FIELD_OFFSET(OrbisBgftTaskProgress, transferredTotal, 0x20);
TYPE_CHECK_FIELD_OFFSET(OrbisBgftTaskProgress, numIndex, 0x28);
TYPE_CHECK_FIELD_OFFSET(OrbisBgftTaskProgress, localCopyPercent, 0x3c);

int32_t sceBgftServiceIntInit(OrbisBgftInitParams* params);
int32_t sceBgftServiceIntTerm(void);
int32_t sceBgftServiceIntDownloadRegisterTask(OrbisBgftDownloadParam* params, OrbisBgftTaskId* task_id);
int32_t sceBgftServiceIntDebugDownloadRegisterPkg(OrbisBgftDownloadParam* params, OrbisBgftTaskId* task_id);
int32_t sceBgftServiceDownloadStartTask(OrbisBgftTaskId task_id);
int32_t sceBgftServiceDownloadStopTask(OrbisBgftTaskId task_id);
int32_t sceBgftServiceDownloadPauseTask(OrbisBgftTaskId task_id);
int32_t sceBgftServiceDownloadResumeTask(OrbisBgftTaskId task_id);
int32_t sceBgftServiceIntDownloadUnregisterTask(OrbisBgftTaskId task_id);
int32_t sceBgftServiceIntDownloadReregisterTaskPatch(OrbisBgftTaskId old_id, OrbisBgftTaskId* new_id);
int32_t sceBgftServiceDownloadGetProgress(OrbisBgftTaskId task_id, OrbisBgftTaskProgress* progress);
int32_t sceBgftServiceDownloadFindTaskByContentId(const char* content_id, OrbisBgftTaskSubType sub_type, OrbisBgftTaskId* task_id);

#pragma once
#include <stdint.h>
int sceAppInstUtilInitialize(void);
int sceAppInstUtilTerminate(void);
int sceAppInstUtilAppUnInstall(const char* title_id);
int sceAppInstUtilAppUnInstallAddcont(const char* title_id, const char* label);
int sceAppInstUtilAppUnInstallPat(const char* title_id);
int sceAppInstUtilAppUnInstallTheme(const char* content_id);
int sceAppInstUtilAppExists(const char* title_id, int* exists);
int sceAppInstUtilAppGetSize(const char* title_id, uint32_t* size);

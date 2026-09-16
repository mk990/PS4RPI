#pragma once
int sceUserServiceInitialize(void* p);
int sceUserServiceTerminate(void);
int sceUserServiceGetForegroundUser(int* user_id);

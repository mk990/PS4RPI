#pragma once
#include "_types/net.h"
int sceNetSocket(const char*, int, int, int);
int sceNetBind(int, const OrbisNetSockaddr*, OrbisNetSocklen_t);
int sceNetSetsockopt(int, int, int, const void*, OrbisNetSocklen_t);

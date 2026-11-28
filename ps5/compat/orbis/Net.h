#pragma once

/* Sandbird uses these three OpenOrbis names when creating the listener. */
#include <sys/socket.h>
#include <netinet/in.h>

typedef struct sockaddr OrbisNetSockaddr;

static inline int sceNetSocket(const char *name, int family, int type, int protocol)
{
    (void)name;
    return socket(family, type, protocol);
}

#define sceNetSetsockopt setsockopt
#define sceNetBind bind

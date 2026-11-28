/* The PS5 libc exports functions for ctype, but the SDK's FreeBSD headers
   inline references to a FreeBSD-specific locale table. */
#include <ctype.h>
#undef isdigit
#undef isxdigit
#undef tolower

/* In this SDK revision string.h incorrectly marks memset and memmove pure. */
#pragma push_macro("__pure")
#undef __pure
#define __pure
#include <string.h>
#pragma pop_macro("__pure")
#include <stdlib.h>
void *malloc(size_t);
void free(void *);

/* The runtime exports the ordinary inet_ names. */
#include <arpa/inet.h>
#undef inet_pton
#undef inet_ntop
int inet_pton(int, const char *, void *);
const char *inet_ntop(int, const void *, char *, socklen_t);

#include <inttypes.h>
#undef PRIuMAX
#define PRIuMAX "llu"

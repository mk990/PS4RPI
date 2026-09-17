#pragma once
/*
 * Host syntax-check stub for <sys/mount.h>: just enough of the FreeBSD
 * struct statfs and the statfs() prototype for server.c to parse on a host
 * clang. This is NOT the SDK header -- see ci/stubs/README.md.
 */
#include <stdint.h>

struct statfs {
	uint64_t f_bsize;
	uint64_t f_blocks;
	uint64_t f_bfree;
	int64_t  f_bavail;
};

int statfs(const char *path, struct statfs *buf);

#pragma once

#include <stdbool.h>
#include "sandbird.h"

struct console_share {
    const char *root;
    const char *patch_root;
    const char *dlc_root;
    const char *allowlist;
    const char *controller_path;
    int (*power)(bool restart);
};

/* A null share uses the console's default paths. */
bool console_share_handle(sb_Event *event, const struct console_share *share, int *result);

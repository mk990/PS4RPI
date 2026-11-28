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

int console_share_request(sb_Event *event);
void console_share_update(bool connected, bool address_changed);
void console_share_poll(void);
void console_share_stop(void);

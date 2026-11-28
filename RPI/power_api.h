#pragma once

#include "sandbird.h"

bool power_api_handle(sb_Event *event, const char *token_path, int (*request_power)(bool restart));

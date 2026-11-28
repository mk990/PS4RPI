#pragma once

#include "sandbird.h"

bool power_api_handle(sb_Event *event, const char *controller_path, int (*request_power)(bool restart));

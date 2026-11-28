#pragma once

#include "sandbird.h"

bool power_api_handle(sb_Event *event, int (*request_power)(bool restart));

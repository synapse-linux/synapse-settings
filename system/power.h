// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
int sc_power_command(bool inventory, bool apply, const char *id, bool requested,
                     const char *confirmation, bool json);

// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
// Fixed Bluetooth rfkill family; no caller-selected path, type, index or method.
int sc_rfkill_command(bool inventory, bool apply, const char *id, const char *ack, bool json);

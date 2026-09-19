// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <systemd/sd-bus.h>

// Private C boundary: raw identity never leaves the authoritative process.
struct sc_pair_target {
    char id[65], owner[128], path[512], adapter[512], address[128], address_type[16];
    char label[256], confirmation[65];
    bool paired, eligible;
};
struct sc_pair_result {
    bool attempted, paired_observed;
    const char *status, *reason;
};
int sc_pair_snapshot(const char *id, struct sc_pair_target *target);
int sc_pair_run(sd_bus *bus, const struct sc_pair_target *target, int channel,
                struct sc_pair_result *result);

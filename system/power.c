// SPDX-License-Identifier: MIT
// Bounded PPD client, not a second power-policy owner. Never starts a service.
#define _GNU_SOURCE
#include "power.h"
#include <systemd/sd-bus.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PPD "org.freedesktop.UPower.PowerProfiles"
#define PATH "/org/freedesktop/UPower/PowerProfiles"
#define DBUS "org.freedesktop.DBus"
#define DBUS_PATH "/org/freedesktop/DBus"
#define PROPS "org.freedesktop.DBus.Properties"
struct snapshot {
    char owner[128], bus_id[64], version[64], id[65], revision[65];
    char active[16], topology[3][1024];
    const char *reason, *degradation;
    bool available, battery, battery_known;
    int holds;
};
struct context {
    sd_bus *bus;
    sd_bus_slot *owner_slot, *props_slot;
    char owner[128];
    uint64_t deadline;
    unsigned events;
    bool changed, lost, attempted;
};
static uint64_t now_usec(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0) return UINT64_MAX;
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}
static bool copy(char *dst, size_t cap, const char *src) {
    if (!src || strnlen(src, cap) >= cap) return false;
    memcpy(dst, src, strlen(src) + 1); return true;
}
static bool hash(const char *s, char out[65]) {
    unsigned char bytes[32]; unsigned n = 0;
    if (EVP_Digest(s, strlen(s), bytes, &n, EVP_sha256(), NULL) != 1 || n != 32) return false;
    for (unsigned i = 0; i < n; ++i) (void)snprintf(out + 2 * i, 3, "%02x", bytes[i]);
    return true;
}
static int profile(const char *s) {
    if (s && !strcmp(s, "power-saver")) return 0;
    if (s && !strcmp(s, "balanced")) return 1;
    if (s && !strcmp(s, "performance")) return 2;
    return -1;
}
static bool component(const char *s) {
    if (!s || !*s || strnlen(s, 128) >= 128) return false;
    for (; *s; ++s) if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
        (*s >= '0' && *s <= '9') || *s == '_' || *s == '-' || *s == '.')) return false;
    return true;
}
static int call(struct context *c, const char *dest, const char *path, const char *iface,
                const char *method, sd_bus_message **reply, const char *sig, ...) {
    uint64_t now = now_usec();
    if (now >= c->deadline) return -ETIMEDOUT;
    uint64_t limit = c->deadline - now;
    if (limit > 1000000u) limit = 1000000u;
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(c->bus, &m, dest, path, iface, method);
    if (r >= 0) r = sd_bus_message_set_auto_start(m, 0);
    if (r >= 0) r = sd_bus_message_set_allow_interactive_authorization(m, 0);
    va_list ap; va_start(ap, sig);
    if (r >= 0) r = sd_bus_message_appendv(m, sig, ap);
    va_end(ap);
    if (r >= 0) r = sd_bus_call(c->bus, m, limit, NULL, reply);
    sd_bus_message_unref(m);
    if (r >= 0 && dest[0] == ':' && (!sd_bus_message_get_sender(*reply) || strcmp(sd_bus_message_get_sender(*reply), dest))) return -EPROTO;
    return r;
}
static bool owner(struct context *c, char out[128]) {
    sd_bus_message *m = NULL; const char *s = NULL;
    bool ok = call(c, DBUS, DBUS_PATH, DBUS, "GetNameOwner", &m, "s", PPD) >= 0 &&
        sd_bus_message_has_signature(m, "s") && sd_bus_message_read(m, "s", &s) > 0 &&
        s && s[0] == ':' && copy(out, 128, s);
    sd_bus_message_unref(m); return ok;
}
// Unknown provider values are consumed with semantic limits, never printed.
// These are not a replacement for libsystemd's own D-Bus transport limits.
static bool skip_value(sd_bus_message *m, unsigned depth, unsigned *nodes) {
    char type = 0; const char *contents = NULL;
    if (depth > 8 || ++*nodes > 1024 || sd_bus_message_peek_type(m, &type, &contents) <= 0) return false;
    if (type == 'a' || type == 'v' || type == 'r' || type == 'e') {
        if (!contents || strnlen(contents, 256) >= 256 || sd_bus_message_enter_container(m, type, contents) <= 0) return false;
        while (sd_bus_message_at_end(m, 0) == 0) if (!skip_value(m, depth + 1, nodes)) return false;
        return sd_bus_message_exit_container(m) >= 0;
    }
    if (type == 's' || type == 'o' || type == 'g') {
        const char *s = NULL;
        return sd_bus_message_read_basic(m, type, &s) > 0 && s && strnlen(s, 513) <= 512;
    }
    if (!strchr("ybnqiuxtd", type) || !type) return false;
    char signature[2] = {type, 0}; return sd_bus_message_skip(m, signature) > 0;
}
static bool holds(sd_bus_message *m, int *count) {
    if (sd_bus_message_enter_container(m, 'v', "aa{sv}") <= 0 || sd_bus_message_enter_container(m, 'a', "a{sv}") <= 0) return false;
    *count = 0; unsigned nodes = 0;
    while (sd_bus_message_at_end(m, 0) == 0) {
        if (++*count > 32 || !skip_value(m, 0, &nodes)) return false;
    }
    return sd_bus_message_exit_container(m) >= 0 && sd_bus_message_exit_container(m) >= 0;
}
static bool profiles(sd_bus_message *m, struct snapshot *s) {
    if (sd_bus_message_enter_container(m, 'v', "aa{sv}") <= 0 || sd_bus_message_enter_container(m, 'a', "a{sv}") <= 0) return false;
    int count = 0, r = 0;
    while ((r = sd_bus_message_enter_container(m, 'a', "{sv}")) > 0) {
        char keys[16][64] = {{0}}, values[4][128] = {{0}}; int n = 0;
        if (++count > 3) return false;
        while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
            const char *key = NULL, *v = NULL;
            if (n == 16 || sd_bus_message_read(m, "s", &key) <= 0 || !copy(keys[n], 64, key)) return false;
            for (int j = 0; j < n; ++j) if (!strcmp(keys[j], key)) return false;
            ++n;
            int field = !strcmp(key, "Profile") ? 0 : !strcmp(key, "Driver") ? 1 :
                !strcmp(key, "CpuDriver") ? 2 : !strcmp(key, "PlatformDriver") ? 3 : -1;
            if (field >= 0) {
                if (sd_bus_message_enter_container(m, 'v', "s") <= 0 || sd_bus_message_read(m, "s", &v) <= 0 ||
                    !component(v) || !copy(values[field], 128, v) || sd_bus_message_exit_container(m) < 0) return false;
            } else { unsigned nodes = 0; if (!skip_value(m, 0, &nodes)) return false; }
            if (sd_bus_message_exit_container(m) < 0) return false;
        }
        int index = profile(values[0]);
        if (r < 0 || index < 0 || s->topology[index][0] || sd_bus_message_exit_container(m) < 0) return false;
        (void)snprintf(s->topology[index], sizeof s->topology[index], "%s|%s|%s|%s", values[0], values[1], values[2], values[3]);
    }
    return r == 0 && count > 0 && sd_bus_message_exit_container(m) >= 0 && sd_bus_message_exit_container(m) >= 0;
}
static bool snapshot(struct context *c, struct snapshot *s) {
    memset(s, 0, sizeof *s); s->holds = -1; s->degradation = "unknown"; s->reason = "provider-unavailable";
    if (!owner(c, s->owner)) return false;
    s->reason = "unsupported-provider";
    sd_bus_message *m = NULL; uint32_t uid = UINT32_MAX; const char *v = NULL;
    int r = call(c, DBUS, DBUS_PATH, DBUS, "GetConnectionUnixUser", &m, "s", s->owner);
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    uint32_t expected_uid = (uint32_t)getuid();
#else
    uint32_t expected_uid = 0;
#endif
    bool ok = r >= 0 && sd_bus_message_has_signature(m, "u") && sd_bus_message_read(m, "u", &uid) > 0 && uid == expected_uid;
    sd_bus_message_unref(m); m = NULL;
    if (!ok) return false;
    r = call(c, DBUS, DBUS_PATH, DBUS, "GetId", &m, "");
    ok = r >= 0 && sd_bus_message_has_signature(m, "s") && sd_bus_message_read(m, "s", &v) > 0 && copy(s->bus_id, sizeof s->bus_id, v);
    sd_bus_message_unref(m); m = NULL;
    if (!ok) return false;
    r = call(c, s->owner, PATH, PROPS, "GetAll", &m, "s", PPD);
    if (r < 0 || !sd_bus_message_has_signature(m, "a{sv}") || sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) {
        sd_bus_message_unref(m); s->reason = "backend-error"; return false;
    }
    char keys[32][64] = {{0}}; int n = 0;
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *key = NULL;
        if (n == 32 || sd_bus_message_read(m, "s", &key) <= 0 || !copy(keys[n], 64, key)) { r = -EINVAL; break; }
        for (int j = 0; j < n; ++j) if (!strcmp(keys[j], key)) r = -EINVAL;
        if (r < 0) break;
        ++n; ok = true;
        if (!strcmp(key, "Profiles")) ok = profiles(m, s);
        else if (!strcmp(key, "ActiveProfileHolds")) ok = holds(m, &s->holds);
        else if (!strcmp(key, "BatteryAware")) {
            int b = 0;
            ok = sd_bus_message_enter_container(m, 'v', "b") > 0 && sd_bus_message_read(m, "b", &b) > 0 && sd_bus_message_exit_container(m) >= 0;
            s->battery = b != 0; s->battery_known = ok;
        } else if (!strcmp(key, "ActiveProfile") || !strcmp(key, "Version") || !strcmp(key, "PerformanceDegraded")) {
            v = NULL;
            ok = sd_bus_message_enter_container(m, 'v', "s") > 0 && sd_bus_message_read(m, "s", &v) > 0 && v && strnlen(v, 513) <= 512;
            if (ok && !strcmp(key, "ActiveProfile")) ok = profile(v) >= 0 && copy(s->active, sizeof s->active, v);
            if (ok && !strcmp(key, "Version")) ok = copy(s->version, sizeof s->version, v) && component(v);
            if (ok && !strcmp(key, "PerformanceDegraded")) s->degradation = !*v ? "none" :
                !strcmp(v, "lap-detected") ? "lap-detected" : !strcmp(v, "high-operating-temperature") ? "high-operating-temperature" : "other";
            if (ok) ok = sd_bus_message_exit_container(m) >= 0;
        } else { unsigned nodes = 0; ok = skip_value(m, 0, &nodes); }
        if (!ok || sd_bus_message_exit_container(m) < 0) { r = -EINVAL; break; }
    }
    ok = r == 0 && sd_bus_message_exit_container(m) >= 0 && sd_bus_message_at_end(m, 1) > 0 &&
        profile(s->active) >= 0 && s->topology[profile(s->active)][0];
    sd_bus_message_unref(m);
    if (!ok) return false;
    char fresh[128];
    if (!owner(c, fresh) || strcmp(fresh, s->owner)) { s->reason = "state-conflict"; return false; }
    char identity[4096];
    int length = snprintf(identity, sizeof identity, "synapse.settings.power.provider.identity/v1|%ju|%s|%s|%s|%s|%s|%s",
        (uintmax_t)getuid(), s->bus_id, s->owner, s->version, s->topology[0], s->topology[1], s->topology[2]);
    if (length < 0 || (size_t)length >= sizeof identity || !hash(identity, s->id)) return false;
    char state[512];
    (void)snprintf(state, sizeof state, "%s|%s|%d|%s|%d|%d", s->id, s->active, s->holds, s->degradation, s->battery_known, s->battery);
    if (!hash(state, s->revision)) return false;
    s->available = true; s->reason = "none"; return true;
}
static int signal_event(sd_bus_message *m, void *userdata, sd_bus_error *error) {
    (void)error; struct context *c = userdata;
    if (++c->events > 128) { c->lost = true; return 0; }
    c->changed = true;
    if (sd_bus_message_is_signal(m, DBUS, "NameOwnerChanged")) { c->lost = true; return 0; }
    if (!sd_bus_message_get_sender(m) || strcmp(sd_bus_message_get_sender(m), c->owner)) { c->lost = true; return 0; }
    const char *iface = NULL;
    if (!sd_bus_message_has_signature(m, "sa{sv}as") || sd_bus_message_read(m, "s", &iface) <= 0 || strcmp(iface, PPD) ||
        sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) { c->lost = true; return 0; }
    unsigned fields = 0; int r;
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *key = NULL; unsigned nodes = 0;
        if (++fields > 32 || sd_bus_message_read(m, "s", &key) <= 0 || !key || strnlen(key, 64) >= 64) { c->lost = true; return 0; }
        if (!strcmp(key, "ActiveProfileHolds")) {
            int count = -1;
            if (!holds(m, &count) || (c->attempted && count != 0)) { c->lost = true; return 0; }
        } else if (!skip_value(m, 0, &nodes)) { c->lost = true; return 0; }
        if (sd_bus_message_exit_container(m) < 0) { c->lost = true; return 0; }
    }
    if (r < 0 || sd_bus_message_exit_container(m) < 0 || sd_bus_message_enter_container(m, 'a', "s") <= 0) { c->lost = true; return 0; }
    const char *key = NULL;
    while ((r = sd_bus_message_read(m, "s", &key)) > 0) {
        if (++fields > 64 || strnlen(key, 64) >= 64 || !strcmp(key, "BatteryAware") || !strcmp(key, "ActiveProfileHolds") ||
            !strcmp(key, "ActiveProfile") || !strcmp(key, "Profiles") || !strcmp(key, "Version")) c->lost = true;
    }
    if (r < 0) c->lost = true;
    return 0;
}
static bool drain(struct context *c) {
    int r;
    while ((r = sd_bus_process(c->bus, NULL)) > 0) if (c->lost || now_usec() >= c->deadline) return false;
    return r >= 0 && !c->lost && now_usec() < c->deadline;
}
static bool watch(struct context *c, const char *name) {
    if (!copy(c->owner, sizeof c->owner, name)) return false;
    char rule[512];
    (void)snprintf(rule, sizeof rule, "type='signal',sender='%s',path='%s',interface='%s',member='PropertiesChanged',arg0='%s'", name, PATH, PROPS, PPD);
    if (sd_bus_add_match(c->bus, &c->props_slot, rule, signal_event, c) < 0) return false;
    return sd_bus_add_match(c->bus, &c->owner_slot,
        "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='" PPD "'",
        signal_event, c) >= 0;
}
static const char *allowed(const struct snapshot *s, bool requested) {
    if (!s->available) return s->reason;
    if (!s->battery_known) return "unsupported-provider";
    if (s->holds < 0) return "state-unavailable";
    if (s->holds > 0) return "profile-held";
    if (s->battery == requested) return "already-set";
    return "none";
}
static bool confirmation(const struct snapshot *s, bool requested, char token[65]) {
    char seed[256];
    (void)snprintf(seed, sizeof seed, "synapse.settings.power.battery.plan/v1|%s|%d", s->revision, requested);
    return hash(seed, token);
}
static void oom(void) { fputs("system-controls: allocation failure\n", stderr); exit(1); }
static json_object *checked(json_object *o) { if (!o) oom(); return o; }
static void member(json_object *o, const char *key, json_object *value) { if (json_object_object_add(o, key, value) < 0) oom(); }
static void str(json_object *o, const char *key, const char *v) { member(o, key, v ? checked(json_object_new_string(v)) : NULL); }
static void boolean(json_object *o, const char *key, bool value, bool known) { member(o, key, known ? checked(json_object_new_boolean(value)) : NULL); }
static const char *truth(bool value, bool known) { return known ? value ? "true" : "false" : "unknown"; }

int sc_power_command(bool inventory, bool apply, const char *id, bool requested, const char *ack, bool json) {
    struct context c = {0}; struct snapshot before = {0}, fresh = {0}, after = {0};
    before.holds = -1; before.degradation = "unknown"; before.reason = "provider-unavailable";
    const char *status = "unavailable", *reason = "provider-unavailable"; char token[65] = {0};
    bool observed = false, observed_known = false, applied = false; int code = 3;
    uint64_t now = now_usec(); c.deadline = now == UINT64_MAX ? 0 : now + 11000000u;
    (void)unsetenv("SYSTEMD_LOG_LEVEL"); (void)unsetenv("SYSTEMD_LOG_TARGET");
    if (getuid() != geteuid() || getgid() != getegid()) { reason = "access-denied"; goto done; }
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    const char *address = getenv("SYNAPSE_SYSTEM_TEST_BUS");
    if (!address || !*address) address = "unix:path=/nonexistent";
#else
    const char *address = "unix:path=/run/dbus/system_bus_socket";
#endif
    int r = sd_bus_new(&c.bus);
    if (r >= 0) r = sd_bus_set_address(c.bus, address);
    if (r >= 0) r = sd_bus_set_bus_client(c.bus, 1);
    if (r >= 0) r = sd_bus_start(c.bus);
    if (r < 0) goto done;
    (void)sd_bus_set_method_call_timeout(c.bus, 1000000u);
    if (!snapshot(&c, &before)) { reason = before.reason; goto done; }
    if (!watch(&c, before.owner) || !snapshot(&c, &fresh) || !drain(&c) || c.changed || strcmp(before.revision, fresh.revision)) {
        reason = "state-conflict"; status = inventory ? "unavailable" : "conflict"; code = inventory ? 3 : 4; goto done;
    }
    if (inventory) { status = "ready"; reason = "none"; code = 0; goto done; }
    if (strcmp(id, before.id)) { status = "conflict"; reason = "identity-lost"; code = 4; goto done; }
    observed = before.battery; observed_known = before.battery_known;
    reason = allowed(&before, requested);
    if (strcmp(reason, "none")) { if (!strcmp(reason, "already-set")) { status = "conflict"; code = 4; } goto done; }
    if (!confirmation(&before, requested, token)) { reason = "backend-error"; goto done; }
    if (!apply) { status = "planned"; code = 0; goto done; }
    if (strcmp(token, ack)) { status = "conflict"; reason = "state-conflict"; code = 4; goto done; }
    if (!drain(&c) || c.changed) { status = "conflict"; reason = "state-conflict"; code = 4; goto done; }
    c.attempted = true; status = "uncertain"; code = 1;
    sd_bus_message *reply = NULL;
    r = call(&c, before.owner, PATH, PROPS, "Set", &reply, "ssv", PPD, "BatteryAware", "b", requested ? 1 : 0);
    bool replied = r >= 0 && sd_bus_message_has_signature(reply, "");
    sd_bus_message_unref(reply);
    bool readback = snapshot(&c, &after);
    observed_known = readback && !strcmp(before.id, after.id) && after.battery_known;
    observed = after.battery;
    bool stable = drain(&c) && readback && !strcmp(before.id, after.id) && !strcmp(before.active, after.active) && after.holds == 0;
    reason = !replied ? "request-failed" : !stable ? "identity-lost" : !observed_known || observed != requested ? "readback-mismatch" : "none";
    if (replied && stable && observed_known && observed == requested) { applied = true; status = "applied"; code = 0; }
 done:
    sd_bus_slot_unref(c.props_slot); sd_bus_slot_unref(c.owner_slot); sd_bus_flush_close_unref(c.bus);
    json_object *o = checked(json_object_new_object());
    str(o, "schema", inventory ? "synapse.settings.power.provider.inventory/v1" : apply ? "synapse.settings.power.battery.result/v1" : "synapse.settings.power.battery.plan/v1");
    if (inventory) {
        bool available = code == 0;
        boolean(o, "available", available, true); str(o, "reason", reason); str(o, "id", available ? before.id : "");
        str(o, "activeProfile", available ? before.active : NULL);
        member(o, "holds", available && before.holds >= 0 ? checked(json_object_new_int(before.holds)) : NULL);
        str(o, "degradation", available ? before.degradation : "unknown");
        boolean(o, "batteryAware", before.battery, available && before.battery_known);
        if (!json) printf("Power provider snapshot; no policy change requested.\nStatus: %s\nActive profile: %s\nProfile holds: %s", reason,
            available ? before.active : "unknown", available && before.holds >= 0 ? "" : "unknown");
        if (!json && available && before.holds >= 0) printf("%d", before.holds);
        if (!json) printf("\nPerformance degradation: %s\nBattery-aware provider: %s\n", available ? before.degradation : "unknown", truth(before.battery, available && before.battery_known));
    } else {
        str(o, "id", id); boolean(o, "requested", requested, true); boolean(o, "original", before.battery, before.available && !strcmp(id, before.id) && before.battery_known);
        boolean(o, "observed", observed, observed_known); str(o, "status", status); str(o, "reason", reason);
        boolean(o, "attempted", c.attempted, true); boolean(o, "applied", applied, true);
        if (!apply) str(o, "confirmation", !strcmp(status, "planned") ? token : "");
        if (!json) {
            printf("Battery-aware provider configuration; shared drivers can be reinitialized and concurrent holds released.\nStatus: %s\nReason: %s\nRequested: %s\nObserved: %s\n", status, reason, truth(requested, true), truth(observed, observed_known));
            if (!apply && !strcmp(status, "planned")) printf("Confirmation: %s\n", token);
            puts("Readback is provider state, not proof of hardware effect, battery savings or persistence.");
        }
    }
    if (json) puts(json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
    json_object_put(o); return code;
}

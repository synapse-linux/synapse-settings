// SPDX-License-Identifier: MIT
// Explicit, bounded UPower snapshot. No Refresh, setter, history or policy owner.
#define _GNU_SOURCE
#include "batteries.h"
#include <systemd/sd-bus.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define UP "org.freedesktop.UPower"
#define UP_PATH "/org/freedesktop/UPower"
#define DEVICE "org.freedesktop.UPower.Device"
#define PROPS "org.freedesktop.DBus.Properties"
#define DBUS "org.freedesktop.DBus"
#define DBUS_PATH "/org/freedesktop/DBus"
#define PATH_CAP 256
#define DEVICES 64
#define BATTERIES 8
#define UNKNOWN (-1LL)
struct field { const char *wire, *json; char type; double high; bool zero_unknown; };
static const struct field fields[] = {
    {"Type", NULL, 'u', UINT32_MAX, false},
    {"PowerSupply", NULL, 'b', 1, false},
    {"IsPresent", "present", 'b', 1, false},
    {"State", "state", 'u', UINT32_MAX, false},
    {"UpdateTime", "updatedAt", 't', 253402300799.0, true},
    {"Percentage", "percentageMilliPercent", 'd', 100, false},
    {"Energy", "energyMilliWh", 'd', 10000, false},
    {"EnergyFull", "fullMilliWh", 'd', 10000, true},
    {"EnergyFullDesign", "designMilliWh", 'd', 10000, true},
    {"Capacity", "healthMilliPercent", 'd', 100, true},
    {"EnergyRate", "rateMilliW", 'd', 10000, true},
    {"ChargeCycles", "cycles", 'i', INT32_MAX, true},
    {"TimeToEmpty", "timeToEmptySeconds", 'x', 31536000, true},
    {"TimeToFull", "timeToFullSeconds", 'x', 31536000, true},
    {"ChargeThresholdSupported", "thresholdSupported", 'b', 1, false},
    {"ChargeThresholdEnabled", "thresholdEnabled", 'b', 1, false},
    {"ChargeStartThreshold", "thresholdStartPercent", 'u', UINT32_MAX, false},
    {"ChargeEndThreshold", "thresholdEndPercent", 'u', UINT32_MAX, false},
    {"ChargeThresholdSettingsSupported", "thresholdSettings", 'u', UINT32_MAX, false}
};
enum { TYPE, SUPPLY, PRESENT, STATE, UPDATED, PERCENT, ENERGY, FULL, DESIGN, HEALTH, RATE, CYCLES, EMPTY_TIME, FULL_TIME, SUPPORTED, ENABLED, START, END, SETTINGS, FIELDS };
_Static_assert(FIELDS == sizeof fields / sizeof *fields, "field projection");
struct row { char id[65]; int64_t values[FIELDS]; };
struct paths { char path[DEVICES][PATH_CAP]; int count; };
struct context {
    sd_bus *bus; sd_bus_slot *slots[4];
    char owner[128], bus_id[64];
    const char *reason;
    uint64_t deadline;
    unsigned events;
    bool changed;
    int on_battery, count;
    struct row rows[BATTERIES];
};
static uint64_t now_usec(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return UINT64_MAX;
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}
static bool fail(struct context *c, const char *reason) { if (!c->reason) c->reason = reason; return false; }
static bool copy(char *to, size_t cap, const char *from) {
    if (!from || strnlen(from, cap) >= cap) return false;
    memcpy(to, from, strlen(from) + 1); return true;
}
static int call(struct context *c, const char *dest, const char *path, const char *interface, const char *method,
                sd_bus_message **reply, const char *signature, ...) {
    uint64_t now = now_usec();
    if (now >= c->deadline) { fail(c, "timeout"); return -ETIMEDOUT; }
    uint64_t timeout = c->deadline - now; if (timeout > 1000000) timeout = 1000000;
    sd_bus_message *message = NULL;
    int r = sd_bus_message_new_method_call(c->bus, &message, dest, path, interface, method);
    if (r >= 0) r = sd_bus_message_set_auto_start(message, 0);
    if (r >= 0) r = sd_bus_message_set_allow_interactive_authorization(message, 0);
    va_list ap; va_start(ap, signature);
    if (r >= 0) r = sd_bus_message_appendv(message, signature, ap);
    va_end(ap);
    if (r >= 0) r = sd_bus_call(c->bus, message, timeout, NULL, reply);
    sd_bus_message_unref(message);
    if (r >= 0 && dest[0] == ':' && (!sd_bus_message_get_sender(*reply) || strcmp(sd_bus_message_get_sender(*reply), dest))) r = -EPROTO;
    if (r < 0) fail(c, r == -ETIMEDOUT ? "timeout" : "backend-error");
    return r;
}
static bool owner(struct context *c, char out[128]) {
    sd_bus_message *m = NULL; const char *name = NULL;
    bool ok = call(c, DBUS, DBUS_PATH, DBUS, "GetNameOwner", &m, "s", UP) >= 0 &&
        sd_bus_message_has_signature(m, "s") && sd_bus_message_read(m, "s", &name) > 0 && name && name[0] == ':' && copy(out, 128, name);
    sd_bus_message_unref(m); return ok;
}
static bool identity(struct context *c) {
    if (!owner(c, c->owner)) { if (!c->reason || strcmp(c->reason, "timeout")) c->reason = "provider-unavailable"; return false; }
    sd_bus_message *m = NULL; uint32_t uid = UINT32_MAX; const char *id = NULL;
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    uint32_t expected = (uint32_t)getuid();
#else
    uint32_t expected = 0;
#endif
    bool ok = call(c, DBUS, DBUS_PATH, DBUS, "GetConnectionUnixUser", &m, "s", c->owner) >= 0 &&
        sd_bus_message_has_signature(m, "u") && sd_bus_message_read(m, "u", &uid) > 0 && uid == expected;
    sd_bus_message_unref(m); m = NULL;
    if (!ok) return fail(c, "access-denied");
    ok = call(c, DBUS, DBUS_PATH, DBUS, "GetId", &m, "") >= 0 && sd_bus_message_has_signature(m, "s") &&
        sd_bus_message_read(m, "s", &id) > 0 && id && strnlen(id, 64) == 32 && strspn(id, "0123456789abcdef") == 32 && copy(c->bus_id, sizeof c->bus_id, id);
    sd_bus_message_unref(m); return ok || fail(c, "protocol-error");
}
// Semantic limits; these do not promise to bound all libsystemd allocations.
static bool skip(sd_bus_message *m, unsigned depth, unsigned *nodes) {
    char type = 0; const char *contents = NULL;
    if (depth > 8 || ++*nodes > 1024 || sd_bus_message_peek_type(m, &type, &contents) <= 0) return false;
    if (type == 'a' || type == 'v' || type == 'r' || type == 'e') {
        if (!contents || strnlen(contents, 256) >= 256 || sd_bus_message_enter_container(m, type, contents) <= 0) return false;
        while (sd_bus_message_at_end(m, 0) == 0) if (!skip(m, depth + 1, nodes)) return false;
        return sd_bus_message_exit_container(m) >= 0;
    }
    if (type == 's' || type == 'o' || type == 'g') {
        const char *s = NULL; return sd_bus_message_read_basic(m, type, &s) > 0 && s && strnlen(s, 513) <= 512;
    }
    if (!type || !strchr("ybnqiuxtd", type)) return false;
    char signature[2] = {type, 0}; return sd_bus_message_skip(m, signature) > 0;
}
static bool value(sd_bus_message *m, int index, int64_t *out) {
    const struct field *f = &fields[index]; char signature[2] = {f->type, 0};
    if (sd_bus_message_enter_container(m, 'v', signature) <= 0) return false;
    double n = 0;
    if (f->type == 'd') { if (sd_bus_message_read(m, "d", &n) <= 0 || !isfinite(n)) return false; }
    else if (f->type == 'b' || f->type == 'i') { int32_t v = 0; if (sd_bus_message_read_basic(m, f->type, &v) <= 0) return false; n = v; }
    else if (f->type == 'u') { uint32_t v = 0; if (sd_bus_message_read(m, "u", &v) <= 0) return false; n = v; }
    else if (f->type == 't') { uint64_t v = 0; if (sd_bus_message_read(m, "t", &v) <= 0) return false; n = (double)v; }
    else { int64_t v = 0; if (sd_bus_message_read(m, "x", &v) <= 0) return false; n = (double)v; }
    if (sd_bus_message_exit_container(m) < 0) return false;
    if (index == RATE) n = fabs(n); // Magnitude only, never infer charge direction from sign.
    if (index == CYCLES && n == -1) { *out = UNKNOWN; return true; }
    if (n < 0 || n > f->high) return false;
    if ((index == START || index == END) && n == UINT32_MAX) { *out = UNKNOWN; return true; }
    if ((index == START || index == END) && n > 100) return false;
    if ((f->zero_unknown && n == 0) || (index == SETTINGS && n > 7) || (index == STATE && n > 6)) *out = UNKNOWN;
    else *out = f->type == 'd' ? (int64_t)(n * 1000.0 + 0.5) : (int64_t)n;
    return true;
}
static bool properties(struct context *c, const char *path, struct row *row) {
    sd_bus_message *m = NULL; bool root = row == NULL;
    if (row) for (int i = 0; i < FIELDS; ++i) row->values[i] = UNKNOWN;
    int r = call(c, c->owner, path, PROPS, "GetAll", &m, "s", root ? UP : DEVICE);
    bool ok = r >= 0 && sd_bus_message_has_signature(m, "a{sv}") && sd_bus_message_enter_container(m, 'a', "{sv}") > 0;
    char keys[64][64] = {{0}}; int count = 0;
    while (ok && (r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *key = NULL;
        if (count == 64) { fail(c, "limit-exceeded"); ok = false; break; }
        ok = sd_bus_message_read(m, "s", &key) > 0 && copy(keys[count], sizeof keys[count], key);
        if (!ok) break;
        for (int j = 0; j < count; ++j) if (!strcmp(keys[j], key)) ok = false;
        if (!ok) break;
        ++count; int field = -1;
        if (row) for (int i = 0; i < FIELDS; ++i) if (!strcmp(fields[i].wire, key)) field = i;
        if (root && !strcmp(key, "OnBattery")) {
            int b = 0;
            ok = sd_bus_message_enter_container(m, 'v', "b") > 0 && sd_bus_message_read(m, "b", &b) > 0 && sd_bus_message_exit_container(m) >= 0;
            if (ok) c->on_battery = b != 0;
        } else if (field >= 0) ok = value(m, field, &row->values[field]);
        else { unsigned nodes = 0; ok = skip(m, 0, &nodes); }
        if (ok) ok = sd_bus_message_exit_container(m) >= 0;
    }
    ok = ok && r == 0 && sd_bus_message_exit_container(m) >= 0 && sd_bus_message_at_end(m, 1) > 0;
    sd_bus_message_unref(m);
    if (row && row->values[TYPE] == UNKNOWN) ok = false;
    return ok || fail(c, "protocol-error");
}
static bool device_path(const char *p) {
    const char *prefix = UP_PATH "/devices/";
    size_t length = p ? strnlen(p, PATH_CAP) : 0;
    return length > strlen(prefix) && length < PATH_CAP && !strncmp(p, prefix, strlen(prefix));
}
static bool display(struct context *c, char path[PATH_CAP]) {
    sd_bus_message *m = NULL; const char *p = NULL;
    bool ok = call(c, c->owner, UP_PATH, UP, "GetDisplayDevice", &m, "") >= 0 && sd_bus_message_has_signature(m, "o") &&
        sd_bus_message_read(m, "o", &p) > 0 && device_path(p) && copy(path, PATH_CAP, p);
    sd_bus_message_unref(m); return ok || fail(c, "protocol-error");
}
static int compare_path(const void *a, const void *b) { return strcmp(a, b); }
static bool enumerate(struct context *c, struct paths *paths) {
    sd_bus_message *m = NULL; const char *p = NULL; paths->count = 0;
    int r = call(c, c->owner, UP_PATH, UP, "EnumerateDevices", &m, "");
    bool ok = r >= 0 && sd_bus_message_has_signature(m, "ao") && sd_bus_message_enter_container(m, 'a', "o") > 0;
    while (ok && (r = sd_bus_message_read(m, "o", &p)) > 0) {
        if (paths->count == DEVICES) { ok = fail(c, "limit-exceeded"); break; }
        if (!device_path(p) || !copy(paths->path[paths->count], PATH_CAP, p)) { ok = false; break; }
        for (int i = 0; i < paths->count; ++i) if (!strcmp(p, paths->path[i])) ok = false;
        ++paths->count;
    }
    ok = ok && r == 0 && sd_bus_message_exit_container(m) >= 0 && sd_bus_message_at_end(m, 1) > 0;
    sd_bus_message_unref(m);
    if (!ok) return fail(c, "protocol-error");
    qsort(paths->path, (size_t)paths->count, PATH_CAP, compare_path); return true;
}
static int changed(sd_bus_message *m, void *userdata, sd_bus_error *error) {
    (void)m; (void)error; struct context *c = userdata;
    ++c->events; c->changed = true;
    if (c->events > 128) fail(c, "limit-exceeded");
    return 0;
}
static bool drain(struct context *c) {
    int r;
    while ((r = sd_bus_process(c->bus, NULL)) > 0) {
        if (c->reason) return false;
        if (now_usec() >= c->deadline) return fail(c, "timeout");
    }
    if (r < 0) return fail(c, "backend-error");
    if (now_usec() >= c->deadline) return fail(c, "timeout");
    return !c->changed || fail(c, "state-conflict");
}
static bool watch(struct context *c) {
    char rule[768];
    for (int i = 0; i < 3; ++i) {
        if (i == 0) (void)snprintf(rule, sizeof rule, "type='signal',sender='%s',path_namespace='%s',interface='%s',member='PropertiesChanged'", c->owner, UP_PATH, PROPS);
        else (void)snprintf(rule, sizeof rule, "type='signal',sender='%s',path='%s',interface='%s',member='%s'", c->owner, UP_PATH, UP, i == 1 ? "DeviceAdded" : "DeviceRemoved");
        if (sd_bus_add_match(c->bus, &c->slots[i], rule, changed, c) < 0) return fail(c, "backend-error");
    }
    return sd_bus_add_match(c->bus, &c->slots[3], "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.freedesktop.UPower'", changed, c) >= 0 || fail(c, "backend-error");
}
static bool row_id(struct context *c, struct row *row, const char *path) {
    char seed[640];
    int n = snprintf(seed, sizeof seed, "synapse.settings.power.batteries.identity/v1|%ju|%s|%s|%s", (uintmax_t)getuid(), c->bus_id, c->owner, path);
    unsigned char digest[32]; unsigned length = 0;
    if (n < 0 || (size_t)n >= sizeof seed || EVP_Digest(seed, (size_t)n, digest, &length, EVP_sha256(), NULL) != 1 || length != 32) return fail(c, "backend-error");
    for (unsigned i = 0; i < length; ++i) (void)snprintf(row->id + 2 * i, 3, "%02x", digest[i]);
    return true;
}
static bool collect(struct context *c) {
    if (!identity(c) || !watch(c) || !properties(c, UP_PATH, NULL)) return false;
    struct paths first = {0}, last = {0}; char aggregate[PATH_CAP], final_aggregate[PATH_CAP], final_owner[128];
    if (!display(c, aggregate) || !enumerate(c, &first)) return false;
    for (int i = 0; i < first.count; ++i) {
        if (!strcmp(aggregate, first.path[i])) continue; // Never a physical mutation target.
        struct row row = {0};
        if (!properties(c, first.path[i], &row) || !drain(c)) return false;
        if (row.values[TYPE] != 2) continue;
        if (row.values[SUPPLY] == UNKNOWN) return fail(c, "protocol-error");
        if (!row.values[SUPPLY]) continue; // Peripheral batteries are not laptop supplies.
        if (row.values[PRESENT] == UNKNOWN) return fail(c, "protocol-error");
        if (c->count == BATTERIES) return fail(c, "limit-exceeded");
        if (!row_id(c, &row, first.path[i])) return false;
        if (row.values[PRESENT] == 0) for (int j = STATE; j < FIELDS; ++j) row.values[j] = UNKNOWN;
        if (row.values[FULL] == UNKNOWN || row.values[DESIGN] == UNKNOWN) row.values[HEALTH] = UNKNOWN;
        if (row.values[STATE] != 1) row.values[FULL_TIME] = UNKNOWN;
        if (row.values[STATE] != 2) row.values[EMPTY_TIME] = UNKNOWN;
        if (row.values[STATE] != 1 && row.values[STATE] != 2) row.values[RATE] = UNKNOWN;
        c->rows[c->count++] = row;
    }
    if (!enumerate(c, &last) || !display(c, final_aggregate) || !owner(c, final_owner) || !drain(c)) return false;
    if (first.count != last.count || strcmp(c->owner, final_owner) || strcmp(aggregate, final_aggregate)) return fail(c, "state-conflict");
    for (int i = 0; i < first.count; ++i) if (strcmp(first.path[i], last.path[i])) return fail(c, "state-conflict");
    return true;
}
static const char *state_name(int64_t state) {
    static const char *const names[] = {"unknown", "charging", "discharging", "empty", "fully-charged", "pending-charge", "pending-discharge"};
    return state >= 0 && state <= 6 ? names[state] : names[0];
}
static void oom(void) { fputs("system-controls: allocation failure\n", stderr); exit(1); }
static json_object *checked(json_object *o) { if (!o) oom(); return o; }
static void member(json_object *o, const char *key, json_object *v) { if (json_object_object_add(o, key, v) < 0) oom(); }
static void text(json_object *o, const char *key, const char *v) { member(o, key, checked(json_object_new_string(v))); }
static void emit_number(json_object *o, int index, int64_t v) {
    member(o, fields[index].json, v == UNKNOWN ? NULL : checked(fields[index].type == 'b' ? json_object_new_boolean(v != 0) : json_object_new_int64(v)));
}
int sc_batteries_command(bool json) {
    struct context c = {.on_battery = -1}; bool available = false;
    uint64_t now = now_usec(); c.deadline = now == UINT64_MAX ? 0 : now + 11000000u;
    (void)unsetenv("SYSTEMD_LOG_LEVEL"); (void)unsetenv("SYSTEMD_LOG_TARGET");
    if (getuid() != geteuid() || getgid() != getegid()) fail(&c, "access-denied");
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    const char *address = getenv("SYNAPSE_SYSTEM_TEST_BUS");
    if (!address || !*address) address = "unix:path=/nonexistent";
#else
    const char *address = "unix:path=/run/dbus/system_bus_socket";
#endif
    if (!c.reason) {
        int r = sd_bus_new(&c.bus);
        if (r >= 0) r = sd_bus_set_address(c.bus, address);
        if (r >= 0) r = sd_bus_set_bus_client(c.bus, 1);
        if (r >= 0) r = sd_bus_start(c.bus);
        if (r < 0) fail(&c, "provider-unavailable");
        else { (void)sd_bus_set_method_call_timeout(c.bus, 1000000u); available = collect(&c); }
    }
    for (int i = 0; i < 4; ++i) sd_bus_slot_unref(c.slots[i]);
    sd_bus_flush_close_unref(c.bus);
    json_object *o = checked(json_object_new_object()), *rows = checked(json_object_new_array());
    text(o, "schema", "synapse.settings.power.batteries.inventory/v1");
    member(o, "available", checked(json_object_new_boolean(available)));
    text(o, "reason", available ? "none" : c.reason ? c.reason : "backend-error");
    member(o, "onBattery", available && c.on_battery >= 0 ? checked(json_object_new_boolean(c.on_battery)) : NULL);
    member(o, "items", rows);
    if (!json) printf("Read-only UPower snapshot; no refresh, charging limit or policy change requested.\nStatus: %s\nOn battery (provider): %s\n", available ? "none" : c.reason ? c.reason : "backend-error", !available || c.on_battery < 0 ? "unknown" : c.on_battery ? "true" : "false");
    if (available) for (int i = 0; i < c.count; ++i) {
        const struct row *row = &c.rows[i]; json_object *r = checked(json_object_new_object()); text(r, "id", row->id);
        for (int j = PRESENT; j < FIELDS; ++j) {
            if (j == STATE) text(r, "state", state_name(row->values[j]));
            else emit_number(r, j, row->values[j]);
        }
        if (json_object_array_add(rows, r) < 0) oom();
        if (!json) {
            printf("Battery: %d\n  present: %s\n  state: %s\n", i + 1, row->values[PRESENT] ? "true" : "false", state_name(row->values[STATE]));
            for (int j = UPDATED; j < FIELDS; ++j) {
                printf("  %s: ", fields[j].json);
                if (row->values[j] == UNKNOWN) puts("unknown");
                else if (fields[j].type == 'b') puts(row->values[j] ? "true" : "false");
                else printf("%lld\n", (long long)row->values[j]);
            }
        }
    }
    if (!json) puts("Provider estimates and configured limits are not physical enforcement, freshness or persistence proof.");
    if (json) puts(json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
    json_object_put(o); return available ? 0 : 3;
}

// SPDX-License-Identifier: MIT
// Finite, headless system-controls core. No service activation or background policy.
#define _GNU_SOURCE
#include <systemd/sd-bus.h>
#include "pairing.h"
#include "rfkill.h"
#include "outputs.h"
#include "power.h"
#include "batteries.h"
#include <json-c/json.h>
#include <openssl/evp.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define LIMIT 48
#define PPD "org.freedesktop.UPower.PowerProfiles"
#define PPD_PATH "/org/freedesktop/UPower/PowerProfiles"
#define BLUEZ "org.bluez"
#define LOGIN "org.freedesktop.login1"
#define SESSION "/org/freedesktop/login1/session/auto"
#define BACKLIGHT "/sys/class/backlight"
#define VERSION "0.1.0-dev11"

struct item {
    char id[65], kind[16], label[256], state[16], path[512], key[128];
    char adapter[512], address_type[16], power_state[20];
    int level, raw, maximum;
    bool writable, powered, discovering, paired, connected, pairable, trusted, blocked;
    unsigned seen;
    dev_t dev;
    ino_t ino;
};
struct inventory {
    char domain[16], owner[128], bus_id[64], session_id[64], reason[32], revision[65];
    bool available;
    int count, holds;
    struct item items[LIMIT];
};
static sd_bus *bus;
static const char *backlight_root = BACKLIGHT;
static bool output_json;
static uint64_t deadline_usec;
static uint64_t monotonic_usec(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0) return UINT64_MAX;
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static bool copy(char *dst, size_t size, const char *src) {
    if (!src || strlen(src) >= size) return false;
    memcpy(dst, src, strlen(src) + 1);
    return true;
}
static bool token(const char *s) {
    if (!s || strlen(s) != 64) return false;
    for (int i = 0; i < 64; ++i)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    return true;
}
static bool number(const char *s, int *value) {
    if (!s || !*s || strlen(s) > 10) return false;
    for (const char *p = s; *p; ++p) if (*p < '0' || *p > '9') return false;
    errno = 0;
    char *end = NULL;
    long n = strtol(s, &end, 10);
    if (errno || !end || *end || n > INT_MAX) return false;
    *value = (int)n;
    return true;
}
static bool component(const char *s) {
    if (!s || !*s || strlen(s) > 127 || !strcmp(s, ".") || !strcmp(s, "..")) return false;
    for (; *s; ++s)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
              (*s >= '0' && *s <= '9') || *s == '_' || *s == '-' || *s == '.')) return false;
    return true;
}
static void label(char out[256], const char *s, const char *fallback) {
    bool safe = s && *s && strlen(s) < 256;
    if (safe) {
        for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
            if (*p < 32 || *p == 127 || (*p == 0xc2 && p[1] >= 0x80 && p[1] <= 0x9f) ||
                (*p == 0xe2 && p[1] == 0x80 && p[2] >= 0xaa && p[2] <= 0xae) ||
                (*p == 0xe2 && p[1] == 0x81 && p[2] >= 0xa6 && p[2] <= 0xa9)) safe = false;
        // Default BlueZ aliases can be MAC addresses; do not expose them, even embedded.
        for (size_t i = 0; i + 17 <= strlen(s); ++i) {
            bool mac = true;
            for (int j = 0; j < 17; ++j)
                if (j % 3 == 2 ? s[i + (size_t)j] != ':' : !isxdigit((unsigned char)s[i + (size_t)j])) mac = false;
            if (mac) safe = false;
        }
    }
    (void)copy(out, 256, safe ? s : fallback);
}
static bool digest(const void *data, size_t size, char out[65]) {
    unsigned char result[32]; unsigned n = 0;
    if (EVP_Digest(data, size, result, &n, EVP_sha256(), NULL) != 1 || n != 32) return false;
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < n; ++i) { out[i * 2] = hex[result[i] >> 4]; out[i * 2 + 1] = hex[result[i] & 15]; }
    out[64] = 0; return true;
}
static int fail(struct inventory *s, const char *reason) {
    s->available = false; s->count = 0; s->holds = 0; s->revision[0] = 0;
    (void)copy(s->reason, sizeof s->reason, reason);
    return 3;
}
static int call_bounded(uint64_t ceiling, const char *dest, const char *path, const char *interface,
                const char *method, sd_bus_message **reply, const char *types, ...) {
    if (!bus) return -ENOTCONN;
    uint64_t now = monotonic_usec();
    if (now >= deadline_usec) return -ETIMEDOUT;
    uint64_t timeout = deadline_usec - now;
    if (timeout > ceiling) timeout = ceiling;
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(bus, &m, dest, path, interface, method);
    if (r >= 0) r = sd_bus_message_set_auto_start(m, 0);
    if (r >= 0) r = sd_bus_message_set_allow_interactive_authorization(m, 0);
    va_list ap; va_start(ap, types);
    if (r >= 0) r = sd_bus_message_appendv(m, types, ap);
    va_end(ap);
    if (r >= 0) r = sd_bus_call(bus, m, timeout, NULL, reply);
    sd_bus_message_unref(m);
    return r;
}
#define call(...) call_bounded(1000000u, __VA_ARGS__)
static bool owner(const char *name, char out[128]) {
    sd_bus_message *m = NULL; const char *s = NULL;
    bool ok = call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                   "GetNameOwner", &m, "s", name) >= 0 && sd_bus_message_read(m, "s", &s) > 0 &&
              s && s[0] == ':' && copy(out, 128, s);
    sd_bus_message_unref(m); return ok;
}
static sd_bus_message *property(const char *dest, const char *path,
                               const char *iface, const char *name, const char *sig) {
    sd_bus_message *m = NULL;
    if (call(dest, path, "org.freedesktop.DBus.Properties", "Get", &m, "ss", iface, name) < 0 ||
        sd_bus_message_enter_container(m, 'v', sig) <= 0) { sd_bus_message_unref(m); return NULL; }
    return m;
}
static bool property_string(const char *dest, const char *path, const char *iface,
                            const char *name, char *out, size_t size) {
    const char *s = NULL; sd_bus_message *m = property(dest, path, iface, name, "s");
    bool ok = m && sd_bus_message_read(m, "s", &s) > 0 && copy(out, size, s);
    sd_bus_message_unref(m); return ok;
}
static bool profile_name(const char *s) {
    return s && (!strcmp(s, "power-saver") || !strcmp(s, "balanced") || !strcmp(s, "performance"));
}
static int power_inventory(struct inventory *s) {
    char active[128];
    if (!owner(PPD, s->owner)) return fail(s, "provider-unavailable");
    if (!property_string(s->owner, PPD_PATH, PPD, "ActiveProfile", active, sizeof active) || !profile_name(active))
        return fail(s, "unsupported-provider");
    sd_bus_message *m = property(s->owner, PPD_PATH, PPD, "ActiveProfileHolds", "aa{sv}");
    if (!m || sd_bus_message_enter_container(m, 'a', "a{sv}") <= 0) { sd_bus_message_unref(m); return fail(s, "backend-error"); }
    int r;
    while ((r = sd_bus_message_skip(m, "a{sv}")) > 0) {
        if (++s->holds > 32) { sd_bus_message_unref(m); return fail(s, "limit-exceeded"); }
    }
    sd_bus_message_unref(m);
    if (r < 0) return fail(s, "backend-error");
    m = property(s->owner, PPD_PATH, PPD, "Profiles", "aa{sv}");
    if (!m || sd_bus_message_enter_container(m, 'a', "a{sv}") <= 0) { sd_bus_message_unref(m); return fail(s, "backend-error"); }
    bool found = false;
    while ((r = sd_bus_message_enter_container(m, 'a', "{sv}")) > 0) {
        if (s->count >= 3) { r = -E2BIG; break; }
        struct item *it = &s->items[s->count++];
        (void)copy(it->kind, sizeof it->kind, "profile");
        int n = 0;
        while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
            const char *key = NULL, *v = NULL;
            if (++n > 16 || sd_bus_message_read(m, "s", &key) <= 0) { r = -EINVAL; break; }
            if (!strcmp(key, "Profile")) {
                if (it->key[0] || sd_bus_message_enter_container(m, 'v', "s") <= 0 ||
                    sd_bus_message_read(m, "s", &v) <= 0 || !profile_name(v) ||
                    !copy(it->key, sizeof it->key, v)) { r = -EINVAL; break; }
                (void)sd_bus_message_exit_container(m);
            } else if (sd_bus_message_skip(m, "v") < 0) { r = -EINVAL; break; }
            (void)sd_bus_message_exit_container(m);
        }
        if (r < 0 || !it->key[0]) { r = -EINVAL; break; }
        (void)sd_bus_message_exit_container(m);
        for (int i = 0; i < s->count - 1; ++i) if (!strcmp(s->items[i].key, it->key)) { r = -EINVAL; break; }
        if (r < 0) break;
        (void)copy(it->label, sizeof it->label, it->key);
        bool selected = !strcmp(active, it->key);
        found |= selected; it->level = selected ? 1 : 0;
        (void)copy(it->state, sizeof it->state, selected ? "active" : "available");
        it->writable = s->holds == 0 && !selected;
    }
    sd_bus_message_unref(m);
    if (r < 0 || !found) return fail(s, "unsupported-provider");
    if (s->holds) (void)copy(s->reason, sizeof s->reason, "profile-held");
    return 0;
}
static bool read_number(int dir, const char *name, int *value) {
    char b[32]; int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    ssize_t n = read(fd, b, sizeof b - 1); close(fd);
    if (n <= 0 || n >= (ssize_t)sizeof b - 1) return false;
    if (memchr(b, 0, (size_t)n)) return false;
    b[n] = 0;
    while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == ' ')) b[--n] = 0;
    return number(b, value);
}
static int display_inventory(struct inventory *s) {
    DIR *d = opendir(backlight_root);
    if (!d) return fail(s, "no-devices");
    bool login = owner(LOGIN, s->owner);
    bool local_active = false;
    sd_bus_message *m = login ? property(s->owner, SESSION, "org.freedesktop.login1.Session", "Active", "b") : NULL;
    int active = 0;
    if (m && sd_bus_message_read(m, "b", &active) > 0) local_active = active != 0;
    sd_bus_message_unref(m);
    if (!login || !property_string(s->owner, SESSION, "org.freedesktop.login1.Session", "Id", s->session_id, sizeof s->session_id)
        || !component(s->session_id)) local_active = false;
    struct dirent *entry;
    while ((entry = readdir(d))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (!component(entry->d_name) || s->count >= 8) { closedir(d); return fail(s, "limit-exceeded"); }
        struct item *it = &s->items[s->count];
        // The class symlink is kernel-owned. Files within the exact opened device are no-follow.
        int fd = openat(dirfd(d), entry->d_name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        struct stat st;
        bool ok = fd >= 0 && fstat(fd, &st) == 0 && read_number(fd, "max_brightness", &it->maximum) &&
                  read_number(fd, "brightness", &it->raw) && it->maximum > 0 && it->raw <= it->maximum;
        if (fd >= 0) close(fd);
        if (!ok) { closedir(d); return fail(s, "backend-error"); }
        it->dev = st.st_dev; it->ino = st.st_ino;
        (void)copy(it->key, sizeof it->key, entry->d_name);
        label(it->label, entry->d_name, "Backlight");
        (void)copy(it->kind, sizeof it->kind, "backlight");
        (void)copy(it->state, sizeof it->state, "available");
        it->level = (int)(((int64_t)it->raw * 100 + it->maximum / 2) / it->maximum);
        it->writable = login && local_active;
        ++s->count;
    }
    closedir(d);
    if (!s->count) return fail(s, "no-devices");
    if (!login || !local_active) (void)copy(s->reason, sizeof s->reason, "session-unavailable");
    return 0;
}
static int bluetooth_inventory(struct inventory *s) {
    if (!owner(BLUEZ, s->owner)) return fail(s, "provider-unavailable");
    sd_bus_message *m = NULL;
    if (call(s->owner, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", &m, "") < 0 ||
        sd_bus_message_enter_container(m, 'a', "{oa{sa{sv}}}") <= 0) { sd_bus_message_unref(m); return fail(s, "backend-error"); }
    int r = 0, objects = 0;
    while ((r = sd_bus_message_enter_container(m, 'e', "oa{sa{sv}}")) > 0) {
        const char *path = NULL;
        if (++objects > 256 || sd_bus_message_read(m, "o", &path) <= 0 || strlen(path) >= 512 ||
            sd_bus_message_enter_container(m, 'a', "{sa{sv}}") <= 0) { r = -E2BIG; break; }
        int interfaces = 0;
        while ((r = sd_bus_message_enter_container(m, 'e', "sa{sv}")) > 0) {
            const char *iface = NULL;
            if (++interfaces > 16 || sd_bus_message_read(m, "s", &iface) <= 0) { r = -E2BIG; break; }
            bool adapter = !strcmp(iface, "org.bluez.Adapter1"), device = !strcmp(iface, "org.bluez.Device1");
            if (!adapter && !device) {
                if (sd_bus_message_skip(m, "a{sv}") < 0) { r = -EINVAL; break; }
                (void)sd_bus_message_exit_container(m); continue;
            }
            if (s->count >= LIMIT || sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) { r = -E2BIG; break; }
            struct item *it = &s->items[s->count++];
            (void)copy(it->path, sizeof it->path, path);
            (void)copy(it->kind, sizeof it->kind, adapter ? "adapter" : "device");
            int fields = 0;
            while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
                const char *key = NULL, *text = NULL;
                if (++fields > 64 || sd_bus_message_read(m, "s", &key) <= 0) { r = -E2BIG; break; }
                unsigned flag = !strcmp(key, "Powered") ? 1u : !strcmp(key, "Discovering") ? 2u :
                                !strcmp(key, "Paired") ? 4u : !strcmp(key, "Connected") ? 8u :
                                !strcmp(key, "Alias") ? 16u : device && !strcmp(key, "Adapter") ? 32u :
                                !strcmp(key, "Address") ? 64u : device && !strcmp(key, "AddressType") ? 128u :
                                device && !strcmp(key, "Trusted") ? 256u : device && !strcmp(key, "Blocked") ? 512u :
                                adapter && !strcmp(key, "PowerState") ? 1024u : 0u;
                if (flag && (it->seen & flag)) { r = -EINVAL; break; }
                it->seen |= flag;
                if (flag == 16u) {
                    if (sd_bus_message_enter_container(m, 'v', "s") <= 0 || sd_bus_message_read(m, "s", &text) <= 0) { r = -EINVAL; break; }
                    label(it->label, text, adapter ? "Bluetooth adapter" : "Bluetooth device");
                    (void)sd_bus_message_exit_container(m);
                } else if (flag == 1024u) {
                    if (sd_bus_message_enter_container(m, 'v', "s") <= 0 || sd_bus_message_read(m, "s", &text) <= 0 ||
                        (strcmp(text, "on") && strcmp(text, "off") && strcmp(text, "off-enabling") &&
                         strcmp(text, "on-disabling") && strcmp(text, "off-blocked")) ||
                        !copy(it->power_state, sizeof it->power_state, text)) { r = -EINVAL; break; }
                    (void)sd_bus_message_exit_container(m);
                } else if (flag >= 32u && flag <= 128u) {
                    const char *sig = flag == 32u ? "o" : "s";
                    if (sd_bus_message_enter_container(m, 'v', sig) <= 0 || sd_bus_message_read(m, sig, &text) <= 0 ||
                        !(flag == 32u ? copy(it->adapter, sizeof it->adapter, text) :
                          flag == 64u ? copy(it->key, sizeof it->key, text) :
                          ((!strcmp(text, "public") || !strcmp(text, "random")) && copy(it->address_type, sizeof it->address_type, text)))) { r = -EINVAL; break; }
                    (void)sd_bus_message_exit_container(m);
                } else if (flag) {
                    int v = 0;
                    if (sd_bus_message_enter_container(m, 'v', "b") <= 0 || sd_bus_message_read(m, "b", &v) <= 0) { r = -EINVAL; break; }
                    if (flag == 1u) it->powered = v != 0;
                    if (flag == 2u) it->discovering = v != 0;
                    if (flag == 4u) it->paired = v != 0;
                    if (flag == 8u) it->connected = v != 0;
                    if (flag == 256u) it->trusted = v != 0;
                    if (flag == 512u) it->blocked = v != 0;
                    (void)sd_bus_message_exit_container(m);
                } else if (sd_bus_message_skip(m, "v") < 0) { r = -EINVAL; break; }
                (void)sd_bus_message_exit_container(m);
            }
            if (r < 0 || (it->seen & (adapter ? 3u : 12u)) != (adapter ? 3u : 12u)) { r = -EINVAL; break; }
            if (!it->label[0]) label(it->label, NULL, adapter ? "Bluetooth adapter" : "Bluetooth device");
            (void)copy(it->state, sizeof it->state, adapter ? (it->powered ? "on" : "off") :
                       it->connected ? "connected" : it->paired ? "paired" : "unpaired");
            it->writable = adapter && it->powered;
            (void)sd_bus_message_exit_container(m);
            (void)sd_bus_message_exit_container(m);
        }
        if (r < 0) break;
        (void)sd_bus_message_exit_container(m);
        (void)sd_bus_message_exit_container(m);
    }
    sd_bus_message_unref(m);
    if (r < 0) return fail(s, r == -E2BIG ? "limit-exceeded" : "backend-error");
    if (!s->count) return fail(s, "no-devices");
    for (int i = 0; i < s->count; ++i) {
        struct item *it = &s->items[i];
        if (strcmp(it->kind, "device") || (it->seen & 224u) != 224u || it->paired || it->blocked) continue;
        for (int j = 0; j < s->count; ++j)
            if (!strcmp(s->items[j].kind, "adapter") && !strcmp(it->adapter, s->items[j].path))
                it->pairable = s->items[j].powered;
    }
    return 0;
}
enum bt_control { BT_CONNECT, BT_DISCONNECT, BT_TRUST, BT_UNTRUST, BT_RADIO_ON, BT_RADIO_OFF, BT_CONTROL_COUNT };
static const char *const bt_controls[] = {"connect", "disconnect", "trust", "untrust", "radio-on", "radio-off"};
static const char *const bt_effects[] = {
    "Connect eligible profiles; existing agents and Audio policy may react. Connected does not prove every service works.",
    "Disconnect the entire device, including input/audio and other applications; non-trusted LE incoming may be disabled.",
    "Change device trust, which BlueZ may persist; future service authorizations may change. Readback does not prove disk storage. No connection requested.",
    "Remove device trust, which BlueZ may persist. Readback does not prove disk storage. Existing connections and pairing are not removed.",
    "Power on this adapter; existing policy may reconnect devices. No rfkill unblock or persistence is requested.",
    "Power off this adapter; input/audio, discovery and pairing may stop. BlueZ may remove temporary devices and change discoverability. No automatic recovery."
};
static int bt_action(const char *name) {
    for (int i = 0; i < BT_CONTROL_COUNT; ++i) if (!strcmp(name, bt_controls[i])) return i;
    return -1;
}
static bool bt_address(const char *s) {
    if (strlen(s) != 17) return false;
    for (int i = 0; i < 17; ++i)
        if (i % 3 == 2 ? s[i] != ':' : !isxdigit((unsigned char)s[i])) return false;
    return true;
}
static const struct item *bt_adapter(const struct inventory *s, const struct item *it) {
    if (!it) return NULL;
    if (!strcmp(it->kind, "adapter")) return it;
    for (int i = 0; i < s->count; ++i)
        if (!strcmp(s->items[i].kind, "adapter") && !strcmp(s->items[i].path, it->adapter)) return &s->items[i];
    return NULL;
}
static bool bt_stable_radio(const struct item *a) {
    return a && (!a->power_state[0] || !strcmp(a->power_state, a->powered ? "on" : "off"));
}
static bool bt_allowed(const struct inventory *s, const struct item *it, int action) {
    const struct item *a = bt_adapter(s, it);
    if (!it || !a || !bt_address(a->key)) return false;
    if (action == BT_RADIO_ON || action == BT_RADIO_OFF)
        return it == a && bt_stable_radio(a) && a->powered != (action == BT_RADIO_ON);
    if (strcmp(it->kind, "device") || (it->seen & 224u) != 224u || !bt_address(it->key)) return false;
    if (action == BT_UNTRUST) return (it->seen & 256u) && it->trusted;
    if (action == BT_TRUST) return (it->seen & 768u) == 768u && it->paired && !it->trusted && !it->blocked;
    if (!bt_stable_radio(a) || !a->powered) return false;
    if (action == BT_DISCONNECT) return it->connected;
    return action == BT_CONNECT && (it->seen & 512u) && it->paired && !it->blocked && !it->connected;
}
static const char *const forget_effects =
    "Request removal of local pairing/cache. Input/audio, connections and pairing may stop. BlueZ may also clear device blocking. "
    "No remote erase, durable/secure-erasure proof or automatic undo. Radio must already be on.";
static bool bt_forget_allowed(const struct inventory *s, const struct item *it) {
    const struct item *a = bt_adapter(s, it);
    if (!it || strcmp(it->kind, "device") || (it->seen & 224u) != 224u || !bt_address(it->key) ||
        !a || !bt_address(a->key) || !a->powered || !bt_stable_radio(a)) return false;
    for (int i = 0; i < s->count; ++i) {
        const struct item *other = &s->items[i];
        if (other != it && !strcmp(other->kind, "device") && !strcmp(other->adapter, it->adapter) &&
            !strcasecmp(other->key, it->key)) return false;
    }
    return true;
}
static int block_action(const char *name) { return !strcmp(name, "block") ? 1 : !strcmp(name, "unblock") ? 0 : -1; }
static const char *const block_effects[] = {
    "Remove device blocking; BlueZ may probe profiles and policy may reconnect. No trust, pairing, radio/rfkill or automatic restoration requested. Readback is not kernel enforcement or durable storage proof.",
    "Request rejection of incoming connections and removal of device profiles; input/audio and other activity may stop even before a setter error. No pairing/key removal or automatic undo. Blocked does not prove disconnection, kernel enforcement or durable storage."
};
static bool bt_block_known(const struct inventory *s, const struct item *it) {
    const struct item *a = bt_adapter(s, it);
    if (!it || strcmp(it->kind, "device") || (it->seen & 736u) != 736u || !bt_address(it->key) || !a || !bt_address(a->key)) return false;
    for (int i = 0; i < s->count; ++i) {
        const struct item *other = &s->items[i];
        if (other != it && !strcmp(other->kind, "device") && !strcmp(other->adapter, it->adapter) && !strcasecmp(other->key, it->key)) return false;
    }
    return true; // Device policy, not a Powered/rfkill transaction.
}
static bool bt_scan_allowed(const struct inventory *s, const struct item *it) {
    if (!it || strcmp(it->kind, "adapter") || !bt_address(it->key) || !it->powered || !bt_stable_radio(it)) return false;
    for (int i = 0; i < s->count; ++i)
        if (&s->items[i] != it && !strcmp(s->items[i].kind, "adapter") &&
            (!strcmp(s->items[i].path, it->path) || !strcasecmp(s->items[i].key, it->key))) return false;
    return true;
}
static int compare_items(const void *a, const void *b) {
    return strcmp(((const struct item *)a)->id, ((const struct item *)b)->id);
}
static int collect(struct inventory *s, const char *domain) {
    memset(s, 0, sizeof *s); (void)copy(s->domain, sizeof s->domain, domain);
    (void)copy(s->reason, sizeof s->reason, "none");
    if (bus) {
        sd_bus_message *m = NULL; const char *id = NULL;
        bool ok = call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetId", &m, "") >= 0
            && sd_bus_message_read(m, "s", &id) > 0 && copy(s->bus_id, sizeof s->bus_id, id);
        sd_bus_message_unref(m);
        if (!ok) return fail(s, "backend-error");
    }
    int r = !strcmp(domain, "display") ? display_inventory(s) : !bus ? fail(s, "provider-unavailable") :
            !strcmp(domain, "power") ? power_inventory(s) : bluetooth_inventory(s);
    if (r) return r;
    s->available = true;
    for (int i = 0; i < s->count; ++i) {
        struct item *it = &s->items[i]; char identity[1024];
        int n = snprintf(identity, sizeof identity, "%lu|%s|%s|%s|%s|%s|%s|%llu|%llu|%d", (unsigned long)getuid(),
                         domain, s->bus_id, s->owner, it->kind, it->path, it->key,
                         (unsigned long long)it->dev, (unsigned long long)it->ino, it->maximum);
        if (n < 0 || (size_t)n >= sizeof identity || !digest(identity, (size_t)n, it->id)) return fail(s, "backend-error");
    }
    qsort(s->items, (size_t)s->count, sizeof s->items[0], compare_items);
    for (int i = 1; i < s->count; ++i) if (!strcmp(s->items[i-1].id, s->items[i].id)) return fail(s, "backend-error");
    // The structure is zero-initialized; hashing it is process-local, not a public serialization contract.
    // revision is intentionally empty during hashing; no raw identity is emitted.
    if (!digest(s, sizeof *s, s->revision)) return fail(s, "backend-error");
    return 0;
}
static void allocation_failure(void) { fputs("system-controls: allocation failure\n", stderr); exit(1); }
static void member(json_object *o, const char *key, json_object *value) {
    if (!o || !value || json_object_object_add(o, key, value) < 0) allocation_failure();
}
static void str(json_object *o, const char *key, const char *value) { member(o, key, json_object_new_string(value)); }
static void boolean(json_object *o, const char *key, bool value) { member(o, key, json_object_new_boolean(value)); }
static void integer(json_object *o, const char *key, int value) { member(o, key, json_object_new_int(value)); }
static json_object *inventory_json(const struct inventory *s) {
    json_object *o = json_object_new_object(), *a = json_object_new_array();
    if (!a) allocation_failure();
    str(o, "schema", "synapse.settings.system.inventory/v1"); str(o, "domain", s->domain);
    boolean(o, "available", s->available); str(o, "reason", s->reason);
    str(o, "revision", s->revision); integer(o, "holds", s->holds);
    for (int i = 0; i < s->count; ++i) {
        const struct item *it = &s->items[i]; json_object *j = json_object_new_object();
        str(j, "id", it->id); str(j, "kind", it->kind); str(j, "label", it->label);
        str(j, "state", it->state); integer(j, "level", it->level); boolean(j, "writable", it->writable);
        if (!strcmp(s->domain, "bluetooth")) {
            boolean(j, "pairable", it->pairable);
            boolean(j, "forgettable", bt_forget_allowed(s, it));
            if ((it->seen & 256u) && !strcmp(it->kind, "device")) boolean(j, "trusted", it->trusted);
            if (!strcmp(it->kind, "adapter")) {
                str(j, "radioState", it->power_state[0] ? it->power_state : "unknown");
                boolean(j, "scanAvailable", bt_scan_allowed(s, it));
                boolean(j, "discovering", it->discovering);
            }
            json_object *controls = json_object_new_array();
            if (!controls) allocation_failure();
            for (int action = 0; action < BT_CONTROL_COUNT; ++action) if (bt_allowed(s, it, action)) {
                json_object *name = json_object_new_string(bt_controls[action]);
                if (!name || json_object_array_add(controls, name) < 0) allocation_failure();
            }
            member(j, "controls", controls);
            if (!strcmp(it->kind, "device")) {
                if (it->seen & 512u) boolean(j, "blocked", it->blocked);
                json_object *actions = json_object_new_array();
                if (!actions) allocation_failure();
                if (bt_block_known(s, it)) {
                    json_object *name = json_object_new_string(it->blocked ? "unblock" : "block");
                    if (!name || json_object_array_add(actions, name) < 0) allocation_failure();
                }
                member(j, "blockControls", actions);
            }
        }
        if (json_object_array_add(a, j) < 0) allocation_failure();
    }
    member(o, "items", a); return o;
}
static void emit(json_object *o) {
    if (output_json) {
        const char *text = json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN);
        if (!text) allocation_failure();
        puts(text);
    }
    else {
        json_object *v = NULL;
        if (json_object_object_get_ex(o, "items", &v)) {
            printf("Domain: %s\nAvailable: %s\nReason: %s\n",
                   json_object_get_string(json_object_object_get(o, "domain")),
                   json_object_get_boolean(json_object_object_get(o, "available")) ? "yes" : "no",
                   json_object_get_string(json_object_object_get(o, "reason")));
            for (size_t i = 0; i < json_object_array_length(v); ++i) {
                json_object *it = json_object_array_get_idx(v, i);
                printf("%s  %s  %s  %d\n", json_object_get_string(json_object_object_get(it, "id")),
                       json_object_get_string(json_object_object_get(it, "label")),
                       json_object_get_string(json_object_object_get(it, "state")),
                       json_object_get_int(json_object_object_get(it, "level")));
                json_object *blocked = NULL;
                if (json_object_object_get_ex(it, "blocked", &blocked)) printf("  Blocked: %s\n", json_object_get_boolean(blocked) ? "yes" : "no");
            }
        } else {
            printf("Status: %s\nReason: %s\n", json_object_get_string(json_object_object_get(o, "status")),
                   json_object_get_string(json_object_object_get(o, "reason")));
            if (json_object_object_get_ex(o, "action", &v)) {
                const char *action = json_object_get_string(v);
                int index = bt_action(action);
                if (index >= 0) printf("Action: %s\nTarget: %s\nEffects: %s\nKnown connected devices in scope: %d\n",
                    action, json_object_get_string(json_object_object_get(o, "label")), bt_effects[index],
                    json_object_get_int(json_object_object_get(o, "connectedDevices")));
                if (!strcmp(action, "forget")) printf("Action: forget\nTarget: %s\nEffects: %s\nKnown connected devices in scope: %d\n",
                    json_object_get_string(json_object_object_get(o, "label")), forget_effects,
                    json_object_get_int(json_object_object_get(o, "connectedDevices")));
                int block = block_action(action);
                if (block >= 0) printf("Action: %s\nTarget: %s\nEffects: %s\nKnown connected devices in scope: %d\n",
                    action, json_object_get_string(json_object_object_get(o, "label")), block_effects[block],
                    json_object_get_int(json_object_object_get(o, "connectedDevices")));
            }
            if (json_object_object_get_ex(o, "confirmation", &v)) printf("Confirmation: %s\n", json_object_get_string(v));
        }
    }
    json_object_put(o);
}
static struct item *find_item(struct inventory *s, const char *id) {
    for (int i = 0; i < s->count; ++i) if (!strcmp(s->items[i].id, id)) return &s->items[i];
    return NULL;
}
static bool confirmation(const struct inventory *s, const char *id, int value, char out[65]) {
    char b[256];
    int n = snprintf(b, sizeof b, "synapse.settings.system.plan/v1|%s|%s|%s|%d", s->domain, s->revision, id, value);
    return n > 0 && (size_t)n < sizeof b && digest(b, (size_t)n, out);
}
static bool valid_request(const struct item *it, int value) {
    return it && it->writable && ((!strcmp(it->kind, "backlight") && value >= 1 && value <= 100) ||
           ((!strcmp(it->kind, "profile") || !strcmp(it->kind, "adapter")) && value == 1));
}
static int mutate(const struct inventory *s, const struct item *it, int value) {
    sd_bus_message *m = NULL; int r = -EINVAL;
    if (!strcmp(it->kind, "profile")) {
        r = call(s->owner, PPD_PATH, "org.freedesktop.DBus.Properties", "Set", &m, "ssv", PPD, "ActiveProfile", "s", it->key);
    } else if (!strcmp(it->kind, "backlight")) {
        int raw = (int)(((int64_t)value * it->maximum + 50) / 100);
        if (raw < 1) raw = 1;
        r = call(s->owner, SESSION, "org.freedesktop.login1.Session", "SetBrightness", &m, "ssu", "backlight", it->key, (uint32_t)raw);
    } else if (!strcmp(it->kind, "adapter")) {
        r = call(s->owner, it->path, "org.bluez.Adapter1", "StartDiscovery", &m, "");
        sd_bus_message_unref(m); m = NULL;
        if (r >= 0) {
            struct timespec wait = {.tv_sec = 5, .tv_nsec = 0};
            while (nanosleep(&wait, &wait) < 0 && errno == EINTR) {}
            // Stop only the discovery session owned by this private D-Bus connection.
            r = call(s->owner, it->path, "org.bluez.Adapter1", "StopDiscovery", &m, "");
        }
    }
    sd_bus_message_unref(m); return r;
}
static int transaction(const char *domain, bool apply, const char *id, int value, const char *ack) {
    struct inventory before, check, after;
    int result = collect(&before, domain); struct item *it = find_item(&before, id);
    char expected[65] = "";
    const char *reason = result ? before.reason : !valid_request(it, value) ? "not-writable" : "none";
    if (!result && strcmp(reason, "none")) result = 3;
    if (!result && !confirmation(&before, id, value, expected)) { result = 1; reason = "backend-error"; }
    const char *status = result ? "unavailable" : "planned";
    bool attempted = false;
    int observed = it ? it->level : 0;
    int effective = value;
    if (it && !strcmp(it->kind, "backlight")) {
        int raw = (int)(((int64_t)value * it->maximum + 50) / 100);
        if (raw < 1) raw = 1;
        effective = (int)(((int64_t)raw * 100 + it->maximum / 2) / it->maximum);
    } else if (it && !strcmp(it->kind, "adapter")) effective = 0;
    if (!result && apply) {
        if (strcmp(ack, expected)) { result = 4; reason = "state-conflict"; status = "conflict"; }
        else if (collect(&check, domain) || strcmp(before.revision, check.revision)) {
            result = 4; reason = "state-conflict"; status = "conflict";
        } else {
            attempted = true;
            int r = mutate(&before, it, value);
            int post = collect(&after, domain);
            struct item *fresh = post ? NULL : find_item(&after, id);
            if (fresh) observed = fresh->level;
            bool exact = fresh && !strcmp(before.owner, after.owner);
            if (exact && !strcmp(it->kind, "profile")) exact = fresh->level == 1;
            if (exact && !strcmp(it->kind, "backlight")) {
                int raw = (int)(((int64_t)value * it->maximum + 50) / 100);
                if (raw < 1) raw = 1;
                exact = fresh->raw == raw;
            }
            if (r >= 0 && exact) { status = "applied"; reason = "none"; }
            else { result = 1; status = "uncertain"; reason = r < 0 ? "request-failed" : "readback-failed"; }
        }
    }
    json_object *o = json_object_new_object();
    str(o, "schema", apply ? "synapse.settings.system.apply/v1" : "synapse.settings.system.plan/v1");
    str(o, "domain", domain); str(o, "id", id); str(o, "status", status); str(o, "reason", reason);
    integer(o, "requested", value); integer(o, "effective", effective);
    integer(o, "original", it ? it->level : 0); integer(o, "observed", observed);
    str(o, "kind", it ? it->kind : ""); str(o, "label", it ? it->label : "");
    boolean(o, "attempted", attempted); boolean(o, "applied", !strcmp(status, "applied"));
    if (!apply) str(o, "confirmation", result ? "" : expected);
    emit(o); return result;
}
struct bt_watch {
    const struct inventory *before;
    const struct item *target, *adapter;
    bool lost, allow_target_removal;
};
static int bt_invalidation(sd_bus_message *m, void *data, sd_bus_error *error) {
    (void)error;
    struct bt_watch *w = data;
    const char *path = NULL, *old = NULL, *next = NULL;
    if (sd_bus_message_is_signal(m, "org.freedesktop.DBus", "NameOwnerChanged")) {
        if (sd_bus_message_read(m, "sss", &path, &old, &next) > 0 &&
            !strcmp(path, BLUEZ) && strcmp(next, w->before->owner)) w->lost = true;
    } else {
        if (!sd_bus_message_has_signature(m, "oas") || sd_bus_message_read(m, "o", &path) <= 0) { w->lost = true; return 0; }
        bool target_path = !strcmp(path, w->target->path), adapter_path = !strcmp(path, w->adapter->path);
        if (!target_path && !adapter_path) return 0;
        if (sd_bus_message_enter_container(m, 'a', "s") <= 0) { w->lost = true; return 0; }
        const char *iface = NULL; int count = 0, r;
        while ((r = sd_bus_message_read(m, "s", &iface)) > 0) {
            if (++count > 16 || strlen(iface) > 255) { w->lost = true; return 0; }
            if ((target_path && !w->allow_target_removal && !strcmp(w->target->kind, "device") && !strcmp(iface, "org.bluez.Device1")) ||
                (adapter_path && !strcmp(iface, "org.bluez.Adapter1"))) w->lost = true;
        }
        if (r < 0) w->lost = true;
    }
    return 0;
}
static bool bt_drain(struct bt_watch *w) {
    for (int i = 0; i < 128; ++i) {
        int r = sd_bus_process(bus, NULL);
        if (r <= 0) return r == 0 && !w->lost;
        if (w->lost) return false;
    }
    return false;
}
static bool bt_value(const struct item *it, int action) {
    if (action == BT_RADIO_ON || action == BT_RADIO_OFF) return it->powered;
    if (action == BT_TRUST || action == BT_UNTRUST) return it->trusted;
    return it->connected;
}
static bool bt_value_known(const struct item *it, int action) {
    if (!it) return false;
    if (action >= BT_RADIO_ON) return !strcmp(it->kind, "adapter") && (it->seen & 1u);
    return !strcmp(it->kind, "device") && (it->seen & ((action == BT_TRUST || action == BT_UNTRUST) ? 256u : 8u));
}
static bool bt_same(const struct inventory *before, const struct item *old, const struct inventory *after, const struct item *fresh) {
    const struct item *a = bt_adapter(before, old), *b = bt_adapter(after, fresh);
    return fresh && a && b && !strcmp(before->owner, after->owner) && !strcmp(before->bus_id, after->bus_id) &&
        !strcmp(old->id, fresh->id) && !strcmp(old->kind, fresh->kind) && !strcmp(old->path, fresh->path) &&
        !strcmp(old->key, fresh->key) && !strcmp(old->adapter, fresh->adapter) && !strcmp(old->address_type, fresh->address_type) &&
        !strcmp(a->path, b->path) && !strcmp(a->key, b->key) && bt_address(b->key);
}
static int bt_transaction(bool apply, const char *id, int action, const char *ack) {
    struct inventory before, check, after;
    int result = collect(&before, "bluetooth");
    struct item *it = find_item(&before, id);
    const struct item *adapter = bt_adapter(&before, it);
    bool requested = action == BT_CONNECT || action == BT_TRUST || action == BT_RADIO_ON;
    bool original = it && bt_value(it, action), observed = original, observed_known = bt_value_known(it, action);
    bool attempted = false;
    int connected = 0;
    for (int i = 0; i < before.count; ++i)
        if ((!strcmp(before.items[i].kind, "device")) && before.items[i].connected &&
            ((action >= BT_RADIO_ON && adapter && !strcmp(before.items[i].adapter, adapter->path)) || &before.items[i] == it)) ++connected;
    char basis[256], expected[65] = "";
    const char *reason = result ? before.reason : "not-writable", *status = "unavailable";
    if (!result && it) {
        int n = snprintf(basis, sizeof basis, "synapse.settings.bluetooth.control.plan/v1|%s|%s|%s", before.revision, id, bt_controls[action]);
        if (n < 0 || (size_t)n >= sizeof basis || !digest(basis, (size_t)n, expected)) { result = 3; reason = "backend-error"; }
        else if (apply && strcmp(expected, ack)) { result = 4; status = "conflict"; reason = "state-conflict"; }
        else if (!bt_allowed(&before, it, action)) result = 3;
        else { status = "planned"; reason = "none"; }
    } else if (!result) result = 3;
    sd_bus_slot *owner_slot = NULL, *remove_slot = NULL;
    struct bt_watch watch = {.before = &before, .target = it, .adapter = adapter};
    if (!result && apply) {
        char match[512];
        (void)snprintf(match, sizeof match, "type='signal',sender='%s',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesRemoved'", before.owner);
        if (sd_bus_set_method_call_timeout(bus, 1000000u) < 0 ||
            sd_bus_add_match(bus, &owner_slot, "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.bluez'", bt_invalidation, &watch) < 0 ||
            sd_bus_add_match(bus, &remove_slot, match, bt_invalidation, &watch) < 0) {
            result = 3; status = "unavailable"; reason = "backend-error";
        } else if (collect(&check, "bluetooth") || strcmp(before.revision, check.revision) || !bt_drain(&watch)) {
            result = 4; status = "conflict"; reason = "state-conflict";
        } else {
            sd_bus_message *reply = NULL;
            attempted = true;
            int r;
            if (action == BT_CONNECT || action == BT_DISCONNECT)
                r = call_bounded(10000000u, before.owner, it->path, "org.bluez.Device1", requested ? "Connect" : "Disconnect", &reply, "");
            else r = call_bounded(10000000u, before.owner, it->path, "org.freedesktop.DBus.Properties", "Set", &reply,
                "ssv", action >= BT_RADIO_ON ? "org.bluez.Adapter1" : "org.bluez.Device1",
                action >= BT_RADIO_ON ? "Powered" : "Trusted", "b", (int)requested);
            const char *sender = reply ? sd_bus_message_get_sender(reply) : NULL;
            bool replied = r >= 0 && sender && !strcmp(sender, before.owner) && sd_bus_message_has_signature(reply, "");
            sd_bus_message_unref(reply);
            int post = collect(&after, "bluetooth");
            struct item *fresh = post ? NULL : find_item(&after, id);
            observed_known = !post && bt_same(&before, it, &after, fresh) && bt_drain(&watch);
            if (observed_known && !bt_value_known(fresh, action)) observed_known = false;
            if (observed_known) observed = bt_value(fresh, action);
            bool exact = observed_known && observed == requested && (action < BT_RADIO_ON || bt_stable_radio(fresh));
            if (replied && exact) { status = "applied"; reason = "none"; }
            else { result = 1; status = "uncertain"; reason = replied ? "readback-failed" : "request-failed"; }
        }
    }
    sd_bus_slot_unref(remove_slot); sd_bus_slot_unref(owner_slot);
    json_object *o = json_object_new_object();
    str(o, "schema", apply ? "synapse.settings.bluetooth.control.result/v1" : "synapse.settings.bluetooth.control.plan/v1");
    str(o, "id", id); str(o, "action", bt_controls[action]); str(o, "kind", it ? it->kind : ""); str(o, "label", it ? it->label : "");
    str(o, "status", status); str(o, "reason", reason); boolean(o, "requested", requested); boolean(o, "original", original);
    if (observed_known) boolean(o, "observed", observed);
    else if (json_object_object_add(o, "observed", NULL) < 0) allocation_failure();
    integer(o, "connectedDevices", connected); boolean(o, "attempted", attempted); boolean(o, "applied", !strcmp(status, "applied"));
    if (!apply) str(o, "confirmation", result ? "" : expected);
    emit(o); return result;
}
static int bt_forget_added(sd_bus_message *m, void *data, sd_bus_error *error) {
    (void)error;
    struct bt_watch *w = data;
    const char *path = NULL, *iface = NULL;
    if (!sd_bus_message_has_signature(m, "oa{sa{sv}}") || sd_bus_message_read(m, "o", &path) <= 0) { w->lost = true; return 0; }
    bool target = !strcmp(path, w->target->path), adapter = !strcmp(path, w->adapter->path);
    if (!target && !adapter) return 0;
    if (sd_bus_message_enter_container(m, 'a', "{sa{sv}}") <= 0) { w->lost = true; return 0; }
    int count = 0, r;
    while ((r = sd_bus_message_enter_container(m, 'e', "sa{sv}")) > 0) {
        if (++count > 16 || sd_bus_message_read(m, "s", &iface) <= 0 || strlen(iface) > 255 ||
            sd_bus_message_skip(m, "a{sv}") < 0) { w->lost = true; return 0; }
        if ((target && !strcmp(iface, "org.bluez.Device1")) || (adapter && !strcmp(iface, "org.bluez.Adapter1"))) w->lost = true;
        (void)sd_bus_message_exit_container(m);
    }
    if (r < 0) w->lost = true;
    return 0;
}
// -1 unknown/identity drift, 0 absent, 1 same device still present. Absence of
// an ID alone is insufficient: do not misreport replacement as successful erase.
static int bt_forget_observe(const struct inventory *before, const struct item *it, struct inventory *after) {
    const struct item *adapter = bt_adapter(before, it);
    struct item *fresh_adapter = find_item(after, adapter->id);
    if (!bt_same(before, adapter, after, fresh_adapter) || !fresh_adapter->powered || !bt_stable_radio(fresh_adapter)) return -1;
    int present = 0;
    for (int i = 0; i < after->count; ++i) {
        const struct item *fresh = &after->items[i];
        if (strcmp(fresh->kind, "device")) continue;
        if (!strcmp(fresh->path, it->path) || (!strcmp(fresh->adapter, it->adapter) && !strcasecmp(fresh->key, it->key))) {
            if (present || !bt_same(before, it, after, fresh)) return -1;
            present = 1;
        }
    }
    return present;
}
static int bt_forget(bool apply, const char *id, const char *ack) {
    struct inventory before, check, after;
    int result = collect(&before, "bluetooth");
    struct item *it = find_item(&before, id);
    if (it && strcmp(it->kind, "device")) it = NULL;
    const struct item *adapter = bt_adapter(&before, it);
    const char *reason = result ? before.reason : "not-writable", *status = "unavailable";
    bool attempted = false;
    int observed = it ? 1 : -1;
    char basis[256], expected[65] = "";
    if (!result && it) {
        int n = snprintf(basis, sizeof basis, "synapse.settings.bluetooth.forget.plan/v1|%s|%s|remove-device", before.revision, id);
        if (n < 0 || (size_t)n >= sizeof basis || !digest(basis, (size_t)n, expected)) { result = 3; reason = "backend-error"; }
        else if (apply && strcmp(expected, ack)) { result = 4; status = "conflict"; reason = "state-conflict"; }
        else if (!bt_forget_allowed(&before, it)) result = 3;
        else { status = "planned"; reason = "none"; }
    } else if (!result) result = 3;
    sd_bus_slot *owner_slot = NULL, *remove_slot = NULL, *add_slot = NULL;
    struct bt_watch watch = {.before = &before, .target = it, .adapter = adapter};
    if (!result && apply) {
        char removed[512], added[512];
        (void)snprintf(removed, sizeof removed, "type='signal',sender='%s',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesRemoved'", before.owner);
        (void)snprintf(added, sizeof added, "type='signal',sender='%s',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesAdded'", before.owner);
        if (sd_bus_set_method_call_timeout(bus, 1000000u) < 0 ||
            sd_bus_add_match(bus, &owner_slot, "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.bluez'", bt_invalidation, &watch) < 0 ||
            sd_bus_add_match(bus, &remove_slot, removed, bt_invalidation, &watch) < 0 ||
            sd_bus_add_match(bus, &add_slot, added, bt_forget_added, &watch) < 0) {
            result = 3; reason = "backend-error"; status = "unavailable";
        } else if (collect(&check, "bluetooth") || strcmp(before.revision, check.revision) || !bt_drain(&watch)) {
            result = 4; reason = "state-conflict"; status = "conflict";
        } else {
            sd_bus_message *reply = NULL;
            attempted = true; watch.allow_target_removal = true;
            int r = call_bounded(10000000u, before.owner, adapter->path, "org.bluez.Adapter1", "RemoveDevice", &reply, "o", it->path);
            const char *sender = reply ? sd_bus_message_get_sender(reply) : NULL;
            bool replied = r >= 0 && sender && !strcmp(sender, before.owner) && sd_bus_message_has_signature(reply, "");
            sd_bus_message_unref(reply);
            observed = collect(&after, "bluetooth") ? -1 : bt_forget_observe(&before, it, &after);
            if (!bt_drain(&watch)) observed = -1;
            if (replied && observed == 0) { status = "applied"; reason = "none"; }
            else { result = 1; status = "uncertain"; reason = replied ? "readback-failed" : "request-failed"; }
        }
    }
    sd_bus_slot_unref(add_slot); sd_bus_slot_unref(remove_slot); sd_bus_slot_unref(owner_slot);
    json_object *o = json_object_new_object();
    str(o, "schema", apply ? "synapse.settings.bluetooth.forget.result/v1" : "synapse.settings.bluetooth.forget.plan/v1");
    str(o, "id", id); str(o, "action", "forget"); str(o, "kind", it ? "device" : ""); str(o, "label", it ? it->label : "");
    str(o, "status", status); str(o, "reason", reason); boolean(o, "requested", false); boolean(o, "original", it != NULL);
    if (observed >= 0) boolean(o, "observed", observed != 0);
    else if (json_object_object_add(o, "observed", NULL) < 0) allocation_failure();
    integer(o, "connectedDevices", it && it->connected ? 1 : 0); boolean(o, "attempted", attempted); boolean(o, "applied", !strcmp(status, "applied"));
    if (!apply) str(o, "confirmation", result ? "" : expected);
    emit(o); return result;
}
static int bt_block(bool apply, const char *id, bool requested, const char *ack) {
    struct inventory before, check, after;
    int result = collect(&before, "bluetooth");
    struct item *it = find_item(&before, id);
    if (it && strcmp(it->kind, "device")) it = NULL;
    const struct item *adapter = bt_adapter(&before, it);
    const char *action = requested ? "block" : "unblock";
    const char *reason = result ? before.reason : "not-writable", *status = "unavailable";
    bool attempted = false, original = it && it->blocked;
    int observed = it && (it->seen & 512u) ? (int)it->blocked : -1;
    char basis[256], expected[65] = "";
    if (!result && it) {
        int n = snprintf(basis, sizeof basis, "synapse.settings.bluetooth.block.plan/v1|%s|%s|%s", before.revision, id, action);
        if (n < 0 || (size_t)n >= sizeof basis || !digest(basis, (size_t)n, expected)) { result = 3; reason = "backend-error"; }
        else if (apply && strcmp(expected, ack)) { result = 4; status = "conflict"; reason = "state-conflict"; }
        else if (!bt_block_known(&before, it) || original == requested) result = 3;
        else { status = "planned"; reason = "none"; }
    } else if (!result) result = 3;
    sd_bus_slot *owner_slot = NULL, *remove_slot = NULL, *add_slot = NULL;
    struct bt_watch watch = {.before = &before, .target = it, .adapter = adapter};
    if (!result && apply) {
        char removed[512], added[512];
        (void)snprintf(removed, sizeof removed, "type='signal',sender='%s',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesRemoved'", before.owner);
        (void)snprintf(added, sizeof added, "type='signal',sender='%s',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesAdded'", before.owner);
        if (sd_bus_set_method_call_timeout(bus, 1000000u) < 0 ||
            sd_bus_add_match(bus, &owner_slot, "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.bluez'", bt_invalidation, &watch) < 0 ||
            sd_bus_add_match(bus, &remove_slot, removed, bt_invalidation, &watch) < 0 ||
            sd_bus_add_match(bus, &add_slot, added, bt_forget_added, &watch) < 0) {
            result = 3; reason = "backend-error"; status = "unavailable";
        } else if (collect(&check, "bluetooth") || strcmp(before.revision, check.revision) || !bt_drain(&watch)) {
            result = 4; reason = "state-conflict"; status = "conflict";
        } else {
            sd_bus_message *reply = NULL;
            attempted = true;
            int r = call_bounded(10000000u, before.owner, it->path, "org.freedesktop.DBus.Properties", "Set", &reply,
                "ssv", "org.bluez.Device1", "Blocked", "b", (int)requested);
            const char *sender = reply ? sd_bus_message_get_sender(reply) : NULL;
            bool replied = r >= 0 && sender && !strcmp(sender, before.owner) && sd_bus_message_has_signature(reply, "");
            sd_bus_message_unref(reply);
            int post = collect(&after, "bluetooth");
            struct item *fresh = post ? NULL : find_item(&after, id);
            observed = !post && bt_same(&before, it, &after, fresh) && bt_block_known(&after, fresh) ? (int)fresh->blocked : -1;
            if (!bt_drain(&watch)) observed = -1;
            if (replied && observed == (int)requested) { status = "applied"; reason = "none"; }
            else { result = 1; status = "uncertain"; reason = replied ? "readback-failed" : "request-failed"; }
        }
    }
    sd_bus_slot_unref(add_slot); sd_bus_slot_unref(remove_slot); sd_bus_slot_unref(owner_slot);
    json_object *o = json_object_new_object();
    str(o, "schema", apply ? "synapse.settings.bluetooth.block.result/v1" : "synapse.settings.bluetooth.block.plan/v1");
    str(o, "id", id); str(o, "action", action); str(o, "kind", it ? "device" : ""); str(o, "label", it ? it->label : "");
    str(o, "status", status); str(o, "reason", reason); boolean(o, "requested", requested); boolean(o, "original", original);
    if (observed >= 0) boolean(o, "observed", observed != 0);
    else if (json_object_object_add(o, "observed", NULL) < 0) allocation_failure();
    integer(o, "connectedDevices", it && it->connected ? 1 : 0); boolean(o, "attempted", attempted); boolean(o, "applied", !strcmp(status, "applied"));
    if (!apply) str(o, "confirmation", result ? "" : expected);
    emit(o); return result;
}
int sc_pair_snapshot(const char *id, struct sc_pair_target *target) {
    struct inventory s; memset(target, 0, sizeof *target);
    int r = collect(&s, "bluetooth"); if (r) return r;
    struct item *it = find_item(&s, id);
    if (!it || strcmp(it->kind, "device") || (it->seen & 224u) != 224u) return 3;
    copy(target->id, sizeof target->id, id); copy(target->owner, sizeof target->owner, s.owner);
    copy(target->path, sizeof target->path, it->path); copy(target->adapter, sizeof target->adapter, it->adapter);
    copy(target->address, sizeof target->address, it->key); copy(target->address_type, sizeof target->address_type, it->address_type);
    copy(target->label, sizeof target->label, it->label);
    target->paired = it->paired; target->eligible = it->pairable;
    char basis[2048];
    int n = snprintf(basis, sizeof basis, "synapse.settings.bluetooth.pair.plan/v1|%s|%s|%s|%s|%s|%s|%s|KeyboardDisplay/no-trust",
        s.revision, id, target->owner, target->path, target->adapter, target->address, target->address_type);
    return n > 0 && (size_t)n < sizeof basis && digest(basis, (size_t)n, target->confirmation) ? 0 : 1;
}
static int pair_transaction(bool apply, const char *id, const char *ack, int channel) {
    struct sc_pair_target before, check;
    int r = sc_pair_snapshot(id, &before);
    struct sc_pair_result result = {.status = "unavailable", .reason = "not-pairable"};
    if (!r && before.eligible) {
        result.status = "planned"; result.reason = "none";
        if (apply) {
            if (strcmp(ack, before.confirmation) || sc_pair_snapshot(id, &check) || strcmp(check.confirmation, before.confirmation)) {
                r = 4; result.status = "conflict"; result.reason = "state-conflict";
            } else r = sc_pair_run(bus, &before, channel, &result);
        }
    } else r = 3;
    json_object *o = json_object_new_object();
    str(o, "schema", apply ? "synapse.settings.bluetooth.pair.result/v1" : "synapse.settings.bluetooth.pair.plan/v1");
    str(o, "id", id); str(o, "label", before.label); str(o, "status", result.status); str(o, "reason", result.reason);
    boolean(o, "attempted", result.attempted); boolean(o, "pairedObserved", result.paired_observed);
    if (!apply) str(o, "confirmation", r ? "" : before.confirmation);
    emit(o); return r;
}
static volatile sig_atomic_t scan_interrupted;
static void scan_signal(int signal_number) { (void)signal_number; scan_interrupted = 1; }
static bool scan_channel(int fd) {
    if (fd < 0) return true;
    struct sockaddr_un address = {0}, local = {0};
    struct ucred peer = {0}; socklen_t n = sizeof address, local_size = sizeof local, size = sizeof peer;
    int type = 0; socklen_t type_size = sizeof type;
    int flags = fcntl(fd, F_GETFL);
    return fd == 3 && flags >= 0 && (flags & O_NONBLOCK) &&
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_size) == 0 && type == SOCK_SEQPACKET &&
        getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && size == sizeof peer && peer.uid == getuid() && peer.pid == getppid() &&
        getpeername(fd, (struct sockaddr *)&address, &n) == 0 && address.sun_family == AF_UNIX && n == sizeof(sa_family_t) &&
        getsockname(fd, (struct sockaddr *)&local, &local_size) == 0 && local.sun_family == AF_UNIX && local_size == sizeof(sa_family_t);
}
// Only this exact versioned JSON cancellation record; EOF also ends our session.
static int scan_cancel(int fd) {
    if (scan_interrupted) return 1;
    if (fd < 0) return 0;
    static const char cancel[] = "{\"schema\":\"synapse.settings.bluetooth.scan.cancel/v1\"}";
    char data[65]; ssize_t n = recv(fd, data, sizeof data, MSG_DONTWAIT | MSG_TRUNC);
    if (n < 0) return errno == EAGAIN || errno == EINTR ? 0 : -1;
    if (n == 0) return 1;
    return n == (ssize_t)(sizeof cancel - 1) && !memcmp(data, cancel, sizeof cancel - 1) ? 1 : -1;
}
static bool scan_reply(int r, sd_bus_message *reply, const char *sender) {
    const char *actual = reply ? sd_bus_message_get_sender(reply) : NULL;
    return r >= 0 && actual && !strcmp(actual, sender) && sd_bus_message_has_signature(reply, "");
}
static int bt_scan(bool apply, const char *id, const char *ack, int fd) {
    struct inventory before, check, after;
    struct sigaction action = {.sa_handler = scan_signal}; sigemptyset(&action.sa_mask);
    bool channel_ok = !apply || (scan_channel(fd) && sigaction(SIGINT, &action, NULL) == 0 && sigaction(SIGTERM, &action, NULL) == 0);
    int result = collect(&before, "bluetooth");
    struct item *it = find_item(&before, id);
    bool attempted = false, started = false, stop_attempted = false, released = false, cancelled = false;
    int observed = it && !strcmp(it->kind, "adapter") ? (int)it->discovering : -1;
    char basis[256], expected[65] = "";
    const char *reason = result ? before.reason : "not-writable", *status = "unavailable";
    if (!result && it) {
        int n = snprintf(basis, sizeof basis, "synapse.settings.bluetooth.scan.plan/v1|%s|%s|5000", before.revision, id);
        if (n < 0 || (size_t)n >= sizeof basis || !digest(basis, (size_t)n, expected)) { result = 3; reason = "backend-error"; }
        else if (apply && strcmp(ack, expected)) { result = 4; status = "conflict"; reason = "state-conflict"; }
        else if (!bt_scan_allowed(&before, it)) result = 3;
        else if (!channel_ok) { result = 3; reason = "channel-unavailable"; }
        else { status = "planned"; reason = "none"; }
    } else if (!result) result = 3;
    sd_bus_slot *owner_slot = NULL, *remove_slot = NULL, *add_slot = NULL;
    struct bt_watch watch = {.before = &before, .target = it, .adapter = it};
    if (!result && apply) {
        char removed[512], added[512];
        snprintf(removed, sizeof removed, "type='signal',sender='%s',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesRemoved'", before.owner);
        snprintf(added, sizeof added, "type='signal',sender='%s',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesAdded'", before.owner);
        if (sd_bus_set_method_call_timeout(bus, 1000000u) < 0 ||
            sd_bus_add_match(bus, &owner_slot, "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.bluez'", bt_invalidation, &watch) < 0 ||
            sd_bus_add_match(bus, &remove_slot, removed, bt_invalidation, &watch) < 0 ||
            sd_bus_add_match(bus, &add_slot, added, bt_forget_added, &watch) < 0) {
            result = 3; reason = "backend-error"; status = "unavailable";
        } else if (collect(&check, "bluetooth") || strcmp(before.revision, check.revision) || !bt_drain(&watch)) {
            result = 4; status = "conflict"; reason = "state-conflict";
        } else {
            int cancel = scan_cancel(fd);
            if (cancel) {
                cancelled = cancel > 0; result = cancelled ? 0 : 3;
                status = cancelled ? "cancelled" : "unavailable"; reason = cancelled ? "cancelled" : "protocol-error";
            } else {
                sd_bus_message *reply = NULL; attempted = true;
                int r = call(before.owner, it->path, "org.bluez.Adapter1", "StartDiscovery", &reply, "");
                started = scan_reply(r, reply, before.owner); sd_bus_message_unref(reply); reply = NULL;
                bool protocol_error = false, invalidated = false;
                uint64_t until = monotonic_usec() + 5000000u;
                if (started) {
                    while (monotonic_usec() < until && monotonic_usec() < deadline_usec) {
                        cancel = scan_cancel(fd);
                        if (cancel) { cancelled = cancel > 0; protocol_error = cancel < 0; break; }
                        if (!bt_drain(&watch)) { invalidated = true; break; }
                        struct pollfd pollfds[2] = {{.fd = fd, .events = POLLIN}, {.fd = sd_bus_get_fd(bus), .events = POLLIN}};
                        if (poll(pollfds, 2, 25) < 0 && errno != EINTR) { protocol_error = true; break; }
                    }
                    // Cancellation is checked again after read-only pre-release validation.
                    int post = collect(&check, "bluetooth"); struct item *fresh = post ? NULL : find_item(&check, id);
                    bool same = !post && bt_same(&before, it, &check, fresh) && bt_scan_allowed(&check, fresh) && bt_drain(&watch) && !invalidated;
                    if (same) {
                        if (!cancelled && !protocol_error) { cancel = scan_cancel(fd); cancelled = cancel > 0; protocol_error = cancel < 0; }
                        stop_attempted = true;
                        r = call(before.owner, it->path, "org.bluez.Adapter1", "StopDiscovery", &reply, "");
                        bool stopped = scan_reply(r, reply, before.owner); sd_bus_message_unref(reply);
                        post = collect(&after, "bluetooth"); fresh = post ? NULL : find_item(&after, id);
                        same = !post && bt_same(&before, it, &after, fresh) && bt_scan_allowed(&after, fresh) && bt_drain(&watch);
                        observed = same ? (int)fresh->discovering : -1;
                        released = stopped && same && !protocol_error;
                        reason = !stopped ? "request-failed" : protocol_error ? "protocol-error" : same ? "none" : "readback-failed";
                    } else { observed = -1; reason = "readback-failed"; }
                } else { observed = -1; reason = "request-failed"; }
                result = released ? 0 : 1;
                status = !released ? "uncertain" : cancelled ? "cancelled" : "complete";
                if (released) reason = cancelled ? "cancelled" : "none";
            }
        }
    }
    sd_bus_slot_unref(add_slot); sd_bus_slot_unref(remove_slot); sd_bus_slot_unref(owner_slot);
    if (apply && bus) sd_bus_close(bus); // never reinterpret closing as verified provider cleanup
    json_object *o = json_object_new_object();
    str(o, "schema", apply ? "synapse.settings.bluetooth.scan.result/v1" : "synapse.settings.bluetooth.scan.plan/v1");
    str(o, "id", id); str(o, "label", it ? it->label : ""); str(o, "status", status); str(o, "reason", reason);
    integer(o, "durationMs", 5000); boolean(o, "attempted", attempted); boolean(o, "started", started);
    boolean(o, "stopAttempted", stop_attempted); boolean(o, "sessionReleased", released); boolean(o, "cancelRequested", cancelled);
    if (observed >= 0) boolean(o, "discovering", observed != 0);
    else if (json_object_object_add(o, "discovering", NULL) < 0) allocation_failure();
    if (!apply) str(o, "confirmation", result ? "" : expected);
    if (!output_json) printf("Target: %s\nMaximum discovery wait: 5000 ms\nOwn session released: %s\nDiscovering (provider): %s\n"
        "Discovery session: this caller only; shared discovery or passive scanning may continue. No radio/filter/agent change requested.\n",
        it ? it->label : "", released ? "yes" : "no", observed < 0 ? "unknown" : observed ? "yes" : "no");
    emit(o); return result;
}
static void usage(FILE *out) {
    fputs("Usage: synapse-settings system <bluetooth|display|power> inventory [--format text|json]\n"
          "       synapse-settings system <domain> plan <id> <value> [--format text|json]\n"
          "       synapse-settings system <domain> apply <id> <value> --confirm <token> [--format text|json]\n"
          "       synapse-settings system bluetooth pair-plan <id> [--format text|json]\n"
          "       synapse-settings system bluetooth pair-apply <id> --confirm <token> [--channel-fd 3] [--format text|json]\n"
          "       synapse-settings system bluetooth control-plan <id> <action> [--format text|json]\n"
          "       synapse-settings system bluetooth control-apply <id> <action> --confirm <token> [--format text|json]\n"
          "       synapse-settings system bluetooth forget-plan <id> [--format text|json]\n"
          "       synapse-settings system bluetooth forget-apply <id> --confirm <token> [--format text|json]\n"
          "       synapse-settings system bluetooth block-plan <id> <block|unblock> [--format text|json]\n"
          "       synapse-settings system bluetooth block-apply <id> <block|unblock> --confirm <token> [--format text|json]\n"
          "       synapse-settings system bluetooth scan-plan <id> [--format text|json]\n"
          "       synapse-settings system bluetooth scan-apply <id> --confirm <token> [--cancel-fd 3] [--format text|json]\n"
          "       synapse-settings system bluetooth rfkill-inventory [--format text|json]\n"
          "       synapse-settings system bluetooth rfkill-plan <id> [--format text|json]\n"
          "       synapse-settings system bluetooth rfkill-apply <id> --confirm <token> [--format text|json]\n"
          "       synapse-settings system display outputs-inventory [--format text|json]\n"
          "       synapse-settings system power provider-inventory [--format text|json]\n"
          "       synapse-settings system power batteries-inventory [--format text|json]\n"
          "       synapse-settings system power battery-plan <id> <enable|disable> [--format text|json]\n"
          "       synapse-settings system power battery-apply <id> <enable|disable> --confirm <token> [--format text|json]\n"
          "       synapse-settings system --help | --version\n"
          "Display value: 1..100 percent. Power value: 1 (select profile).\n"
          "Bluetooth value: 1 (scan for five seconds on a powered adapter).\n"
          "Actions: connect, disconnect, trust, untrust, radio-on, radio-off.\n"
          "Controls may interrupt input/audio; BlueZ may persist trust; untrust does not disconnect.\n"
          "Forget removes local pairing/cache via BlueZ, may interrupt input/audio and pairing, and has no automatic undo. Radio must be on.\n"
          "Device block may stop input/audio even on error; unblock may probe/reconnect profiles. Neither certifies kernel enforcement or disk persistence, nor unblocks rfkill.\n"
          "Pair uses a temporary agent. No automatic trust, rfkill unblock, display layout, DDC, idle or suspend policy.\n", out);
}
int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) if (!strcmp(argv[i], "--help")) { usage(stdout); return 0; }
    if (argc == 2 && !strcmp(argv[1], "--version")) {
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
        puts("system-controls " VERSION " (test-hooks)");
#else
        puts("system-controls " VERSION);
#endif
        return 0;
    }
    if (argc < 3 || (strcmp(argv[1], "bluetooth") && strcmp(argv[1], "display") && strcmp(argv[1], "power"))) { usage(stderr); return 2; }
    bool pair = !strcmp(argv[1], "bluetooth") && (!strcmp(argv[2], "pair-plan") || !strcmp(argv[2], "pair-apply"));
    bool control = !strcmp(argv[1], "bluetooth") && (!strcmp(argv[2], "control-plan") || !strcmp(argv[2], "control-apply"));
    bool forget = !strcmp(argv[1], "bluetooth") && (!strcmp(argv[2], "forget-plan") || !strcmp(argv[2], "forget-apply"));
    bool block = !strcmp(argv[1], "bluetooth") && (!strcmp(argv[2], "block-plan") || !strcmp(argv[2], "block-apply"));
    bool scan = !strcmp(argv[1], "bluetooth") && (!strcmp(argv[2], "scan-plan") || !strcmp(argv[2], "scan-apply"));
    bool rfkill = !strcmp(argv[1], "bluetooth") && (!strcmp(argv[2], "rfkill-inventory") || !strcmp(argv[2], "rfkill-plan") || !strcmp(argv[2], "rfkill-apply"));
    bool outputs = !strcmp(argv[1], "display") && !strcmp(argv[2], "outputs-inventory");
    bool power_provider = !strcmp(argv[1], "power") && (!strcmp(argv[2], "provider-inventory") || !strcmp(argv[2], "battery-plan") || !strcmp(argv[2], "battery-apply"));
    bool batteries = !strcmp(argv[1], "power") && !strcmp(argv[2], "batteries-inventory");
    bool inventory = batteries || outputs || (power_provider && !strcmp(argv[2], "provider-inventory")) || !strcmp(argv[2], "inventory") || (rfkill && !strcmp(argv[2], "rfkill-inventory")), plan = !strcmp(argv[2], "plan"), apply = !strcmp(argv[2], "apply") || (scan && !strcmp(argv[2], "scan-apply")) ||
        (pair && !strcmp(argv[2], "pair-apply")) || (control && !strcmp(argv[2], "control-apply")) || (forget && !strcmp(argv[2], "forget-apply")) || (block && !strcmp(argv[2], "block-apply")) || (rfkill && !strcmp(argv[2], "rfkill-apply")) || (power_provider && !strcmp(argv[2], "battery-apply"));
    if (!inventory && !plan && !apply && !pair && !control && !forget && !block && !scan && !rfkill && !power_provider) { usage(stderr); return 2; }
    int start = inventory ? 3 : (pair || forget || scan || rfkill) ? 4 : 5, value = 0, channel = -1;
    if (argc < start || (!inventory && (!token(argv[3]) || (!pair && !control && !forget && !block && !scan && !rfkill && !power_provider && !number(argv[4], &value))))) { usage(stderr); return 2; }
    int action = control ? bt_action(argv[4]) : block ? block_action(argv[4]) : -1;
    if ((control || block) && action < 0) { usage(stderr); return 2; }
    if (power_provider && !inventory && strcmp(argv[4], "enable") && strcmp(argv[4], "disable")) { usage(stderr); return 2; }
    if (!inventory && !pair && !control && !forget && !block && !scan && !rfkill && !power_provider && (!strcmp(argv[1], "display") ? (value < 1 || value > 100) : value != 1)) {
        usage(stderr); return 2;
    }
    bool format_seen = false, confirm_seen = false; const char *ack = "";
    for (int i = start; i < argc; ++i) {
        if (!strcmp(argv[i], "--format") && !format_seen && i + 1 < argc) {
            format_seen = true; const char *v = argv[++i];
            if (strcmp(v, "text") && strcmp(v, "json")) { usage(stderr); return 2; }
            output_json = !strcmp(v, "json");
        } else if (!strcmp(argv[i], "--channel-fd") && pair && apply && channel == -1 && i + 1 < argc && !strcmp(argv[i + 1], "3")) {
            channel = 3; ++i;
        } else if (!strcmp(argv[i], "--cancel-fd") && scan && apply && channel == -1 && i + 1 < argc && !strcmp(argv[i + 1], "3")) {
            channel = 3; ++i;
        } else if (!strcmp(argv[i], "--confirm") && apply && !confirm_seen && i + 1 < argc) {
            confirm_seen = true; ack = argv[++i];
            if (!token(ack)) { usage(stderr); return 2; }
        } else { usage(stderr); return 2; }
    }
    if (apply && !confirm_seen) { usage(stderr); return 2; }
    // Hard ceiling in addition to each finite bus call; no child process is spawned.
    alarm(pair && apply ? 132 : (control || forget || block || scan) && apply ? 27 : 12);
    uint64_t now = monotonic_usec();
    deadline_usec = now == UINT64_MAX ? 0 : now + (pair && apply ? 130000000u : (control || forget || block || scan) && apply ? 25000000u : 11000000u);
    if (batteries) {
        int result = sc_batteries_command(output_json);
        alarm(0); return result;
    }
    if (power_provider) {
        int result = sc_power_command(inventory, apply, inventory ? NULL : argv[3], !inventory && !strcmp(argv[4], "enable"), ack, output_json);
        alarm(0); return result;
    }
    if (outputs) {
        int result = sc_outputs_command(output_json);
        alarm(0); return result; // Explicit read-only Wayland scope, no D-Bus.
    }
    if (rfkill) {
        int result = sc_rfkill_command(inventory, apply, inventory ? NULL : argv[3], ack, output_json);
        alarm(0); return result; // Independent of BlueZ and without opening D-Bus.
    }
    if (pair) { unsetenv("SYSTEMD_LOG_LEVEL"); unsetenv("SYSTEMD_LOG_TARGET"); }
    const char *address = "unix:path=/run/dbus/system_bus_socket";
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    if (getenv("SYNAPSE_SYSTEM_TEST_BUS")) address = getenv("SYNAPSE_SYSTEM_TEST_BUS");
    if (getenv("SYNAPSE_SYSTEM_TEST_BACKLIGHT")) backlight_root = getenv("SYNAPSE_SYSTEM_TEST_BACKLIGHT");
#endif
    if (sd_bus_new(&bus) < 0 || sd_bus_set_address(bus, address) < 0 ||
        sd_bus_set_bus_client(bus, 1) < 0 || sd_bus_start(bus) < 0) bus = sd_bus_unref(bus);
    int result;
    if (inventory) { struct inventory s; result = collect(&s, argv[1]); emit(inventory_json(&s)); }
    else if (control) result = bt_transaction(apply, argv[3], action, ack);
    else if (forget) result = bt_forget(apply, argv[3], ack);
    else if (block) result = bt_block(apply, argv[3], action != 0, ack);
    else if (pair) result = pair_transaction(apply, argv[3], ack, channel);
    else if (scan) result = bt_scan(apply, argv[3], ack, channel);
    else result = transaction(argv[1], apply, argv[3], value, ack);
    sd_bus_flush_close_unref(bus); alarm(0); return result;
}

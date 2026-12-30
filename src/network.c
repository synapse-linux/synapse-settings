// SPDX-License-Identifier: MIT
// Bounded C11 NetworkManager D-Bus (sd-bus) authority for synapse-settings.
// Retires GTK nm-connection-editor: exposes opaque IDs, deterministic en_US CLI,
// locale-neutral synapse.settings.network/v1 JSON, anti-TOCTOU planSha256, and
// FD/stdin-only secret ingestion wiped with explicit_bzero. Never auto-starts NM.

#define _GNU_SOURCE

#include "settings_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <time.h>
#include <unistd.h>

#define NET_SCHEMA "synapse.settings.network/v1"
#define NET_ACK "synapse-settings/network/v1"
#define NM_SERVICE "org.freedesktop.NetworkManager"
#define NM_PATH "/org/freedesktop/NetworkManager"
#define NM_IFACE "org.freedesktop.NetworkManager"
#define NM_SETTINGS_PATH "/org/freedesktop/NetworkManager/Settings"
#define NM_SETTINGS_IFACE "org.freedesktop.NetworkManager.Settings"
#define NM_CONN_IFACE "org.freedesktop.NetworkManager.Settings.Connection"
#define NM_ACTIVE_IFACE "org.freedesktop.NetworkManager.Connection.Active"
#define NM_DEV_IFACE "org.freedesktop.NetworkManager.Device"
#define NM_WIFI_IFACE "org.freedesktop.NetworkManager.Device.Wireless"
#define NM_AP_IFACE "org.freedesktop.NetworkManager.AccessPoint"
#define NM_IP4_IFACE "org.freedesktop.NetworkManager.IP4Config"
#define DBUS_SERVICE "org.freedesktop.DBus"
#define DBUS_PATH "/org/freedesktop/DBus"
#define DBUS_PROPS "org.freedesktop.DBus.Properties"

#define MAX_NET_DEVICES 64U
#define MAX_NET_APS 128U
#define MAX_NET_PROFILES 128U
#define MAX_ACTIVE_CONNS 64U
#define MAX_SECRET_BYTES 128U
#define CALL_TIMEOUT_USEC 1500000ULL

struct nm_device {
    char id[20]; /* "dev-" + 12 hex */
    char path[256];
    char iface[33];
    const char *kind;
    const char *state;
    char active_conn_path[256];
    char active_conn_id[20];
    bool has_active_conn;
    char ipv4[65];
    bool has_ipv4;
    char phy[33];
    bool has_phy;
    const char *role; /* "primary" | "secondary" | NULL */
    bool virtual_sta;
    char active_ssid[65];
    bool has_active_ssid;
    int route_metric; /* 600 primary, 650 secondary, -1 non-wifi */
};

struct nm_ap {
    char id[20]; /* "ap-" + 12 hex */
    char path[256];
    char dev_path[256];
    char dev_id[20];
    char dev_iface[33];
    char ssid[65];
    uint8_t raw_ssid[32];
    size_t raw_ssid_len;
    unsigned strength;
    bool secured;
    bool active;
};

struct nm_profile {
    char id[20]; /* "conn-" + 12 hex */
    char path[256];
    char uuid[65];
    char name[129];
    char wifi_ssid[65];
    const char *kind;
    char raw_type[33];
    bool active;
    bool autoconnect;
};

struct nm_snapshot {
    bool available;
    char owner[128];
    char version[65];
    bool has_version;
    const char *state;
    const char *connectivity;
    bool wireless_enabled;
    bool wireless_hw_enabled;
    unsigned wifi_device_count;
    unsigned connected_wifi_count;
    bool virtual_sta_active;
    bool dual_wlan_persisted;

    struct nm_device devices[MAX_NET_DEVICES];
    size_t device_count;

    struct nm_ap aps[MAX_NET_APS];
    size_t ap_count;

    struct nm_profile profiles[MAX_NET_PROFILES];
    size_t profile_count;

    char active_conn_paths[MAX_ACTIVE_CONNS][256];
    size_t active_conn_count;
};

static bool copy_str(char *dst, size_t cap, const char *src) {
    if (dst == NULL || src == NULL || cap == 0U) return false;
    size_t len = strnlen(src, cap);
    if (len >= cap) return false;
    memcpy(dst, src, len + 1U);
    return true;
}

static bool sha256_hex_buf(const void *data, size_t len, char out[65]) {
    unsigned char digest[32];
    unsigned int dlen = 0U;
    if (EVP_Digest(data, len, digest, &dlen, EVP_sha256(), NULL) != 1 || dlen != 32U)
        return false;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32U; ++i) {
        out[i * 2U] = hex[(digest[i] >> 4) & 0x0FU];
        out[i * 2U + 1U] = hex[digest[i] & 0x0FU];
    }
    out[64] = '\0';
    return true;
}

static void make_opaque_id(const char *prefix, const char *path, char out[20]) {
    char hex[65];
    if (!sha256_hex_buf(path, strlen(path), hex)) {
        snprintf(out, 20U, "%s-000000000000", prefix);
        return;
    }
    snprintf(out, 20U, "%s-%.12s", prefix, hex);
}

static bool valid_hex64(const char *s) {
    if (s == NULL || strnlen(s, 65U) != 64U) return false;
    for (size_t i = 0; i < 64U; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static const char *nm_state_name(uint32_t s) {
    switch (s) {
    case 10: return "asleep";
    case 20: return "disconnected";
    case 30:
    case 40: return "connecting";
    case 50: return "connected-local";
    case 60: return "connected-site";
    case 70: return "connected-global";
    default: return "unknown";
    }
}

static const char *nm_connectivity_name(uint32_t c) {
    switch (c) {
    case 1: return "none";
    case 2: return "portal";
    case 3: return "limited";
    case 4: return "full";
    default: return "unknown";
    }
}

static const char *nm_dev_kind(uint32_t t) {
    switch (t) {
    case 1: return "ethernet";
    case 2: return "wifi";
    case 13: return "bridge";
    case 29:
    case 32: return "loopback";
    case 16:
    case 17:
    case 22: return "vpn";
    default: return "other";
    }
}

static const char *nm_dev_state(uint32_t s) {
    switch (s) {
    case 10: return "unmanaged";
    case 20: return "unavailable";
    case 30: return "disconnected";
    case 40:
    case 50:
    case 60:
    case 70:
    case 80:
    case 90: return "connecting";
    case 100: return "activated";
    default: return "other";
    }
}

static const char *nm_profile_kind(const char *raw) {
    if (raw == NULL) return "other";
    if (strcmp(raw, "802-11-wireless") == 0) return "wifi";
    if (strcmp(raw, "802-3-ethernet") == 0) return "ethernet";
    if (strcmp(raw, "vpn") == 0) return "vpn";
    if (strcmp(raw, "wireguard") == 0) return "wireguard";
    return "other";
}

static int bus_open(sd_bus **out) {
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *mode = getenv("SYNAPSE_SETTINGS_TEST_NM_BUS");
    if (mode != NULL && strcmp(mode, "session") == 0)
        return sd_bus_open_user(out);
#endif
    return sd_bus_open_system(out);
}

static int call_no_autostart(sd_bus *bus, const char *dest, const char *path,
                             const char *iface, const char *method,
                             sd_bus_message **reply, const char *types, ...) {
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(bus, &m, dest, path, iface, method);
    if (r < 0) return r;
    r = sd_bus_message_set_auto_start(m, 0);
    if (r >= 0) r = sd_bus_message_set_allow_interactive_authorization(m, 0);
    if (r >= 0 && types != NULL && types[0] != '\0') {
        va_list ap;
        va_start(ap, types);
        r = sd_bus_message_appendv(m, types, ap);
        va_end(ap);
    }
    if (r >= 0) r = sd_bus_call(bus, m, CALL_TIMEOUT_USEC, NULL, reply);
    sd_bus_message_unref(m);
    return r;
}

static bool get_prop_u32(sd_bus *bus, const char *dest, const char *path,
                         const char *iface, const char *prop, uint32_t *out) {
    sd_bus_message *reply = NULL;
    if (call_no_autostart(bus, dest, path, DBUS_PROPS, "Get", &reply, "ss", iface, prop) < 0)
        return false;
    bool ok = sd_bus_message_enter_container(reply, 'v', "u") > 0 &&
              sd_bus_message_read_basic(reply, 'u', out) > 0;
    sd_bus_message_unref(reply);
    return ok;
}

static bool get_prop_byte(sd_bus *bus, const char *dest, const char *path,
                          const char *iface, const char *prop, uint8_t *out) {
    sd_bus_message *reply = NULL;
    if (call_no_autostart(bus, dest, path, DBUS_PROPS, "Get", &reply, "ss", iface, prop) < 0)
        return false;
    bool ok = sd_bus_message_enter_container(reply, 'v', "y") > 0 &&
              sd_bus_message_read_basic(reply, 'y', out) > 0;
    sd_bus_message_unref(reply);
    return ok;
}

static bool get_prop_bool(sd_bus *bus, const char *dest, const char *path,
                          const char *iface, const char *prop, bool *out) {
    sd_bus_message *reply = NULL;
    if (call_no_autostart(bus, dest, path, DBUS_PROPS, "Get", &reply, "ss", iface, prop) < 0)
        return false;
    int val = 0;
    bool ok = sd_bus_message_enter_container(reply, 'v', "b") > 0 &&
              sd_bus_message_read_basic(reply, 'b', &val) > 0;
    if (ok) *out = (val != 0);
    sd_bus_message_unref(reply);
    return ok;
}

static bool get_prop_string(sd_bus *bus, const char *dest, const char *path,
                            const char *iface, const char *prop, char *out, size_t cap) {
    sd_bus_message *reply = NULL;
    if (call_no_autostart(bus, dest, path, DBUS_PROPS, "Get", &reply, "ss", iface, prop) < 0)
        return false;
    const char *s = NULL;
    bool ok = sd_bus_message_enter_container(reply, 'v', "s") > 0 &&
              sd_bus_message_read_basic(reply, 's', &s) > 0 &&
              copy_str(out, cap, s);
    sd_bus_message_unref(reply);
    return ok;
}

static bool get_prop_objpath(sd_bus *bus, const char *dest, const char *path,
                             const char *iface, const char *prop, char *out, size_t cap) {
    sd_bus_message *reply = NULL;
    if (call_no_autostart(bus, dest, path, DBUS_PROPS, "Get", &reply, "ss", iface, prop) < 0)
        return false;
    const char *s = NULL;
    bool ok = sd_bus_message_enter_container(reply, 'v', "o") > 0 &&
              sd_bus_message_read_basic(reply, 'o', &s) > 0 &&
              copy_str(out, cap, s);
    sd_bus_message_unref(reply);
    return ok;
}

static bool get_ip4_address(sd_bus *bus, const char *dest, const char *ip4_path,
                            char *out, size_t cap) {
    if (ip4_path == NULL || strcmp(ip4_path, "/") == 0) return false;
    sd_bus_message *reply = NULL;
    if (call_no_autostart(bus, dest, ip4_path, DBUS_PROPS, "Get", &reply,
                          "ss", NM_IP4_IFACE, "AddressData") < 0)
        return false;
    bool found = false;
    if (sd_bus_message_enter_container(reply, 'v', "aa{sv}") > 0 &&
        sd_bus_message_enter_container(reply, 'a', "a{sv}") > 0) {
        if (sd_bus_message_enter_container(reply, 'a', "{sv}") > 0) {
            while (!found && sd_bus_message_enter_container(reply, 'e', "sv") > 0) {
                const char *key = NULL;
                if (sd_bus_message_read_basic(reply, 's', &key) > 0 &&
                    strcmp(key, "address") == 0) {
                    const char *addr = NULL;
                    if (sd_bus_message_enter_container(reply, 'v', "s") > 0 &&
                        sd_bus_message_read_basic(reply, 's', &addr) > 0) {
                        found = copy_str(out, cap, addr);
                        sd_bus_message_exit_container(reply);
                    } else {
                        (void)sd_bus_message_skip(reply, "v");
                    }
                } else {
                    (void)sd_bus_message_skip(reply, "v");
                }
                sd_bus_message_exit_container(reply);
            }
            sd_bus_message_exit_container(reply);
        }
        sd_bus_message_exit_container(reply);
    }
    sd_bus_message_unref(reply);
    return found;
}

static bool sanitize_ssid(const uint8_t *bytes, size_t len, char out[65]) {
    if (bytes == NULL || len == 0U || len > 32U) return false;
    size_t pos = 0U;
    for (size_t i = 0; i < len && pos + 1U < 65U; ++i) {
        unsigned char c = bytes[i];
        if (c < 0x20U || c == 0x7FU) return false;
        out[pos++] = (char)c;
    }
    out[pos] = '\0';
    return pos > 0U;
}

static bool read_wifi_phy_name(const char *iface, char out[33]) {
    if (iface == NULL || iface[0] == '\0' || strchr(iface, '/') != NULL)
        return false;
    const char *sys_net = "/sys/class/net";
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *test_sys = getenv("SYNAPSE_SETTINGS_TEST_SYS_NET");
    if (test_sys != NULL && test_sys[0] == '/')
        sys_net = test_sys;
#endif
    char path[512];
    int n = snprintf(path, sizeof(path), "%s/%s/phy80211/name", sys_net, iface);
    if (n <= 0 || (size_t)n >= sizeof(path)) return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    ssize_t got = read(fd, out, 32U);
    close(fd);
    if (got <= 0) return false;
    out[got] = '\0';
    while (got > 0 && (out[got - 1] == '\n' || out[got - 1] == '\r' || out[got - 1] == ' '))
        out[--got] = '\0';
    return got > 0;
}

static bool is_dual_wlan_persisted(void) {
    const char *state_file = "/var/lib/synapse/network/dual-wlan.enabled";
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *test_state = getenv("SYNAPSE_SETTINGS_TEST_DUAL_WLAN_STATE");
    if (test_state != NULL && test_state[0] == '/')
        state_file = test_state;
#endif
    return access(state_file, F_OK) == 0;
}

static void collect_wifi_aps(sd_bus *bus, struct nm_snapshot *snap, struct nm_device *dev) {
    char active_ap[256] = "";
    (void)get_prop_objpath(bus, snap->owner, dev->path, NM_WIFI_IFACE,
                           "ActiveAccessPoint", active_ap, sizeof(active_ap));

    sd_bus_message *reply = NULL;
    if (call_no_autostart(bus, snap->owner, dev->path, NM_WIFI_IFACE,
                          "GetAllAccessPoints", &reply, "") < 0)
        return;

    if (sd_bus_message_enter_container(reply, 'a', "o") > 0) {
        const char *ap_path = NULL;
        while (snap->ap_count < MAX_NET_APS &&
               sd_bus_message_read_basic(reply, 'o', &ap_path) > 0) {
            sd_bus_message *ssid_reply = NULL;
            if (call_no_autostart(bus, snap->owner, ap_path, DBUS_PROPS, "Get",
                                  &ssid_reply, "ss", NM_AP_IFACE, "Ssid") < 0)
                continue;
            const void *raw = NULL;
            size_t raw_len = 0U;
            bool got_ssid = sd_bus_message_enter_container(ssid_reply, 'v', "ay") > 0 &&
                            sd_bus_message_read_array(ssid_reply, 'y', &raw, &raw_len) >= 0;
            char clean_ssid[65];
            bool ok_ssid = got_ssid && sanitize_ssid((const uint8_t *)raw, raw_len, clean_ssid);
            if (!ok_ssid) {
                sd_bus_message_unref(ssid_reply);
                continue;
            }

            uint8_t strength = 0;
            uint32_t flags = 0, wpa = 0, rsn = 0;
            (void)get_prop_byte(bus, snap->owner, ap_path, NM_AP_IFACE, "Strength", &strength);
            (void)get_prop_u32(bus, snap->owner, ap_path, NM_AP_IFACE, "Flags", &flags);
            (void)get_prop_u32(bus, snap->owner, ap_path, NM_AP_IFACE, "WpaFlags", &wpa);
            (void)get_prop_u32(bus, snap->owner, ap_path, NM_AP_IFACE, "RsnFlags", &rsn);

            char candidate_id[20];
            make_opaque_id("ap", ap_path, candidate_id);
            for (size_t prev = 0U; prev < snap->ap_count; ++prev) {
                if (strcmp(snap->aps[prev].id, candidate_id) == 0) {
                    char scoped_path[520];
                    snprintf(scoped_path, sizeof(scoped_path), "%s|%s", dev->path, ap_path);
                    make_opaque_id("ap", scoped_path, candidate_id);
                    break;
                }
            }

            struct nm_ap *ap = &snap->aps[snap->ap_count++];
            memset(ap, 0, sizeof(*ap));
            copy_str(ap->id, sizeof(ap->id), candidate_id);
            copy_str(ap->path, sizeof(ap->path), ap_path);
            copy_str(ap->dev_path, sizeof(ap->dev_path), dev->path);
            copy_str(ap->dev_id, sizeof(ap->dev_id), dev->id);
            copy_str(ap->dev_iface, sizeof(ap->dev_iface), dev->iface);
            copy_str(ap->ssid, sizeof(ap->ssid), clean_ssid);
            memcpy(ap->raw_ssid, raw, raw_len);
            ap->raw_ssid_len = raw_len;
            ap->strength = strength > 100U ? 100U : (unsigned)strength;
            ap->secured = (flags != 0U || wpa != 0U || rsn != 0U);
            ap->active = (active_ap[0] != '\0' && strcmp(active_ap, ap_path) == 0);
            if (ap->active) {
                copy_str(dev->active_ssid, sizeof(dev->active_ssid), clean_ssid);
                dev->has_active_ssid = true;
            }
            sd_bus_message_unref(ssid_reply);
        }
        sd_bus_message_exit_container(reply);
    }
    sd_bus_message_unref(reply);
}

static bool is_conn_active(const struct nm_snapshot *snap, const char *conn_path) {
    for (size_t i = 0; i < snap->active_conn_count; ++i) {
        if (strcmp(snap->active_conn_paths[i], conn_path) == 0) return true;
    }
    return false;
}

static void collect_profiles(sd_bus *bus, struct nm_snapshot *snap) {
    /* First gather active settings-connection paths via ActiveConnections */
    sd_bus_message *ac_reply = NULL;
    if (call_no_autostart(bus, snap->owner, NM_PATH, DBUS_PROPS, "Get",
                          &ac_reply, "ss", NM_IFACE, "ActiveConnections") >= 0) {
        if (sd_bus_message_enter_container(ac_reply, 'v', "ao") > 0 &&
            sd_bus_message_enter_container(ac_reply, 'a', "o") > 0) {
            const char *ac_path = NULL;
            while (snap->active_conn_count < MAX_ACTIVE_CONNS &&
                   sd_bus_message_read_basic(ac_reply, 'o', &ac_path) > 0) {
                char settings_path[256] = "";
                if (get_prop_objpath(bus, snap->owner, ac_path, NM_ACTIVE_IFACE,
                                     "Connection", settings_path, sizeof(settings_path)) &&
                    strcmp(settings_path, "/") != 0) {
                    copy_str(snap->active_conn_paths[snap->active_conn_count++],
                             256U, settings_path);
                }
            }
            sd_bus_message_exit_container(ac_reply);
        }
        sd_bus_message_unref(ac_reply);
    }

    sd_bus_message *reply = NULL;
    if (call_no_autostart(bus, snap->owner, NM_SETTINGS_PATH, NM_SETTINGS_IFACE,
                          "ListConnections", &reply, "") < 0)
        return;

    if (sd_bus_message_enter_container(reply, 'a', "o") > 0) {
        const char *cpath = NULL;
        while (snap->profile_count < MAX_NET_PROFILES &&
               sd_bus_message_read_basic(reply, 'o', &cpath) > 0) {
            sd_bus_message *sreply = NULL;
            if (call_no_autostart(bus, snap->owner, cpath, NM_CONN_IFACE,
                                  "GetSettings", &sreply, "") < 0)
                continue;

            char uuid[65] = "";
            char name[129] = "";
            char ctype[33] = "";
            char wifi_ssid[65] = "";
            bool autoconnect = true;

            if (sd_bus_message_enter_container(sreply, 'a', "{sa{sv}}") > 0) {
                while (sd_bus_message_enter_container(sreply, 'e', "sa{sv}") > 0) {
                    const char *section = NULL;
                    if (sd_bus_message_read_basic(sreply, 's', &section) > 0 &&
                        strcmp(section, "connection") == 0) {
                        if (sd_bus_message_enter_container(sreply, 'a', "{sv}") > 0) {
                            while (sd_bus_message_enter_container(sreply, 'e', "sv") > 0) {
                                const char *key = NULL;
                                if (sd_bus_message_read_basic(sreply, 's', &key) > 0) {
                                    if (strcmp(key, "uuid") == 0 &&
                                        sd_bus_message_enter_container(sreply, 'v', "s") > 0) {
                                        const char *v = NULL;
                                        if (sd_bus_message_read_basic(sreply, 's', &v) > 0)
                                            copy_str(uuid, sizeof(uuid), v);
                                        sd_bus_message_exit_container(sreply);
                                    } else if (strcmp(key, "id") == 0 &&
                                               sd_bus_message_enter_container(sreply, 'v', "s") > 0) {
                                        const char *v = NULL;
                                        if (sd_bus_message_read_basic(sreply, 's', &v) > 0)
                                            copy_str(name, sizeof(name), v);
                                        sd_bus_message_exit_container(sreply);
                                    } else if (strcmp(key, "type") == 0 &&
                                               sd_bus_message_enter_container(sreply, 'v', "s") > 0) {
                                        const char *v = NULL;
                                        if (sd_bus_message_read_basic(sreply, 's', &v) > 0)
                                            copy_str(ctype, sizeof(ctype), v);
                                        sd_bus_message_exit_container(sreply);
                                    } else if (strcmp(key, "autoconnect") == 0 &&
                                               sd_bus_message_enter_container(sreply, 'v', "b") > 0) {
                                        int b = 1;
                                        if (sd_bus_message_read_basic(sreply, 'b', &b) > 0)
                                            autoconnect = (b != 0);
                                        sd_bus_message_exit_container(sreply);
                                    } else {
                                        (void)sd_bus_message_skip(sreply, "v");
                                    }
                                }
                                sd_bus_message_exit_container(sreply);
                            }
                            sd_bus_message_exit_container(sreply);
                        }
                    } else if (section != NULL && strcmp(section, "802-11-wireless") == 0) {
                        if (sd_bus_message_enter_container(sreply, 'a', "{sv}") > 0) {
                            while (sd_bus_message_enter_container(sreply, 'e', "sv") > 0) {
                                const char *key = NULL;
                                if (sd_bus_message_read_basic(sreply, 's', &key) > 0 &&
                                    strcmp(key, "ssid") == 0 &&
                                    sd_bus_message_enter_container(sreply, 'v', "ay") > 0) {
                                    const void *raw = NULL;
                                    size_t raw_len = 0U;
                                    if (sd_bus_message_read_array(sreply, 'y', &raw, &raw_len) >= 0)
                                        (void)sanitize_ssid((const uint8_t *)raw, raw_len, wifi_ssid);
                                    sd_bus_message_exit_container(sreply);
                                } else {
                                    (void)sd_bus_message_skip(sreply, "v");
                                }
                                sd_bus_message_exit_container(sreply);
                            }
                            sd_bus_message_exit_container(sreply);
                        }
                    } else {
                        (void)sd_bus_message_skip(sreply, "a{sv}");
                    }
                    sd_bus_message_exit_container(sreply);
                }
                sd_bus_message_exit_container(sreply);
            }
            sd_bus_message_unref(sreply);

            if (uuid[0] != '\0' && name[0] != '\0') {
                struct nm_profile *p = &snap->profiles[snap->profile_count++];
                memset(p, 0, sizeof(*p));
                make_opaque_id("conn", cpath, p->id);
                copy_str(p->path, sizeof(p->path), cpath);
                copy_str(p->uuid, sizeof(p->uuid), uuid);
                copy_str(p->name, sizeof(p->name), name);
                if (wifi_ssid[0] != '\0')
                    copy_str(p->wifi_ssid, sizeof(p->wifi_ssid), wifi_ssid);
                copy_str(p->raw_type, sizeof(p->raw_type), ctype);
                p->kind = nm_profile_kind(ctype);
                p->active = is_conn_active(snap, cpath);
                p->autoconnect = autoconnect;
            }
        }
        sd_bus_message_exit_container(reply);
    }
    sd_bus_message_unref(reply);
}

static bool collect_snapshot(sd_bus *bus, struct nm_snapshot *snap) {
    memset(snap, 0, sizeof(*snap));
    snap->state = "unknown";
    snap->connectivity = "unknown";
    snap->dual_wlan_persisted = is_dual_wlan_persisted();

    sd_bus_message *own = NULL;
    if (call_no_autostart(bus, DBUS_SERVICE, DBUS_PATH, DBUS_SERVICE,
                          "GetNameOwner", &own, "s", NM_SERVICE) < 0)
        return false;
    const char *owner = NULL;
    bool ok_owner = sd_bus_message_read_basic(own, 's', &owner) > 0 &&
                    owner != NULL && owner[0] == ':' &&
                    copy_str(snap->owner, sizeof(snap->owner), owner);
    sd_bus_message_unref(own);
    if (!ok_owner) return false;

    snap->available = true;
    snap->has_version = get_prop_string(bus, snap->owner, NM_PATH, NM_IFACE,
                                        "Version", snap->version, sizeof(snap->version));
    uint32_t uval = 0;
    if (get_prop_u32(bus, snap->owner, NM_PATH, NM_IFACE, "State", &uval))
        snap->state = nm_state_name(uval);
    if (get_prop_u32(bus, snap->owner, NM_PATH, NM_IFACE, "Connectivity", &uval))
        snap->connectivity = nm_connectivity_name(uval);
    (void)get_prop_bool(bus, snap->owner, NM_PATH, NM_IFACE,
                        "WirelessEnabled", &snap->wireless_enabled);
    (void)get_prop_bool(bus, snap->owner, NM_PATH, NM_IFACE,
                        "WirelessHardwareEnabled", &snap->wireless_hw_enabled);

    collect_profiles(bus, snap);

    sd_bus_message *devs = NULL;
    if (call_no_autostart(bus, snap->owner, NM_PATH, NM_IFACE,
                          "GetAllDevices", &devs, "") >= 0) {
        if (sd_bus_message_enter_container(devs, 'a', "o") > 0) {
            const char *dpath = NULL;
            while (snap->device_count < MAX_NET_DEVICES &&
                   sd_bus_message_read_basic(devs, 'o', &dpath) > 0) {
                char iface[33] = "";
                if (!get_prop_string(bus, snap->owner, dpath, NM_DEV_IFACE,
                                     "Interface", iface, sizeof(iface)) ||
                    iface[0] == '\0')
                    continue;
                uint32_t dtype = 0, dstate = 0;
                (void)get_prop_u32(bus, snap->owner, dpath, NM_DEV_IFACE, "DeviceType", &dtype);
                (void)get_prop_u32(bus, snap->owner, dpath, NM_DEV_IFACE, "State", &dstate);

                struct nm_device *dev = &snap->devices[snap->device_count++];
                memset(dev, 0, sizeof(*dev));
                make_opaque_id("dev", dpath, dev->id);
                copy_str(dev->path, sizeof(dev->path), dpath);
                copy_str(dev->iface, sizeof(dev->iface), iface);
                dev->kind = nm_dev_kind(dtype);
                dev->state = nm_dev_state(dstate);
                dev->route_metric = -1;

                char ac_path[256] = "";
                if (get_prop_objpath(bus, snap->owner, dpath, NM_DEV_IFACE,
                                     "ActiveConnection", ac_path, sizeof(ac_path)) &&
                    strcmp(ac_path, "/") != 0) {
                    char spath[256] = "";
                    if (get_prop_objpath(bus, snap->owner, ac_path, NM_ACTIVE_IFACE,
                                         "Connection", spath, sizeof(spath)) &&
                        strcmp(spath, "/") != 0) {
                        copy_str(dev->active_conn_path, sizeof(dev->active_conn_path), spath);
                        make_opaque_id("conn", spath, dev->active_conn_id);
                        dev->has_active_conn = true;
                    }
                }

                char ip4_path[256] = "";
                if (get_prop_objpath(bus, snap->owner, dpath, NM_DEV_IFACE,
                                     "Ip4Config", ip4_path, sizeof(ip4_path))) {
                    dev->has_ipv4 = get_ip4_address(bus, snap->owner, ip4_path,
                                                    dev->ipv4, sizeof(dev->ipv4));
                }

                if (strcmp(dev->kind, "wifi") == 0) {
                    bool is_primary = (snap->wifi_device_count == 0U);
                    dev->role = is_primary ? "primary" : "secondary";
                    dev->route_metric = is_primary ? 600 : 650;
                    dev->has_phy = read_wifi_phy_name(dev->iface, dev->phy);
                    if (dev->has_phy) {
                        for (size_t prev = 0U; prev + 1U < snap->device_count; ++prev) {
                            const struct nm_device *pd = &snap->devices[prev];
                            if (strcmp(pd->kind, "wifi") == 0 && pd->has_phy &&
                                strcmp(pd->phy, dev->phy) == 0) {
                                dev->virtual_sta = true;
                                snap->virtual_sta_active = true;
                                break;
                            }
                        }
                    } else if (!is_primary && snap->dual_wlan_persisted &&
                               strcmp(dev->iface, "wlan1") == 0) {
                        dev->virtual_sta = true;
                        snap->virtual_sta_active = true;
                    }
                    snap->wifi_device_count++;
                    if (strcmp(dev->state, "activated") == 0)
                        snap->connected_wifi_count++;
                    collect_wifi_aps(bus, snap, dev);
                }
            }
            sd_bus_message_exit_container(devs);
        }
        sd_bus_message_unref(devs);
    }
    return true;
}

static const struct nm_device *find_device(const struct nm_snapshot *snap, const char *id) {
    if (id == NULL) return NULL;
    for (size_t i = 0; i < snap->device_count; ++i) {
        if (strcmp(snap->devices[i].id, id) == 0) return &snap->devices[i];
    }
    return NULL;
}

static const struct nm_ap *find_ap(const struct nm_snapshot *snap, const char *id) {
    if (id == NULL) return NULL;
    for (size_t i = 0; i < snap->ap_count; ++i) {
        if (strcmp(snap->aps[i].id, id) == 0) return &snap->aps[i];
    }
    return NULL;
}

static const struct nm_profile *find_profile(const struct nm_snapshot *snap, const char *id) {
    if (id == NULL) return NULL;
    for (size_t i = 0; i < snap->profile_count; ++i) {
        if (strcmp(snap->profiles[i].id, id) == 0) return &snap->profiles[i];
    }
    return NULL;
}

static const struct nm_profile *find_saved_wifi_profile_for_ssid(const struct nm_snapshot *snap,
                                                                 const char *ssid) {
    if (snap == NULL || ssid == NULL || ssid[0] == '\0') return NULL;
    for (size_t i = 0; i < snap->profile_count; ++i) {
        const struct nm_profile *p = &snap->profiles[i];
        if (strcmp(p->kind, "wifi") != 0) continue;
        if (p->wifi_ssid[0] != '\0' && strcmp(p->wifi_ssid, ssid) == 0) return p;
        if (p->wifi_ssid[0] == '\0' && strcmp(p->name, ssid) == 0) return p;
    }
    return NULL;
}

static bool compute_network_plan_sha(const struct nm_snapshot *snap,
                                     const char *action, const char *target_id,
                                     const char *device_id,
                                     bool has_bool, bool val_bool,
                                     const char *target_state, char out[65]) {
    char canonical[1024];
    int n = 0;
    if (device_id != NULL && device_id[0] != '\0') {
        n = snprintf(canonical, sizeof(canonical),
                     "%s|%s|%s|%d|%s|%s|%s|%s|dev=%s",
                     NET_SCHEMA, snap->owner, snap->state,
                     snap->wireless_enabled ? 1 : 0,
                     action, target_id,
                     has_bool ? (val_bool ? "true" : "false") : "null",
                     target_state != NULL ? target_state : "",
                     device_id);
    } else {
        n = snprintf(canonical, sizeof(canonical),
                     "%s|%s|%s|%d|%s|%s|%s|%s",
                     NET_SCHEMA, snap->owner, snap->state,
                     snap->wireless_enabled ? 1 : 0,
                     action, target_id,
                     has_bool ? (val_bool ? "true" : "false") : "null",
                     target_state != NULL ? target_state : "");
    }
    if (n <= 0 || (size_t)n >= sizeof(canonical)) return false;
    return sha256_hex_buf(canonical, (size_t)n, out);
}

static bool read_secret_from_fd(int fd, char out[MAX_SECRET_BYTES + 1U], size_t *out_len) {
    if (fd < 0 || isatty(fd)) return false;
    size_t total = 0U;
    while (total < MAX_SECRET_BYTES) {
        ssize_t n = read(fd, out + total, MAX_SECRET_BYTES - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            explicit_bzero(out, MAX_SECRET_BYTES + 1U);
            return false;
        }
        if (n == 0) break;
        total += (size_t)n;
    }
    char extra = 0;
    if (read(fd, &extra, 1U) > 0 && extra != '\n' && extra != '\r') {
        explicit_bzero(out, MAX_SECRET_BYTES + 1U);
        return false;
    }
    while (total > 0U && (out[total - 1U] == '\n' || out[total - 1U] == '\r'))
        --total;
    out[total] = '\0';
    for (size_t i = 0; i < total; ++i) {
        unsigned char c = (unsigned char)out[i];
        if (c < 0x20U || c == 0x7FU) {
            explicit_bzero(out, MAX_SECRET_BYTES + 1U);
            return false;
        }
    }
    *out_len = total;
    return total >= 8U;
}

static void emit_network(const char *op, const char *status, const struct nm_snapshot *snap,
                         const char *plan_action, const char *plan_target,
                         const char *plan_device,
                         bool has_bool, bool val_bool, bool requires_secret,
                         bool dry_run, const char *plan_sha,
                         const char *diagnostic, bool json_fmt) {
    if (!json_fmt) {
        printf("synapse-settings network %s: %s\n", op, status);
        printf("  manager: available=%s state=%s connectivity=%s wifi=%s\n",
               snap->available ? "true" : "false", snap->state, snap->connectivity,
               snap->wireless_enabled ? "enabled" : "disabled");
        printf("  dual_wlan: wifi_devices=%u connected=%u virtual_sta=%s persisted=%s\n",
               snap->wifi_device_count, snap->connected_wifi_count,
               snap->virtual_sta_active ? "true" : "false",
               snap->dual_wlan_persisted ? "true" : "false");
        printf("  devices: %zu  wifi_networks: %zu  profiles: %zu\n",
               snap->device_count, snap->ap_count, snap->profile_count);
        if (plan_action != NULL && plan_sha != NULL) {
            printf("  plan: action=%s target=%s dry_run=%s sha256=%s\n",
                   plan_action, plan_target, dry_run ? "true" : "false", plan_sha);
        }
        if (diagnostic != NULL) printf("  diagnostic: %s\n", diagnostic);
        return;
    }

    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(NET_SCHEMA));
    json_object_object_add(root, "operation", json_object_new_string(op));
    json_object_object_add(root, "status", json_object_new_string(status));

    json_object *dw = json_object_new_object();
    json_object_object_add(dw, "wifiDeviceCount", json_object_new_int((int)snap->wifi_device_count));
    json_object_object_add(dw, "connectedWifiCount", json_object_new_int((int)snap->connected_wifi_count));
    json_object_object_add(dw, "virtualStaActive", json_object_new_boolean(snap->virtual_sta_active));
    json_object_object_add(dw, "persisted", json_object_new_boolean(snap->dual_wlan_persisted));
    json_object_object_add(root, "dualWlan", dw);

    json_object *mgr = json_object_new_object();
    json_object_object_add(mgr, "available", json_object_new_boolean(snap->available));
    json_object_object_add(mgr, "version",
                           snap->has_version ? json_object_new_string(snap->version) : NULL);
    json_object_object_add(mgr, "state", json_object_new_string(snap->state));
    json_object_object_add(mgr, "connectivity", json_object_new_string(snap->connectivity));
    json_object_object_add(mgr, "wirelessEnabled", json_object_new_boolean(snap->wireless_enabled));
    json_object_object_add(mgr, "wirelessHardwareEnabled",
                           json_object_new_boolean(snap->wireless_hw_enabled));
    json_object_object_add(root, "manager", mgr);

    json_object *devs = json_object_new_array();
    for (size_t i = 0; i < snap->device_count; ++i) {
        const struct nm_device *d = &snap->devices[i];
        json_object *o = json_object_new_object();
        json_object_object_add(o, "id", json_object_new_string(d->id));
        json_object_object_add(o, "interface", json_object_new_string(d->iface));
        json_object_object_add(o, "kind", json_object_new_string(d->kind));
        json_object_object_add(o, "state", json_object_new_string(d->state));
        json_object_object_add(o, "activeConnectionId",
                               d->has_active_conn ? json_object_new_string(d->active_conn_id) : NULL);
        json_object_object_add(o, "ipv4", d->has_ipv4 ? json_object_new_string(d->ipv4) : NULL);
        json_object_object_add(o, "phy", d->has_phy ? json_object_new_string(d->phy) : NULL);
        json_object_object_add(o, "role", d->role != NULL ? json_object_new_string(d->role) : NULL);
        json_object_object_add(o, "virtualSta", json_object_new_boolean(d->virtual_sta));
        json_object_object_add(o, "activeSsid",
                               d->has_active_ssid ? json_object_new_string(d->active_ssid) : NULL);
        json_object_object_add(o, "routeMetric",
                               d->route_metric >= 0 ? json_object_new_int(d->route_metric) : NULL);
        json_object_array_add(devs, o);
    }
    json_object_object_add(root, "devices", devs);

    json_object *aps = json_object_new_array();
    for (size_t i = 0; i < snap->ap_count; ++i) {
        const struct nm_ap *a = &snap->aps[i];
        json_object *o = json_object_new_object();
        json_object_object_add(o, "id", json_object_new_string(a->id));
        json_object_object_add(o, "ssid", json_object_new_string(a->ssid));
        json_object_object_add(o, "strength", json_object_new_int((int)a->strength));
        json_object_object_add(o, "secured", json_object_new_boolean(a->secured));
        json_object_object_add(o, "active", json_object_new_boolean(a->active));
        json_object_object_add(o, "deviceId", json_object_new_string(a->dev_id));
        if (a->dev_iface[0] != '\0')
            json_object_object_add(o, "interface", json_object_new_string(a->dev_iface));
        json_object_array_add(aps, o);
    }
    json_object_object_add(root, "wifiNetworks", aps);

    json_object *profs = json_object_new_array();
    for (size_t i = 0; i < snap->profile_count; ++i) {
        const struct nm_profile *p = &snap->profiles[i];
        json_object *o = json_object_new_object();
        json_object_object_add(o, "id", json_object_new_string(p->id));
        json_object_object_add(o, "uuid", json_object_new_string(p->uuid));
        json_object_object_add(o, "name", json_object_new_string(p->name));
        json_object_object_add(o, "kind", json_object_new_string(p->kind));
        json_object_object_add(o, "active", json_object_new_boolean(p->active));
        json_object_object_add(o, "autoconnect", json_object_new_boolean(p->autoconnect));
        json_object_array_add(profs, o);
    }
    json_object_object_add(root, "profiles", profs);

    if (plan_action != NULL && plan_sha != NULL) {
        json_object *po = json_object_new_object();
        json_object_object_add(po, "dryRun", json_object_new_boolean(dry_run));
        json_object_object_add(po, "action", json_object_new_string(plan_action));
        json_object_object_add(po, "targetId", json_object_new_string(plan_target));
        if (plan_device != NULL && plan_device[0] != '\0')
            json_object_object_add(po, "deviceId", json_object_new_string(plan_device));
        json_object_object_add(po, "valueBool", has_bool ? json_object_new_boolean(val_bool) : NULL);
        json_object_object_add(po, "requiresSecret", json_object_new_boolean(requires_secret));
        json_object_object_add(po, "planSha256", json_object_new_string(plan_sha));
        json_object_object_add(root, "plan", po);
    }

    if (diagnostic != NULL)
        json_object_object_add(root, "diagnostic", json_object_new_string(diagnostic));

    const char *serialized = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (serialized != NULL) printf("%s\n", serialized);
    json_object_put(root);
}

static bool apply_wifi_connect(sd_bus *bus, const struct nm_snapshot *snap,
                               const struct nm_ap *ap, const char *secret) {
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(bus, &m, snap->owner, NM_PATH,
                                           NM_IFACE, "AddAndActivateConnection");
    if (r < 0) return false;
    (void)sd_bus_message_set_auto_start(m, 0);
    (void)sd_bus_message_set_allow_interactive_authorization(m, 0);

    r = sd_bus_message_open_container(m, 'a', "{sa{sv}}");
    /* connection section */
    if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sa{sv}");
    if (r >= 0) r = sd_bus_message_append_basic(m, 's', "connection");
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "id", "s", ap->ssid);
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "type", "s", "802-11-wireless");
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);

    /* 802-11-wireless section */
    if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sa{sv}");
    if (r >= 0) r = sd_bus_message_append_basic(m, 's', "802-11-wireless");
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sv");
    if (r >= 0) r = sd_bus_message_append_basic(m, 's', "ssid");
    if (r >= 0) r = sd_bus_message_open_container(m, 'v', "ay");
    if (r >= 0) r = sd_bus_message_append_array(m, 'y', ap->raw_ssid, ap->raw_ssid_len);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);

    /* 802-11-wireless-security section when secured */
    if (r >= 0 && ap->secured && secret != NULL) {
        r = sd_bus_message_open_container(m, 'e', "sa{sv}");
        if (r >= 0) r = sd_bus_message_append_basic(m, 's', "802-11-wireless-security");
        if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
        if (r >= 0) r = sd_bus_message_append(m, "{sv}", "key-mgmt", "s", "wpa-psk");
        if (r >= 0) r = sd_bus_message_append(m, "{sv}", "psk", "s", secret);
        if (r >= 0) r = sd_bus_message_close_container(m);
        if (r >= 0) r = sd_bus_message_close_container(m);
    }

    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_append(m, "oo", ap->dev_path, ap->path);

    sd_bus_message *reply = NULL;
    if (r >= 0) r = sd_bus_call(bus, m, CALL_TIMEOUT_USEC, NULL, &reply);
    sd_bus_message_unref(m);
    if (reply != NULL) sd_bus_message_unref(reply);
    return r >= 0;
}

static bool apply_wifi_toggle(sd_bus *bus, const struct nm_snapshot *snap, bool enable) {
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(bus, &m, snap->owner, NM_PATH, DBUS_PROPS, "Set");
    if (r < 0) return false;
    (void)sd_bus_message_set_auto_start(m, 0);
    (void)sd_bus_message_set_allow_interactive_authorization(m, 0);
    int bval = enable ? 1 : 0;
    r = sd_bus_message_append(m, "ssv", NM_IFACE, "WirelessEnabled", "b", bval);
    sd_bus_message *reply = NULL;
    if (r >= 0) r = sd_bus_call(bus, m, CALL_TIMEOUT_USEC, NULL, &reply);
    sd_bus_message_unref(m);
    if (reply != NULL) sd_bus_message_unref(reply);
    return r >= 0;
}

static bool apply_set_autoconnect(sd_bus *bus, const struct nm_snapshot *snap,
                                  const struct nm_profile *prof, bool enable) {
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(bus, &m, snap->owner, prof->path,
                                           NM_CONN_IFACE, "Update");
    if (r < 0) return false;
    (void)sd_bus_message_set_auto_start(m, 0);
    (void)sd_bus_message_set_allow_interactive_authorization(m, 0);

    int bval = enable ? 1 : 0;
    r = sd_bus_message_open_container(m, 'a', "{sa{sv}}");
    if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sa{sv}");
    if (r >= 0) r = sd_bus_message_append_basic(m, 's', "connection");
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "id", "s", prof->name);
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "uuid", "s", prof->uuid);
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "type", "s", prof->raw_type);
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "autoconnect", "b", bval);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);

    sd_bus_message *reply = NULL;
    if (r >= 0) r = sd_bus_call(bus, m, CALL_TIMEOUT_USEC, NULL, &reply);
    sd_bus_message_unref(m);
    if (reply != NULL) sd_bus_message_unref(reply);
    return r >= 0;
}

static bool apply_dual_wlan_toggle(bool enable) {
    const char *helper = "/usr/bin/synapse-dual-wlan";
    bool direct_exec = (geteuid() == 0);
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *test_bin = getenv("SYNAPSE_SETTINGS_TEST_DUAL_WLAN_BIN");
    if (test_bin != NULL && test_bin[0] == '/' && access(test_bin, X_OK) == 0) {
        helper = test_bin;
        direct_exec = true;
    }
#endif
    const char *subcmd = enable ? "enable" : "disable";
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        int dn_in = open("/dev/null", O_RDONLY);
        if (dn_in >= 0) {
            (void)dup2(dn_in, STDIN_FILENO);
            if (dn_in > 2) close(dn_in);
        }
        int dn_out = open("/dev/null", O_WRONLY);
        if (dn_out >= 0) {
            (void)dup2(dn_out, STDOUT_FILENO);
            (void)dup2(dn_out, STDERR_FILENO);
            if (dn_out > 2) close(dn_out);
        }
        if (direct_exec) {
            char *const argv_direct[] = {
                (char *)helper, (char *)subcmd, (char *)"--format", (char *)"json", NULL
            };
            execv(helper, argv_direct);
        } else {
            char *const argv_pkexec[] = {
                (char *)"/usr/bin/pkexec", (char *)helper,
                (char *)subcmd, (char *)"--format", (char *)"json", NULL
            };
            execv("/usr/bin/pkexec", argv_pkexec);
        }
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void network_usage(FILE *out) {
    fputs("Usage:\n"
          "  synapse-settings network status [--format text|json]\n"
          "  synapse-settings network scan --device DEV_ID [--format text|json]\n"
          "  synapse-settings network plan --action ACTION --target ID [--device DEV_ID] [--value true|false] [--format text|json]\n"
          "  synapse-settings network apply --action ACTION --target ID [--device DEV_ID] [--value true|false] [--secret-stdin] --confirm SHA256 --ack synapse-settings/network/v1 [--format text|json]\n"
          "  synapse-settings network session <discover|status|profile-add|profile-remove|assign|unassign|resolve|check-dest|exec> ...\n",
          out);
}

int settings_network_command(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "session") == 0) {
        return settings_session_network_command(argc - 1, argv + 1);
    }
    if (argc < 2 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        network_usage(argc < 2 ? stderr : stdout);
        return argc < 2 ? 2 : 0;
    }
    const char *sub = argv[1];
    if (strcmp(sub, "status") != 0 && strcmp(sub, "scan") != 0 &&
        strcmp(sub, "plan") != 0 && strcmp(sub, "apply") != 0) {
        network_usage(stderr);
        return 2;
    }

    bool json_fmt = false;
    const char *device_id = NULL;
    const char *action = NULL;
    const char *target = NULL;
    bool has_bool = false;
    bool val_bool = false;
    bool secret_stdin = false;
    const char *confirm = NULL;
    const char *ack = NULL;

    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            const char *f = argv[++i];
            if (strcmp(f, "json") == 0) json_fmt = true;
            else if (strcmp(f, "text") == 0) json_fmt = false;
            else { network_usage(stderr); return 2; }
        } else if (strcmp(argv[i], "--device") == 0 && i + 1 < argc) {
            device_id = argv[++i];
        } else if (strcmp(argv[i], "--action") == 0 && i + 1 < argc) {
            action = argv[++i];
        } else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            target = argv[++i];
        } else if (strcmp(argv[i], "--value") == 0 && i + 1 < argc) {
            const char *v = argv[++i];
            if (strcmp(v, "true") == 0) { has_bool = true; val_bool = true; }
            else if (strcmp(v, "false") == 0) { has_bool = true; val_bool = false; }
            else { network_usage(stderr); return 2; }
        } else if (strcmp(argv[i], "--secret-stdin") == 0) {
            secret_stdin = true;
        } else if (strcmp(argv[i], "--confirm") == 0 && i + 1 < argc) {
            confirm = argv[++i];
        } else if (strcmp(argv[i], "--ack") == 0 && i + 1 < argc) {
            ack = argv[++i];
        } else {
            network_usage(stderr);
            return 2;
        }
    }

    struct nm_snapshot *snap = calloc(1U, sizeof(*snap));
    if (snap == NULL) return 1;
    snap->state = "unknown";
    snap->connectivity = "unknown";

    sd_bus *bus = NULL;
    if (bus_open(&bus) < 0 || !collect_snapshot(bus, snap)) {
        emit_network(sub, "unavailable", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                     "NetworkManager is unavailable on D-Bus (auto-start disabled).", json_fmt);
        if (bus != NULL) sd_bus_unref(bus);
        free(snap);
        return strcmp(sub, "status") == 0 ? 0 : 4;
    }

    int rc = 0;
    if (strcmp(sub, "status") == 0) {
        emit_network("status", "ok", snap, NULL, NULL, NULL, false, false, false, true, NULL, NULL, json_fmt);
        goto cleanup;
    }

    if (strcmp(sub, "scan") == 0) {
        const struct nm_device *dev = find_device(snap, device_id);
        if (dev == NULL || strcmp(dev->kind, "wifi") != 0) {
            emit_network("scan", "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                         "Unknown or non-Wi-Fi device identifier.", json_fmt);
            rc = 2;
            goto cleanup;
        }
        sd_bus_message *m = NULL;
        int r = sd_bus_message_new_method_call(bus, &m, snap->owner, dev->path,
                                               NM_WIFI_IFACE, "RequestScan");
        if (r >= 0) {
            (void)sd_bus_message_set_auto_start(m, 0);
            (void)sd_bus_message_set_allow_interactive_authorization(m, 0);
            r = sd_bus_message_open_container(m, 'a', "{sv}");
            if (r >= 0) r = sd_bus_message_close_container(m);
        }
        sd_bus_message *reply = NULL;
        if (r >= 0) r = sd_bus_call(bus, m, CALL_TIMEOUT_USEC, NULL, &reply);
        if (m != NULL) sd_bus_message_unref(m);
        if (reply != NULL) sd_bus_message_unref(reply);
        if (r < 0) {
            emit_network("scan", "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                         "NetworkManager rejected RequestScan.", json_fmt);
            rc = 1;
            goto cleanup;
        }
        (void)collect_snapshot(bus, snap);
        emit_network("scan", "ok", snap, NULL, NULL, NULL, false, false, false, true, NULL, NULL, json_fmt);
        goto cleanup;
    }

    /* Validate plan / apply target & state */
    if (action == NULL || target == NULL) {
        emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                     "Missing required --action or --target.", json_fmt);
        rc = 2;
        goto cleanup;
    }

    bool requires_secret = false;
    const char *target_state = NULL;
    const struct nm_device *target_dev = NULL;
    const struct nm_ap *target_ap = NULL;
    const struct nm_profile *target_prof = NULL;
    const struct nm_profile *saved_wifi_prof = NULL;
    const char *bound_device_id = NULL;

    if (strcmp(action, "wifi-toggle") == 0) {
        if (strcmp(target, "wireless") != 0 || !has_bool) {
            emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                         "wifi-toggle requires --target wireless --value true|false.", json_fmt);
            rc = 2;
            goto cleanup;
        }
        if (val_bool && !snap->wireless_hw_enabled) {
            emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                         "Wireless radio is hardware-blocked.", json_fmt);
            rc = 2;
            goto cleanup;
        }
        target_state = snap->wireless_enabled ? "enabled" : "disabled";
    } else if (strcmp(action, "dual-wlan-toggle") == 0) {
        if (strcmp(target, "dual-wlan") != 0 || !has_bool) {
            emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                         "dual-wlan-toggle requires --target dual-wlan --value true|false.", json_fmt);
            rc = 2;
            goto cleanup;
        }
        if (val_bool && (!snap->wireless_enabled || !snap->wireless_hw_enabled)) {
            emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                         "Wireless radio must be enabled before provisioning secondary WLAN.", json_fmt);
            rc = 2;
            goto cleanup;
        }
        target_state = (snap->virtual_sta_active || snap->dual_wlan_persisted) ? "enabled" : "disabled";
    } else if (strcmp(action, "connect-profile") == 0 ||
               strcmp(action, "forget-profile") == 0 ||
               strcmp(action, "set-autoconnect") == 0) {
        target_prof = find_profile(snap, target);
        if (target_prof == NULL) {
            emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                         "Unknown network profile identifier.", json_fmt);
            rc = 2;
            goto cleanup;
        }
        if (strcmp(action, "set-autoconnect") == 0 && !has_bool) {
            emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                         "set-autoconnect requires --value true|false.", json_fmt);
            rc = 2;
            goto cleanup;
        }
        if (strcmp(action, "connect-profile") == 0 && device_id != NULL) {
            target_dev = find_device(snap, device_id);
            if (target_dev == NULL ||
                (strcmp(target_prof->kind, "wifi") == 0 && strcmp(target_dev->kind, "wifi") != 0)) {
                emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                             "Invalid or incompatible --device for connect-profile.", json_fmt);
                rc = 2;
                goto cleanup;
            }
            bound_device_id = target_dev->id;
        }
        target_state = target_prof->active ? "active" : "inactive";
    } else if (strcmp(action, "disconnect-device") == 0) {
        target_dev = find_device(snap, target);
        if (target_dev == NULL) {
            emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                         "Unknown network device identifier.", json_fmt);
            rc = 2;
            goto cleanup;
        }
        target_state = target_dev->state;
    } else if (strcmp(action, "connect-wifi") == 0) {
        target_ap = find_ap(snap, target);
        if (target_ap == NULL) {
            emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                         "Unknown Wi-Fi access point identifier.", json_fmt);
            rc = 2;
            goto cleanup;
        }
        saved_wifi_prof = find_saved_wifi_profile_for_ssid(snap, target_ap->ssid);
        requires_secret = target_ap->secured && (saved_wifi_prof == NULL);
        target_state = target_ap->active ? "active" : "inactive";
    } else {
        emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                     "Unsupported network action.", json_fmt);
        rc = 2;
        goto cleanup;
    }

    char plan_sha[65];
    if (!compute_network_plan_sha(snap, action, target, bound_device_id,
                                  has_bool, val_bool, target_state, plan_sha)) {
        emit_network(sub, "rejected", snap, NULL, NULL, NULL, false, false, false, true, NULL,
                     "Failed to compute network planSha256.", json_fmt);
        rc = 1;
        goto cleanup;
    }

    if (strcmp(sub, "plan") == 0) {
        emit_network("plan", "planned", snap, action, target, bound_device_id, has_bool, val_bool,
                     requires_secret, true, plan_sha, NULL, json_fmt);
        goto cleanup;
    }

    /* sub == "apply" */
    if (ack == NULL || strcmp(ack, NET_ACK) != 0) {
        emit_network("apply", "rejected", snap, action, target, bound_device_id, has_bool, val_bool,
                     requires_secret, true, plan_sha,
                     "Missing required --ack synapse-settings/network/v1.", json_fmt);
        rc = 2;
        goto cleanup;
    }
    if (!valid_hex64(confirm) || strcmp(confirm, plan_sha) != 0) {
        emit_network("apply", "rejected", snap, action, target, bound_device_id, has_bool, val_bool,
                     requires_secret, true, plan_sha,
                     "Confirmation token does not match current network planSha256.", json_fmt);
        rc = 2;
        goto cleanup;
    }

    char secret_buf[MAX_SECRET_BYTES + 1U];
    memset(secret_buf, 0, sizeof(secret_buf));
    size_t secret_len = 0U;
    if (requires_secret || secret_stdin) {
        if (!secret_stdin || !read_secret_from_fd(STDIN_FILENO, secret_buf, &secret_len)) {
            explicit_bzero(secret_buf, sizeof(secret_buf));
            emit_network("apply", "rejected", snap, action, target, bound_device_id, has_bool, val_bool,
                         requires_secret, true, plan_sha,
                         "Secured Wi-Fi connection requires a valid passphrase on non-TTY --secret-stdin.",
                         json_fmt);
            rc = 2;
            goto cleanup;
        }
    }

    bool applied = false;
    if (strcmp(action, "wifi-toggle") == 0) {
        applied = apply_wifi_toggle(bus, snap, val_bool);
    } else if (strcmp(action, "dual-wlan-toggle") == 0) {
        applied = apply_dual_wlan_toggle(val_bool);
    } else if (strcmp(action, "connect-profile") == 0) {
        sd_bus_message *reply = NULL;
        const char *dev_path = (target_dev != NULL) ? target_dev->path : "/";
        applied = call_no_autostart(bus, snap->owner, NM_PATH, NM_IFACE,
                                    "ActivateConnection", &reply, "ooo",
                                    target_prof->path, dev_path, "/") >= 0;
        if (reply != NULL) sd_bus_message_unref(reply);
    } else if (strcmp(action, "disconnect-device") == 0) {
        sd_bus_message *reply = NULL;
        applied = call_no_autostart(bus, snap->owner, target_dev->path, NM_DEV_IFACE,
                                    "Disconnect", &reply, "") >= 0;
        if (reply != NULL) sd_bus_message_unref(reply);
    } else if (strcmp(action, "connect-wifi") == 0) {
        if (!secret_stdin && target_ap->secured && saved_wifi_prof != NULL) {
            sd_bus_message *reply = NULL;
            applied = call_no_autostart(bus, snap->owner, NM_PATH, NM_IFACE,
                                        "ActivateConnection", &reply, "ooo",
                                        saved_wifi_prof->path, target_ap->dev_path,
                                        target_ap->path) >= 0;
            if (reply != NULL) sd_bus_message_unref(reply);
        } else {
            applied = apply_wifi_connect(bus, snap, target_ap,
                                         (requires_secret || secret_stdin) ? secret_buf : NULL);
        }
    } else if (strcmp(action, "forget-profile") == 0) {
        sd_bus_message *reply = NULL;
        applied = call_no_autostart(bus, snap->owner, target_prof->path, NM_CONN_IFACE,
                                    "Delete", &reply, "") >= 0;
        if (reply != NULL) sd_bus_message_unref(reply);
    } else if (strcmp(action, "set-autoconnect") == 0) {
        applied = apply_set_autoconnect(bus, snap, target_prof, val_bool);
    }
    explicit_bzero(secret_buf, sizeof(secret_buf));

    if (!applied) {
        emit_network("apply", "rejected", snap, action, target, bound_device_id, has_bool, val_bool,
                     requires_secret, false, plan_sha,
                     "NetworkManager rejected the requested operation.", json_fmt);
        rc = 1;
        goto cleanup;
    }

    (void)collect_snapshot(bus, snap);
    emit_network("apply", "applied", snap, action, target, bound_device_id, has_bool, val_bool,
                 requires_secret, false, plan_sha, NULL, json_fmt);

cleanup:
    sd_bus_unref(bus);
    free(snap);
    return rc;
}

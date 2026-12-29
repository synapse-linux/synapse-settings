// SPDX-License-Identifier: MIT
// Per-session / per-shell isolated network connection authority for synapse-settings.
// Supports Direct, VPN (NetworkManager D-Bus + kernel wg*/tun*/tap*/tailscale*/ppp*),
// Thunderbolt (thunderbolt*/tb*/bridge* with link-local peer + mandatory IPv6 zone ID
// and MTU hint), and Tor (loopback SOCKS5h ATYP=0x03, RFC 1929 IsolateSOCKSAuth per
// session, .onion exclusivity, and LAN/mDNS/loopback leak blocking).
// Fail-closed by default; never mutates the host global routing table or system credentials.

#define _GNU_SOURCE

#include "settings_internal.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#define SNET_SCHEMA "synapse.settings.session-network/v1"
#define SNET_STORE_SCHEMA "synapse.settings.session-network-store/v1"
#define SNET_MAX_PROFILES 32U
#define SNET_MAX_SESSIONS 64U
#define SNET_MAX_DISCOVERED 64U
#define SNET_MAX_FILE_BYTES 65536U
#define SNET_ID_LEN 65U
#define SNET_LABEL_LEN 65U
#define SNET_IFACE_LEN 33U
#define SNET_ADDR_LEN 80U
#define SNET_CALL_TIMEOUT_USEC 1500000ULL
#define SNET_PROBE_TIMEOUT_MS 400

#define NM_SERVICE "org.freedesktop.NetworkManager"
#define NM_PATH "/org/freedesktop/NetworkManager"
#define NM_IFACE "org.freedesktop.NetworkManager"
#define NM_SETTINGS_PATH "/org/freedesktop/NetworkManager/Settings"
#define NM_SETTINGS_IFACE "org.freedesktop.NetworkManager.Settings"
#define NM_CONN_IFACE "org.freedesktop.NetworkManager.Settings.Connection"
#define NM_ACTIVE_IFACE "org.freedesktop.NetworkManager.Connection.Active"
#define DBUS_SERVICE "org.freedesktop.DBus"
#define DBUS_PATH "/org/freedesktop/DBus"
#define DBUS_PROPS "org.freedesktop.DBus.Properties"

typedef enum {
    PROF_DIRECT = 0,
    PROF_VPN = 1,
    PROF_THUNDERBOLT = 2,
    PROF_TOR = 3,
    PROF_WLAN = 4
} snet_kind;

typedef struct {
    char id[SNET_ID_LEN];
    snet_kind kind;
    char label[SNET_LABEL_LEN];
    bool fail_closed;

    /* VPN & WLAN fields */
    char vpn_service[SNET_LABEL_LEN];
    char iface[SNET_IFACE_LEN];
    char gateway[48];

    /* Thunderbolt fields */
    char peer_addr[SNET_ADDR_LEN];
    unsigned mtu_hint; /* 0 = unset, else 1280..65535 */

    /* Tor fields */
    char socks_host[48];
    uint16_t socks_port;
    bool allow_local_exception;
} snet_profile;

typedef struct {
    char session_id[SNET_ID_LEN];
    char window_id[SNET_ID_LEN];
    char profile_id[SNET_ID_LEN];
} snet_assignment;

typedef struct {
    snet_profile profiles[SNET_MAX_PROFILES];
    size_t profile_count;
    snet_assignment sessions[SNET_MAX_SESSIONS];
    size_t session_count;
} snet_store;

typedef struct {
    char name[SNET_LABEL_LEN];
    char vpn_type[32];
    char iface[SNET_IFACE_LEN];
    char source[24]; /* "networkmanager" or "kernel-interface" */
    bool connected;
} disc_vpn;

typedef struct {
    char iface[SNET_IFACE_LEN];
    bool up;
    unsigned mtu;
    char operstate[24];
} disc_tb;

typedef struct {
    char iface[SNET_IFACE_LEN];
    bool up;
    unsigned mtu;
    char operstate[24];
    char role[16];
} disc_wlan;

typedef struct {
    char host[48];
    uint16_t port;
    bool reachable;
    bool rfc1929_supported;
    char reason[48];
} disc_tor;

typedef struct {
    disc_vpn vpns[SNET_MAX_DISCOVERED];
    size_t vpn_count;
    disc_tb tbs[SNET_MAX_DISCOVERED];
    size_t tb_count;
    disc_wlan wlans[SNET_MAX_DISCOVERED];
    size_t wlan_count;
    disc_tor tors[8];
    size_t tor_count;
    bool nm_available;
} snet_discovery;

typedef struct {
    const char *availability; /* "connected" | "disconnected" | "unavailable" */
    char reason[64];
    bool admitted;
    const char *isolation_mechanism;
    const char *dns_mode;
    bool rfc1929_supported;
    char socks_endpoint[80];
    char rfc1929_user[32];
    char rfc1929_pass[32];
    char rfc1929_user_hash[20];
} snet_eval;

/* ---- Bounded helpers & validators ---- */

static bool copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || !src || cap == 0U) return false;
    size_t len = strnlen(src, cap);
    if (len >= cap) return false;
    memcpy(dst, src, len + 1U);
    return true;
}

static void copy_trunc(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strnlen(src, cap - 1U);
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static const char *kind_name(snet_kind k) {
    switch (k) {
    case PROF_DIRECT: return "direct";
    case PROF_VPN: return "vpn";
    case PROF_THUNDERBOLT: return "thunderbolt";
    case PROF_TOR: return "tor";
    case PROF_WLAN: return "wlan";
    default: return "direct";
    }
}

static bool parse_kind(const char *s, snet_kind *out) {
    if (!s || !out) return false;
    if (strcmp(s, "direct") == 0) { *out = PROF_DIRECT; return true; }
    if (strcmp(s, "vpn") == 0) { *out = PROF_VPN; return true; }
    if (strcmp(s, "thunderbolt") == 0) { *out = PROF_THUNDERBOLT; return true; }
    if (strcmp(s, "tor") == 0) { *out = PROF_TOR; return true; }
    if (strcmp(s, "wlan") == 0) { *out = PROF_WLAN; return true; }
    return false;
}

static bool valid_slug(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, SNET_ID_LEN);
    if (len == 0U || len >= SNET_ID_LEN) return false;
    unsigned char c0 = (unsigned char)s[0];
    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z') || (c0 >= '0' && c0 <= '9')))
        return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
        if (c == '.' && i > 0U && s[i - 1U] == '.') return false;
    }
    return true;
}

static bool valid_label(const char *s, bool allow_empty) {
    if (!s) return false;
    size_t len = strnlen(s, SNET_LABEL_LEN);
    if ((!allow_empty && len == 0U) || len >= SNET_LABEL_LEN) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20U || c == 0x7FU) return false;
    }
    return true;
}

static bool valid_iface_chars(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, SNET_IFACE_LEN);
    if (len == 0U || len >= SNET_IFACE_LEN) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

static bool is_vpn_iface_name(const char *s) {
    if (!valid_iface_chars(s)) return false;
    return strncmp(s, "wg", 2) == 0 ||
           strncmp(s, "tun", 3) == 0 ||
           strncmp(s, "tap", 3) == 0 ||
           strncmp(s, "tailscale", 9) == 0 ||
           strncmp(s, "ppp", 3) == 0;
}

static bool is_tb_iface_name(const char *s) {
    if (!valid_iface_chars(s)) return false;
    return strncmp(s, "thunderbolt", 11) == 0 ||
           strncmp(s, "tb", 2) == 0 ||
           strncmp(s, "bridge", 6) == 0;
}

static bool is_wlan_iface_name(const char *s) {
    if (!valid_iface_chars(s)) return false;
    return strncmp(s, "wl", 2) == 0;
}

static bool valid_ipv4_gateway(const char *addr) {
    if (!addr || !*addr) return true;
    if (strnlen(addr, 48U) >= 48U) return false;
    struct in_addr v4;
    return inet_pton(AF_INET, addr, &v4) == 1 && v4.s_addr != 0;
}

static bool valid_tb_peer_addr(const char *addr) {
    if (!addr || !*addr) return true; /* optional */
    if (strnlen(addr, SNET_ADDR_LEN) >= SNET_ADDR_LEN) return false;

    /* Case 1: IPv4 link-local 169.254.0.0/16 */
    struct in_addr v4;
    if (inet_pton(AF_INET, addr, &v4) == 1) {
        const uint8_t *b = (const uint8_t *)&v4.s_addr;
        return b[0] == 169U && b[1] == 254U;
    }

    /* Case 2: IPv6 link-local fe80::/10 with MANDATORY explicit zone ID (%iface) */
    const char *pct = strchr(addr, '%');
    if (!pct || pct == addr || pct[1] == '\0') return false;
    if (!valid_iface_chars(pct + 1)) return false;

    char ip_part[64];
    size_t ip_len = (size_t)(pct - addr);
    if (ip_len >= sizeof(ip_part)) return false;
    memcpy(ip_part, addr, ip_len);
    ip_part[ip_len] = '\0';

    struct in6_addr v6;
    if (inet_pton(AF_INET6, ip_part, &v6) != 1) return false;
    return v6.s6_addr[0] == 0xFEU && (v6.s6_addr[1] & 0xC0U) == 0x80U;
}

static bool valid_tor_host(const char *h) {
    if (!h) return false;
    return strcmp(h, "127.0.0.1") == 0 || strcmp(h, "::1") == 0;
}

static bool parse_u64_strict(const char *s, uint64_t *out) {
    if (!s || !*s || s[0] == '-' || s[0] == '+' || !out) return false;
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno != 0 || !end || *end != '\0') return false;
    *out = (uint64_t)v;
    return true;
}

static bool sha256_hex(const char *input, char out[65]) {
    unsigned char digest[32];
    unsigned int dlen = 0U;
    if (EVP_Digest(input, strlen(input), digest, &dlen, EVP_sha256(), NULL) != 1 || dlen != 32U)
        return false;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0U; i < 32U; ++i) {
        out[i * 2U] = hex[(digest[i] >> 4) & 0x0FU];
        out[i * 2U + 1U] = hex[digest[i] & 0x0FU];
    }
    out[64] = '\0';
    return true;
}

static void derive_rfc1929_creds(const char *session_id, const char *profile_id,
                                 char user_out[32], char pass_out[32], char hash_out[20]) {
    char seed_u[256], seed_p[256], hex_u[65], hex_p[65];
    snprintf(seed_u, sizeof(seed_u), "synapse-tor-user|%s|%s", session_id, profile_id);
    snprintf(seed_p, sizeof(seed_p), "synapse-tor-pass|%s|%s", session_id, profile_id);
    if (!sha256_hex(seed_u, hex_u)) memcpy(hex_u, "000000000000", 13U);
    if (!sha256_hex(seed_p, hex_p)) memcpy(hex_p, "0000000000000000", 17U);
    snprintf(user_out, 32U, "syn-%.12s", hex_u);
    snprintf(pass_out, 32U, "%.16s", hex_p);
    snprintf(hash_out, 20U, "rfc1929-%.10s", hex_u);
}

/* ---- Private atomic 0600 store ---- */

static int resolve_store_dir(char *out, size_t cap) {
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *test_dir = getenv("SYNAPSE_SETTINGS_SESSION_NET_STATE_DIR");
    if (test_dir && test_dir[0] == '/') {
        return copy_str(out, cap, test_dir) ? 0 : -1;
    }
#endif
    const char *xdg = getenv("XDG_STATE_HOME");
    if (xdg && xdg[0] == '/') {
        int n = snprintf(out, cap, "%s/synapse-settings", xdg);
        return (n > 0 && (size_t)n < cap) ? 0 : -1;
    }
    const char *home = getenv("HOME");
    if (home && home[0] == '/') {
        int n = snprintf(out, cap, "%s/.local/state/synapse-settings", home);
        return (n > 0 && (size_t)n < cap) ? 0 : -1;
    }
    return -1;
}

static int ensure_dir_0700(const char *dir) {
    char tmp[PATH_MAX];
    if (!copy_str(tmp, sizeof(tmp), dir)) return -1;
    size_t len = strlen(tmp);
    while (len > 1U && tmp[len - 1U] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return -1;
    (void)chmod(tmp, 0700);
    return 0;
}

static void store_init_default(snet_store *st) {
    memset(st, 0, sizeof(*st));
    snet_profile *d = &st->profiles[st->profile_count++];
    copy_str(d->id, sizeof(d->id), "direct");
    d->kind = PROF_DIRECT;
    copy_str(d->label, sizeof(d->label), "Direct Host Connection");
    d->fail_closed = true;
}

static int store_load(snet_store *st) {
    store_init_default(st);
    char dir[PATH_MAX], path[PATH_MAX];
    if (resolve_store_dir(dir, sizeof(dir)) != 0) return -1;
    int n = snprintf(path, sizeof(path), "%s/session-network.json", dir);
    if (n <= 0 || (size_t)n >= sizeof(path)) return -1;

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return (errno == ENOENT) ? 0 : -1;

    struct stat info;
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0 ||
        (uint64_t)info.st_size > SNET_MAX_FILE_BYTES) {
        close(fd);
        return -1;
    }
    size_t sz = (size_t)info.st_size;
    char *raw = malloc(sz + 1U);
    if (!raw) {
        close(fd);
        return -1;
    }
    size_t got = 0U;
    while (got < sz) {
        ssize_t r = read(fd, raw + got, sz - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(raw);
            close(fd);
            return -1;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    raw[got] = '\0';

    struct json_tokener *tok = json_tokener_new();
    json_object *doc = tok ? json_tokener_parse_ex(tok, raw, (int)got) : NULL;
    enum json_tokener_error jerr = tok ? json_tokener_get_error(tok) : json_tokener_error_parse_null;
    if (tok) json_tokener_free(tok);
    free(raw);

    if (!doc || jerr != json_tokener_success || !json_object_is_type(doc, json_type_object)) {
        if (doc) json_object_put(doc);
        return -1;
    }
    json_object *schema = NULL;
    if (!json_object_object_get_ex(doc, "schema", &schema) ||
        !json_object_is_type(schema, json_type_string) ||
        strcmp(json_object_get_string(schema), SNET_STORE_SCHEMA) != 0) {
        json_object_put(doc);
        return -1;
    }

    memset(st, 0, sizeof(*st));
    json_object *profs = NULL;
    if (json_object_object_get_ex(doc, "profiles", &profs) && json_object_is_type(profs, json_type_array)) {
        size_t cnt = json_object_array_length(profs);
        for (size_t i = 0U; i < cnt && st->profile_count < SNET_MAX_PROFILES; ++i) {
            json_object *p = json_object_array_get_idx(profs, i);
            if (!p || !json_object_is_type(p, json_type_object)) continue;
            json_object *o = NULL;
            snet_profile item;
            memset(&item, 0, sizeof(item));
            item.fail_closed = true;
            if (!json_object_object_get_ex(p, "id", &o) || !json_object_is_type(o, json_type_string) ||
                !valid_slug(json_object_get_string(o)) ||
                !copy_str(item.id, sizeof(item.id), json_object_get_string(o)))
                continue;
            if (!json_object_object_get_ex(p, "kind", &o) || !json_object_is_type(o, json_type_string) ||
                !parse_kind(json_object_get_string(o), &item.kind))
                continue;
            if (json_object_object_get_ex(p, "label", &o) && json_object_is_type(o, json_type_string))
                copy_trunc(item.label, sizeof(item.label), json_object_get_string(o));
            if (json_object_object_get_ex(p, "failClosed", &o) && json_object_is_type(o, json_type_boolean))
                item.fail_closed = json_object_get_boolean(o) != 0;
            if (json_object_object_get_ex(p, "vpnService", &o) && json_object_is_type(o, json_type_string))
                copy_trunc(item.vpn_service, sizeof(item.vpn_service), json_object_get_string(o));
            if (json_object_object_get_ex(p, "interface", &o) && json_object_is_type(o, json_type_string))
                copy_trunc(item.iface, sizeof(item.iface), json_object_get_string(o));
            if (json_object_object_get_ex(p, "gateway", &o) && json_object_is_type(o, json_type_string))
                copy_trunc(item.gateway, sizeof(item.gateway), json_object_get_string(o));
            if (json_object_object_get_ex(p, "peerAddress", &o) && json_object_is_type(o, json_type_string))
                copy_trunc(item.peer_addr, sizeof(item.peer_addr), json_object_get_string(o));
            if (json_object_object_get_ex(p, "mtuHint", &o) && json_object_is_type(o, json_type_int)) {
                int m = json_object_get_int(o);
                if (m >= 1280 && m <= 65535) item.mtu_hint = (unsigned)m;
            }
            if (json_object_object_get_ex(p, "socksHost", &o) && json_object_is_type(o, json_type_string))
                copy_trunc(item.socks_host, sizeof(item.socks_host), json_object_get_string(o));
            if (json_object_object_get_ex(p, "socksPort", &o) && json_object_is_type(o, json_type_int)) {
                int pt = json_object_get_int(o);
                if (pt >= 1 && pt <= 65535) item.socks_port = (uint16_t)pt;
            }
            if (json_object_object_get_ex(p, "allowLocalException", &o) &&
                json_object_is_type(o, json_type_boolean))
                item.allow_local_exception = json_object_get_boolean(o) != 0;
            st->profiles[st->profile_count++] = item;
        }
    }

    json_object *sess = NULL;
    if (json_object_object_get_ex(doc, "sessions", &sess) && json_object_is_type(sess, json_type_array)) {
        size_t cnt = json_object_array_length(sess);
        for (size_t i = 0U; i < cnt && st->session_count < SNET_MAX_SESSIONS; ++i) {
            json_object *s = json_object_array_get_idx(sess, i);
            if (!s || !json_object_is_type(s, json_type_object)) continue;
            json_object *sid = NULL, *wid = NULL, *pid = NULL;
            if (!json_object_object_get_ex(s, "sessionId", &sid) || !json_object_is_type(sid, json_type_string) ||
                !valid_slug(json_object_get_string(sid)) ||
                !json_object_object_get_ex(s, "profileId", &pid) || !json_object_is_type(pid, json_type_string) ||
                !valid_slug(json_object_get_string(pid)))
                continue;
            snet_assignment a;
            memset(&a, 0, sizeof(a));
            copy_str(a.session_id, sizeof(a.session_id), json_object_get_string(sid));
            copy_str(a.profile_id, sizeof(a.profile_id), json_object_get_string(pid));
            if (json_object_object_get_ex(s, "windowId", &wid) && json_object_is_type(wid, json_type_string))
                copy_trunc(a.window_id, sizeof(a.window_id), json_object_get_string(wid));
            st->sessions[st->session_count++] = a;
        }
    }

    json_object_put(doc);
    if (st->profile_count == 0U) store_init_default(st);
    return 0;
}

static int store_save(const snet_store *st) {
    char dir[PATH_MAX], path[PATH_MAX], tmp[PATH_MAX];
    if (resolve_store_dir(dir, sizeof(dir)) != 0 || ensure_dir_0700(dir) != 0) return -1;
    int n1 = snprintf(path, sizeof(path), "%s/session-network.json", dir);
    int n2 = snprintf(tmp, sizeof(tmp), "%s/session-network.json.tmp.%ld", dir, (long)getpid());
    if (n1 <= 0 || (size_t)n1 >= sizeof(path) || n2 <= 0 || (size_t)n2 >= sizeof(tmp)) return -1;

    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(SNET_STORE_SCHEMA));
    json_object *profs = json_object_new_array();
    for (size_t i = 0U; i < st->profile_count; ++i) {
        const snet_profile *p = &st->profiles[i];
        json_object *o = json_object_new_object();
        json_object_object_add(o, "id", json_object_new_string(p->id));
        json_object_object_add(o, "kind", json_object_new_string(kind_name(p->kind)));
        json_object_object_add(o, "label", json_object_new_string(p->label));
        json_object_object_add(o, "failClosed", json_object_new_boolean(p->fail_closed));
        if (p->vpn_service[0]) json_object_object_add(o, "vpnService", json_object_new_string(p->vpn_service));
        if (p->iface[0]) json_object_object_add(o, "interface", json_object_new_string(p->iface));
        if (p->gateway[0]) json_object_object_add(o, "gateway", json_object_new_string(p->gateway));
        if (p->peer_addr[0]) json_object_object_add(o, "peerAddress", json_object_new_string(p->peer_addr));
        if (p->mtu_hint > 0U) json_object_object_add(o, "mtuHint", json_object_new_int((int)p->mtu_hint));
        if (p->socks_host[0]) json_object_object_add(o, "socksHost", json_object_new_string(p->socks_host));
        if (p->socks_port > 0U) json_object_object_add(o, "socksPort", json_object_new_int((int)p->socks_port));
        if (p->kind == PROF_TOR)
            json_object_object_add(o, "allowLocalException", json_object_new_boolean(p->allow_local_exception));
        json_object_array_add(profs, o);
    }
    json_object_object_add(root, "profiles", profs);

    json_object *sess = json_object_new_array();
    for (size_t i = 0U; i < st->session_count; ++i) {
        const snet_assignment *a = &st->sessions[i];
        json_object *o = json_object_new_object();
        json_object_object_add(o, "sessionId", json_object_new_string(a->session_id));
        json_object_object_add(o, "windowId", json_object_new_string(a->window_id));
        json_object_object_add(o, "profileId", json_object_new_string(a->profile_id));
        json_object_array_add(sess, o);
    }
    json_object_object_add(root, "sessions", sess);

    const char *txt = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (!txt) {
        json_object_put(root);
        return -1;
    }

    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        json_object_put(root);
        return -1;
    }
    size_t len = strlen(txt), off = 0U;
    while (off < len) {
        ssize_t w = write(fd, txt + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp);
            json_object_put(root);
            return -1;
        }
        off += (size_t)w;
    }
    json_object_put(root);
    if (fsync(fd) != 0 || close(fd) != 0 || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static const snet_profile *find_profile(const snet_store *st, const char *id) {
    if (!st || !id) return NULL;
    for (size_t i = 0U; i < st->profile_count; ++i) {
        if (strcmp(st->profiles[i].id, id) == 0) return &st->profiles[i];
    }
    return NULL;
}

static const snet_assignment *find_session(const snet_store *st, const char *sid) {
    if (!st || !sid) return NULL;
    for (size_t i = 0U; i < st->session_count; ++i) {
        if (strcmp(st->sessions[i].session_id, sid) == 0) return &st->sessions[i];
    }
    return NULL;
}

/* ---- Read-only host discovery: sysfs interfaces, NM VPNs, Tor SOCKS5 probe ---- */

static bool read_small_sysfs(const char *path, char *out, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    ssize_t n = read(fd, out, cap - 1U);
    close(fd);
    if (n <= 0) return false;
    out[n] = '\0';
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' '))
        out[--n] = '\0';
    return true;
}

static void discover_sysfs_interfaces(snet_discovery *d) {
    const char *sys_net = "/sys/class/net";
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *test_sys = getenv("SYNAPSE_SETTINGS_TEST_SYS_NET");
    if (test_sys && test_sys[0] == '/') sys_net = test_sys;
#endif
    DIR *dir = opendir(sys_net);
    if (!dir) return;

    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        const char *name = ent->d_name;
        if (name[0] == '.' || !valid_iface_chars(name)) continue;

        bool is_vpn = is_vpn_iface_name(name);
        bool is_tb = is_tb_iface_name(name);
        bool is_wlan = is_wlan_iface_name(name);
        if (!is_vpn && !is_tb && !is_wlan) continue;

        char p_state[PATH_MAX], p_mtu[PATH_MAX], p_flags[PATH_MAX];
        char oper[24] = "down", mtu_s[24] = "0", flags_s[24] = "0";
        if (snprintf(p_state, sizeof(p_state), "%s/%s/operstate", sys_net, name) < (int)sizeof(p_state))
            (void)read_small_sysfs(p_state, oper, sizeof(oper));
        if (snprintf(p_mtu, sizeof(p_mtu), "%s/%s/mtu", sys_net, name) < (int)sizeof(p_mtu))
            (void)read_small_sysfs(p_mtu, mtu_s, sizeof(mtu_s));
        if (snprintf(p_flags, sizeof(p_flags), "%s/%s/flags", sys_net, name) < (int)sizeof(p_flags))
            (void)read_small_sysfs(p_flags, flags_s, sizeof(flags_s));

        unsigned long flags = strtoul(flags_s, NULL, 0);
        bool is_up = (strcmp(oper, "up") == 0) ||
                     (strcmp(oper, "unknown") == 0 && (flags & 0x1UL) != 0UL);
        unsigned mtu = (unsigned)strtoul(mtu_s, NULL, 10);

        if (is_vpn && d->vpn_count < SNET_MAX_DISCOVERED) {
            disc_vpn *v = &d->vpns[d->vpn_count++];
            memset(v, 0, sizeof(*v));
            copy_trunc(v->name, sizeof(v->name), name);
            copy_trunc(v->iface, sizeof(v->iface), name);
            copy_trunc(v->source, sizeof(v->source), "kernel-interface");
            if (strncmp(name, "wg", 2) == 0) copy_trunc(v->vpn_type, sizeof(v->vpn_type), "wireguard");
            else if (strncmp(name, "tailscale", 9) == 0) copy_trunc(v->vpn_type, sizeof(v->vpn_type), "tailscale");
            else if (strncmp(name, "ppp", 3) == 0) copy_trunc(v->vpn_type, sizeof(v->vpn_type), "ppp");
            else copy_trunc(v->vpn_type, sizeof(v->vpn_type), "tun-vpn");
            v->connected = is_up;
        }
        if (is_tb && d->tb_count < SNET_MAX_DISCOVERED) {
            disc_tb *tb = &d->tbs[d->tb_count++];
            memset(tb, 0, sizeof(*tb));
            copy_trunc(tb->iface, sizeof(tb->iface), name);
            copy_trunc(tb->operstate, sizeof(tb->operstate), oper);
            tb->up = is_up;
            tb->mtu = mtu;
        }
        if (is_wlan && d->wlan_count < SNET_MAX_DISCOVERED) {
            disc_wlan *wl = &d->wlans[d->wlan_count++];
            memset(wl, 0, sizeof(*wl));
            copy_trunc(wl->iface, sizeof(wl->iface), name);
            copy_trunc(wl->operstate, sizeof(wl->operstate), oper);
            copy_trunc(wl->role, sizeof(wl->role),
                       strcmp(name, "wlan0") == 0 ? "primary" : "secondary");
            wl->up = is_up;
            wl->mtu = mtu;
        }
    }
    closedir(dir);

    /* Ensure deterministic ordering: primary wlan0 before secondary wlan1/wlx* */
    for (size_t i = 0U; i < d->wlan_count; ++i) {
        for (size_t k = i + 1U; k < d->wlan_count; ++k) {
            if (strcmp(d->wlans[k].iface, d->wlans[i].iface) < 0) {
                disc_wlan tmp = d->wlans[i];
                d->wlans[i] = d->wlans[k];
                d->wlans[k] = tmp;
            }
        }
        copy_trunc(d->wlans[i].role, sizeof(d->wlans[i].role),
                   i == 0U ? "primary" : "secondary");
    }
}

static int snet_call_no_autostart(sd_bus *bus, const char *dest, const char *path,
                                  const char *iface, const char *member,
                                  sd_bus_message **reply, const char *types, ...) {
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(bus, &m, dest, path, iface, member);
    if (r < 0) return r;
    (void)sd_bus_message_set_auto_start(m, 0);
    (void)sd_bus_message_set_allow_interactive_authorization(m, 0);
    if (types && *types) {
        va_list ap;
        va_start(ap, types);
        r = sd_bus_message_appendv(m, types, ap);
        va_end(ap);
        if (r < 0) {
            sd_bus_message_unref(m);
            return r;
        }
    }
    r = sd_bus_call(bus, m, SNET_CALL_TIMEOUT_USEC, NULL, reply);
    sd_bus_message_unref(m);
    return r;
}

static void discover_nm_vpns(snet_discovery *d) {
    sd_bus *bus = NULL;
    int r = -1;
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *use_sess = getenv("SYNAPSE_SETTINGS_TEST_DBUS_SESSION");
    if (use_sess && strcmp(use_sess, "1") == 0) r = sd_bus_open_user(&bus);
    else r = sd_bus_open_system(&bus);
#else
    r = sd_bus_open_system(&bus);
#endif
    if (r < 0 || !bus) return;

    sd_bus_message *own = NULL;
    char owner[128] = "";
    if (snet_call_no_autostart(bus, DBUS_SERVICE, DBUS_PATH, DBUS_SERVICE,
                               "GetNameOwner", &own, "s", NM_SERVICE) < 0 || !own) {
        sd_bus_unref(bus);
        return;
    }
    const char *ostr = NULL;
    if (sd_bus_message_read(own, "s", &ostr) < 0 || !ostr || !*ostr) {
        sd_bus_message_unref(own);
        sd_bus_unref(bus);
        return;
    }
    copy_trunc(owner, sizeof(owner), ostr);
    sd_bus_message_unref(own);
    d->nm_available = true;

    /* Collect active connection setting paths */
    char active_paths[64][256];
    size_t active_count = 0U;
    sd_bus_message *ac = NULL;
    if (snet_call_no_autostart(bus, owner, NM_PATH, DBUS_PROPS, "Get", &ac,
                               "ss", NM_IFACE, "ActiveConnections") >= 0 && ac) {
        if (sd_bus_message_enter_container(ac, 'v', "ao") >= 0 &&
            sd_bus_message_enter_container(ac, 'a', "o") >= 0) {
            const char *apath = NULL;
            while (active_count < 64U && sd_bus_message_read(ac, "o", &apath) > 0) {
                sd_bus_message *cp = NULL;
                if (snet_call_no_autostart(bus, owner, apath, DBUS_PROPS, "Get", &cp,
                                           "ss", NM_ACTIVE_IFACE, "Connection") >= 0 && cp) {
                    const char *cpath = NULL;
                    if (sd_bus_message_enter_container(cp, 'v', "o") >= 0 &&
                        sd_bus_message_read(cp, "o", &cpath) > 0 && cpath) {
                        copy_trunc(active_paths[active_count++], 256U, cpath);
                    }
                    sd_bus_message_unref(cp);
                }
            }
        }
        sd_bus_message_unref(ac);
    }

    /* Enumerate saved NM connections and filter VPN / WireGuard / TUN */
    sd_bus_message *lc = NULL;
    if (snet_call_no_autostart(bus, owner, NM_SETTINGS_PATH, NM_SETTINGS_IFACE,
                               "ListConnections", &lc, "") >= 0 && lc) {
        if (sd_bus_message_enter_container(lc, 'a', "o") >= 0) {
            const char *cpath = NULL;
            while (d->vpn_count < SNET_MAX_DISCOVERED && sd_bus_message_read(lc, "o", &cpath) > 0) {
                sd_bus_message *gs = NULL;
                if (snet_call_no_autostart(bus, owner, cpath, NM_CONN_IFACE,
                                           "GetSettings", &gs, "") < 0 || !gs)
                    continue;
                char cname[SNET_LABEL_LEN] = "";
                char ctype[32] = "";
                char ciface[SNET_IFACE_LEN] = "";
                if (sd_bus_message_enter_container(gs, 'a', "{sa{sv}}") >= 0) {
                    while (sd_bus_message_enter_container(gs, 'e', "sa{sv}") > 0) {
                        const char *sec = NULL;
                        if (sd_bus_message_read(gs, "s", &sec) > 0 && sec &&
                            strcmp(sec, "connection") == 0) {
                            if (sd_bus_message_enter_container(gs, 'a', "{sv}") >= 0) {
                                while (sd_bus_message_enter_container(gs, 'e', "sv") > 0) {
                                    const char *k = NULL;
                                    if (sd_bus_message_read(gs, "s", &k) > 0 && k) {
                                        if (strcmp(k, "id") == 0) {
                                            const char *val = NULL;
                                            if (sd_bus_message_enter_container(gs, 'v', "s") >= 0 &&
                                                sd_bus_message_read(gs, "s", &val) > 0 && val)
                                                copy_trunc(cname, sizeof(cname), val);
                                            (void)sd_bus_message_exit_container(gs);
                                        } else if (strcmp(k, "type") == 0) {
                                            const char *val = NULL;
                                            if (sd_bus_message_enter_container(gs, 'v', "s") >= 0 &&
                                                sd_bus_message_read(gs, "s", &val) > 0 && val)
                                                copy_trunc(ctype, sizeof(ctype), val);
                                            (void)sd_bus_message_exit_container(gs);
                                        } else if (strcmp(k, "interface-name") == 0) {
                                            const char *val = NULL;
                                            if (sd_bus_message_enter_container(gs, 'v', "s") >= 0 &&
                                                sd_bus_message_read(gs, "s", &val) > 0 && val)
                                                copy_trunc(ciface, sizeof(ciface), val);
                                            (void)sd_bus_message_exit_container(gs);
                                        } else {
                                            (void)sd_bus_message_skip(gs, "v");
                                        }
                                    }
                                    (void)sd_bus_message_exit_container(gs);
                                }
                                (void)sd_bus_message_exit_container(gs);
                            }
                        } else {
                            (void)sd_bus_message_skip(gs, "a{sv}");
                        }
                        (void)sd_bus_message_exit_container(gs);
                    }
                }
                sd_bus_message_unref(gs);

                if (strcmp(ctype, "vpn") == 0 || strcmp(ctype, "wireguard") == 0 ||
                    strcmp(ctype, "tun") == 0) {
                    bool is_active = false;
                    for (size_t k = 0U; k < active_count; ++k) {
                        if (strcmp(active_paths[k], cpath) == 0) {
                            is_active = true;
                            break;
                        }
                    }
                    disc_vpn *v = &d->vpns[d->vpn_count++];
                    memset(v, 0, sizeof(*v));
                    copy_trunc(v->name, sizeof(v->name), cname[0] ? cname : cpath);
                    copy_trunc(v->vpn_type, sizeof(v->vpn_type), ctype);
                    copy_trunc(v->iface, sizeof(v->iface), ciface);
                    copy_trunc(v->source, sizeof(v->source), "networkmanager");
                    v->connected = is_active;
                }
            }
        }
        sd_bus_message_unref(lc);
    }

    sd_bus_unref(bus);
}

/* Real read-only RFC 1928/1929 SOCKS5 probe against a loopback endpoint. */
static void probe_tor_endpoint(const char *host, uint16_t port, disc_tor *out) {
    memset(out, 0, sizeof(*out));
    copy_trunc(out->host, sizeof(out->host), host);
    out->port = port;
    copy_trunc(out->reason, sizeof(out->reason), "tor-proxy-unreachable");

    if (!valid_tor_host(host) || port == 0U) return;

    union {
        struct sockaddr_in v4;
        struct sockaddr_in6 v6;
    } addr;
    memset(&addr, 0, sizeof(addr));
    int family = AF_INET;
    socklen_t alen = 0;
    if (inet_pton(AF_INET, host, &addr.v4.sin_addr) == 1) {
        addr.v4.sin_family = AF_INET;
        addr.v4.sin_port = htons(port);
        family = AF_INET;
        alen = sizeof(addr.v4);
    } else if (inet_pton(AF_INET6, host, &addr.v6.sin6_addr) == 1) {
        addr.v6.sin6_family = AF_INET6;
        addr.v6.sin6_port = htons(port);
        family = AF_INET6;
        alen = sizeof(addr.v6);
    } else {
        return;
    }

    int fd = socket(family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return;

    int rc = connect(fd, (struct sockaddr *)&addr, alen);
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return;
    }
    if (rc < 0) {
        struct pollfd pfd = {.fd = fd, .events = POLLOUT};
        if (poll(&pfd, 1, SNET_PROBE_TIMEOUT_MS) <= 0) {
            close(fd);
            return;
        }
        int err = 0;
        socklen_t elen = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0) {
            close(fd);
            return;
        }
    }

    /* Send SOCKS5 greeting offering No-Auth (0x00) and RFC 1929 Username/Password (0x02) */
    const uint8_t greeting[4] = {0x05U, 0x02U, 0x00U, 0x02U};
    if (send(fd, greeting, sizeof(greeting), MSG_NOSIGNAL) != (ssize_t)sizeof(greeting)) {
        close(fd);
        copy_trunc(out->reason, sizeof(out->reason), "tor-socks5-handshake-failed");
        return;
    }

    struct pollfd rpfd = {.fd = fd, .events = POLLIN};
    if (poll(&rpfd, 1, SNET_PROBE_TIMEOUT_MS) <= 0) {
        close(fd);
        copy_trunc(out->reason, sizeof(out->reason), "tor-socks5-timeout");
        return;
    }

    uint8_t resp[2] = {0, 0};
    ssize_t got = recv(fd, resp, sizeof(resp), 0);
    close(fd);
    if (got != 2 || resp[0] != 0x05U || (resp[1] != 0x02U && resp[1] != 0x00U)) {
        copy_trunc(out->reason, sizeof(out->reason), "tor-socks5-handshake-failed");
        return;
    }

    out->reachable = true;
    out->rfc1929_supported = (resp[1] == 0x02U);
    copy_trunc(out->reason, sizeof(out->reason), "ok");
}

static void run_discovery(snet_discovery *d, const snet_store *st) {
    memset(d, 0, sizeof(*d));
    discover_nm_vpns(d);
    discover_sysfs_interfaces(d);

    /* Probe standard Tor endpoints plus any configured Tor profile endpoints */
    uint16_t default_ports[2] = {9050U, 9150U};
    for (size_t i = 0U; i < 2U && d->tor_count < 8U; ++i) {
        probe_tor_endpoint("127.0.0.1", default_ports[i], &d->tors[d->tor_count++]);
    }
    if (st) {
        for (size_t i = 0U; i < st->profile_count && d->tor_count < 8U; ++i) {
            const snet_profile *p = &st->profiles[i];
            if (p->kind != PROF_TOR) continue;
            const char *h = p->socks_host[0] ? p->socks_host : "127.0.0.1";
            uint16_t pt = p->socks_port ? p->socks_port : 9050U;
            bool seen = false;
            for (size_t k = 0U; k < d->tor_count; ++k) {
                if (strcmp(d->tors[k].host, h) == 0 && d->tors[k].port == pt) {
                    seen = true;
                    break;
                }
            }
            if (!seen) probe_tor_endpoint(h, pt, &d->tors[d->tor_count++]);
        }
    }
}

/* ---- Live availability & isolation evaluation ---- */

static void evaluate_profile(const snet_profile *p, const snet_discovery *d,
                             const char *session_id, snet_eval *ev) {
    memset(ev, 0, sizeof(*ev));
    ev->availability = "unavailable";
    ev->isolation_mechanism = "direct-host";
    ev->dns_mode = "system";

    if (!p) {
        copy_trunc(ev->reason, sizeof(ev->reason), "profile-not-found");
        ev->admitted = false;
        return;
    }

    if (p->kind == PROF_DIRECT) {
        ev->availability = "connected";
        copy_trunc(ev->reason, sizeof(ev->reason), "ok");
        ev->admitted = true;
        ev->isolation_mechanism = "direct-host";
        ev->dns_mode = "system";
        return;
    }

    if (p->kind == PROF_VPN) {
        ev->isolation_mechanism = "interface-bind-guard";
        bool svc_ok = (p->vpn_service[0] == '\0');
        bool svc_found = false;
        bool if_ok = (p->iface[0] == '\0');
        bool if_found = false;

        for (size_t i = 0U; i < d->vpn_count; ++i) {
            const disc_vpn *v = &d->vpns[i];
            if (p->vpn_service[0] && strcasecmp(v->name, p->vpn_service) == 0) {
                svc_found = true;
                if (v->connected) svc_ok = true;
            }
            if (p->iface[0] && strcmp(v->iface, p->iface) == 0) {
                if_found = true;
                if (v->connected) if_ok = true;
            }
        }
        if (svc_ok && if_ok) {
            ev->availability = "connected";
            copy_trunc(ev->reason, sizeof(ev->reason), "ok");
            ev->admitted = true;
        } else if (p->iface[0] && !if_found) {
            ev->availability = "unavailable";
            copy_trunc(ev->reason, sizeof(ev->reason), "vpn-interface-missing");
            ev->admitted = !p->fail_closed;
        } else if (p->iface[0] && !if_ok) {
            ev->availability = "disconnected";
            copy_trunc(ev->reason, sizeof(ev->reason), "vpn-interface-down");
            ev->admitted = !p->fail_closed;
        } else if (p->vpn_service[0] && !svc_found) {
            ev->availability = "unavailable";
            copy_trunc(ev->reason, sizeof(ev->reason), "vpn-service-not-found");
            ev->admitted = !p->fail_closed;
        } else {
            ev->availability = "disconnected";
            copy_trunc(ev->reason, sizeof(ev->reason), "vpn-not-connected");
            ev->admitted = !p->fail_closed;
        }
        return;
    }

    if (p->kind == PROF_THUNDERBOLT) {
        ev->isolation_mechanism = "interface-bind-guard";
        bool found = false;
        bool up = false;
        for (size_t i = 0U; i < d->tb_count; ++i) {
            if (strcmp(d->tbs[i].iface, p->iface) == 0) {
                found = true;
                up = d->tbs[i].up;
                break;
            }
        }
        if (found && up) {
            ev->availability = "connected";
            copy_trunc(ev->reason, sizeof(ev->reason), "ok");
            ev->admitted = true;
        } else if (!found) {
            ev->availability = "unavailable";
            copy_trunc(ev->reason, sizeof(ev->reason), "thunderbolt-interface-missing");
            ev->admitted = !p->fail_closed;
        } else {
            ev->availability = "disconnected";
            copy_trunc(ev->reason, sizeof(ev->reason), "thunderbolt-link-down");
            ev->admitted = !p->fail_closed;
        }
        return;
    }

    if (p->kind == PROF_WLAN) {
        ev->isolation_mechanism = "interface-bind-guard";
        bool found = false;
        bool up = false;
        for (size_t i = 0U; i < d->wlan_count; ++i) {
            if (strcmp(d->wlans[i].iface, p->iface) == 0) {
                found = true;
                up = d->wlans[i].up;
                break;
            }
        }
        if (found && up) {
            ev->availability = "connected";
            copy_trunc(ev->reason, sizeof(ev->reason), "ok");
            ev->admitted = true;
        } else if (!found) {
            ev->availability = "unavailable";
            copy_trunc(ev->reason, sizeof(ev->reason), "wlan-interface-missing");
            ev->admitted = !p->fail_closed;
        } else {
            ev->availability = "disconnected";
            copy_trunc(ev->reason, sizeof(ev->reason), "wlan-interface-down");
            ev->admitted = !p->fail_closed;
        }
        return;
    }

    if (p->kind == PROF_TOR) {
        ev->isolation_mechanism = "process-socks5h-rfc1929";
        ev->dns_mode = "socks5h-remote-atyp03";
        const char *h = p->socks_host[0] ? p->socks_host : "127.0.0.1";
        uint16_t pt = p->socks_port ? p->socks_port : 9050U;
        if (strchr(h, ':') != NULL)
            snprintf(ev->socks_endpoint, sizeof(ev->socks_endpoint), "[%s]:%u", h, (unsigned)pt);
        else
            snprintf(ev->socks_endpoint, sizeof(ev->socks_endpoint), "%s:%u", h, (unsigned)pt);

        if (session_id && *session_id) {
            derive_rfc1929_creds(session_id, p->id, ev->rfc1929_user, ev->rfc1929_pass,
                                 ev->rfc1929_user_hash);
        }

        disc_tor probed;
        bool matched = false;
        for (size_t i = 0U; i < d->tor_count; ++i) {
            if (strcmp(d->tors[i].host, h) == 0 && d->tors[i].port == pt) {
                probed = d->tors[i];
                matched = true;
                break;
            }
        }
        if (!matched) probe_tor_endpoint(h, pt, &probed);

        ev->rfc1929_supported = probed.rfc1929_supported;
        if (probed.reachable) {
            ev->availability = "connected";
            copy_trunc(ev->reason, sizeof(ev->reason), "ok");
            ev->admitted = true;
        } else {
            ev->availability = "unavailable";
            copy_trunc(ev->reason, sizeof(ev->reason), probed.reason);
            ev->admitted = !p->fail_closed;
        }
    }
}

/* ---- Destination leak & .onion policy guard ---- */

static bool is_ipv4_local_or_private(const uint8_t b[4]) {
    if (b[0] == 127U) return true;                               /* 127.0.0.0/8 loopback */
    if (b[0] == 10U) return true;                                /* 10.0.0.0/8 RFC1918 */
    if (b[0] == 172U && b[1] >= 16U && b[1] <= 31U) return true; /* 172.16.0.0/12 RFC1918 */
    if (b[0] == 192U && b[1] == 168U) return true;               /* 192.168.0.0/16 RFC1918 */
    if (b[0] == 169U && b[1] == 254U) return true;               /* 169.254.0.0/16 link-local */
    if (b[0] == 0U) return true;                                 /* 0.0.0.0/8 */
    if (b[0] == 100U && (b[1] & 0xC0U) == 64U) return true;      /* 100.64.0.0/10 CGNAT */
    return false;
}

static bool has_suffix_ci(const char *s, const char *suffix) {
    size_t sl = strlen(s), xl = strlen(suffix);
    if (sl < xl) return false;
    return strcasecmp(s + sl - xl, suffix) == 0;
}

static bool is_onion_host(const char *norm) {
    return strcmp(norm, "onion") == 0 || has_suffix_ci(norm, ".onion");
}

static bool is_local_or_lan_host(const char *norm) {
    if (strcasecmp(norm, "localhost") == 0 ||
        strcasecmp(norm, "ip6-localhost") == 0 ||
        strcasecmp(norm, "ip6-loopback") == 0 ||
        has_suffix_ci(norm, ".localhost") ||
        has_suffix_ci(norm, ".local")) {
        return true;
    }

    struct in_addr v4;
    if (inet_pton(AF_INET, norm, &v4) == 1) {
        return is_ipv4_local_or_private((const uint8_t *)&v4.s_addr);
    }

    char ip6[128];
    copy_trunc(ip6, sizeof(ip6), norm);
    char *pct = strchr(ip6, '%');
    if (pct) *pct = '\0';

    struct in6_addr v6;
    if (inet_pton(AF_INET6, ip6, &v6) == 1) {
        /* ::1 or :: */
        bool all_zero = true;
        for (int i = 0; i < 15; ++i) {
            if (v6.s6_addr[i] != 0U) { all_zero = false; break; }
        }
        if (all_zero && (v6.s6_addr[15] == 0U || v6.s6_addr[15] == 1U)) return true;
        /* fe80::/10 link-local */
        if (v6.s6_addr[0] == 0xFEU && (v6.s6_addr[1] & 0xC0U) == 0x80U) return true;
        /* fc00::/7 ULA */
        if ((v6.s6_addr[0] & 0xFEU) == 0xFCU) return true;
        /* ::ffff:a.b.c.d IPv4-mapped IPv6 */
        static const uint8_t v4map[12] = {0,0,0,0,0,0,0,0,0,0,0xFF,0xFF};
        if (memcmp(v6.s6_addr, v4map, 12U) == 0) {
            return is_ipv4_local_or_private(&v6.s6_addr[12]);
        }
    }
    return false;
}

static bool normalize_host(const char *raw, char *out, size_t cap) {
    if (!raw || !*raw || cap < 8U) return false;
    size_t len = strnlen(raw, 256U);
    if (len == 0U || len >= 256U || len >= cap) return false;

    const char *start = raw;
    if (len >= 2U && start[0] == '[' && start[len - 1U] == ']') {
        start++;
        len -= 2U;
    }
    while (len > 0U && start[len - 1U] == '.') len--;
    if (len == 0U) return false;

    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)start[i];
        if (c <= 0x20U || c == 0x7FU || c == '/' || c == '\\' || c == '@') return false;
        out[i] = (char)tolower(c);
    }
    out[len] = '\0';
    return true;
}

/* ---- JSON builders ---- */

static json_object *planned_kernel_array(void) {
    json_object *arr = json_object_new_array();
    json_object_array_add(arr, json_object_new_string("ip-netns"));
    json_object_array_add(arr, json_object_new_string("cgroupv2-fwmark-policy-routing"));
    json_object_array_add(arr, json_object_new_string("nftables-egress-killswitch"));
    return arr;
}

static json_object *discovery_to_json(const snet_discovery *d) {
    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(SNET_SCHEMA));
    json_object_object_add(root, "operation", json_object_new_string("discover"));
    json_object_object_add(root, "status", json_object_new_string("ok"));
    json_object_object_add(root, "physicalProximityAuthenticates", json_object_new_boolean(false));
    json_object_object_add(root, "kernelEnforced", json_object_new_boolean(false));
    json_object_object_add(root, "plannedKernelMechanisms", planned_kernel_array());

    json_object *vpns = json_object_new_array();
    for (size_t i = 0U; i < d->vpn_count; ++i) {
        json_object *o = json_object_new_object();
        json_object_object_add(o, "name", json_object_new_string(d->vpns[i].name));
        json_object_object_add(o, "vpnType", json_object_new_string(d->vpns[i].vpn_type));
        json_object_object_add(o, "interface", json_object_new_string(d->vpns[i].iface));
        json_object_object_add(o, "source", json_object_new_string(d->vpns[i].source));
        json_object_object_add(o, "availability",
                               json_object_new_string(d->vpns[i].connected ? "connected" : "disconnected"));
        json_object_array_add(vpns, o);
    }
    json_object_object_add(root, "vpnServices", vpns);

    json_object *tbs = json_object_new_array();
    for (size_t i = 0U; i < d->tb_count; ++i) {
        json_object *o = json_object_new_object();
        json_object_object_add(o, "interface", json_object_new_string(d->tbs[i].iface));
        json_object_object_add(o, "operstate", json_object_new_string(d->tbs[i].operstate));
        json_object_object_add(o, "mtu", json_object_new_int((int)d->tbs[i].mtu));
        json_object_object_add(o, "availability",
                               json_object_new_string(d->tbs[i].up ? "connected" : "disconnected"));
        json_object_array_add(tbs, o);
    }
    json_object_object_add(root, "thunderboltInterfaces", tbs);

    json_object *wlans = json_object_new_array();
    for (size_t i = 0U; i < d->wlan_count; ++i) {
        json_object *o = json_object_new_object();
        json_object_object_add(o, "interface", json_object_new_string(d->wlans[i].iface));
        json_object_object_add(o, "operstate", json_object_new_string(d->wlans[i].operstate));
        json_object_object_add(o, "mtu", json_object_new_int((int)d->wlans[i].mtu));
        json_object_object_add(o, "role", json_object_new_string(d->wlans[i].role));
        json_object_object_add(o, "availability",
                               json_object_new_string(d->wlans[i].up ? "connected" : "disconnected"));
        json_object_array_add(wlans, o);
    }
    json_object_object_add(root, "wlanInterfaces", wlans);

    json_object *tors = json_object_new_array();
    for (size_t i = 0U; i < d->tor_count; ++i) {
        json_object *o = json_object_new_object();
        json_object_object_add(o, "host", json_object_new_string(d->tors[i].host));
        json_object_object_add(o, "port", json_object_new_int((int)d->tors[i].port));
        json_object_object_add(o, "availability",
                               json_object_new_string(d->tors[i].reachable ? "connected" : "unavailable"));
        json_object_object_add(o, "rfc1929Supported", json_object_new_boolean(d->tors[i].rfc1929_supported));
        json_object_object_add(o, "reason", json_object_new_string(d->tors[i].reason));
        json_object_array_add(tors, o);
    }
    json_object_object_add(root, "torEndpoints", tors);
    return root;
}

static json_object *status_to_json(const snet_store *st, const snet_discovery *d, const char *op) {
    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(SNET_SCHEMA));
    json_object_object_add(root, "operation", json_object_new_string(op));
    json_object_object_add(root, "status", json_object_new_string("ok"));
    json_object_object_add(root, "physicalProximityAuthenticates", json_object_new_boolean(false));
    json_object_object_add(root, "kernelEnforced", json_object_new_boolean(false));
    json_object_object_add(root, "plannedKernelMechanisms", planned_kernel_array());

    json_object *profs = json_object_new_array();
    for (size_t i = 0U; i < st->profile_count; ++i) {
        const snet_profile *p = &st->profiles[i];
        snet_eval ev;
        evaluate_profile(p, d, NULL, &ev);
        json_object *o = json_object_new_object();
        json_object_object_add(o, "id", json_object_new_string(p->id));
        json_object_object_add(o, "kind", json_object_new_string(kind_name(p->kind)));
        json_object_object_add(o, "label", json_object_new_string(p->label));
        json_object_object_add(o, "failClosed", json_object_new_boolean(p->fail_closed));
        json_object_object_add(o, "availability", json_object_new_string(ev.availability));
        json_object_object_add(o, "reason", json_object_new_string(ev.reason));
        json_object_object_add(o, "isolationMechanism", json_object_new_string(ev.isolation_mechanism));
        if (p->vpn_service[0]) json_object_object_add(o, "vpnService", json_object_new_string(p->vpn_service));
        if (p->iface[0]) json_object_object_add(o, "interface", json_object_new_string(p->iface));
        if (p->gateway[0]) json_object_object_add(o, "gateway", json_object_new_string(p->gateway));
        if (p->peer_addr[0]) json_object_object_add(o, "peerAddress", json_object_new_string(p->peer_addr));
        if (p->mtu_hint > 0U) json_object_object_add(o, "mtuHint", json_object_new_int((int)p->mtu_hint));
        if (p->kind == PROF_TOR) {
            json_object_object_add(o, "socksEndpoint", json_object_new_string(ev.socks_endpoint));
            json_object_object_add(o, "remoteDnsRequired", json_object_new_boolean(true));
            json_object_object_add(o, "isolateSocksAuth", json_object_new_boolean(true));
            json_object_object_add(o, "allowOnion", json_object_new_boolean(true));
            json_object_object_add(o, "allowLocalException", json_object_new_boolean(p->allow_local_exception));
        }
        json_object_array_add(profs, o);
    }
    json_object_object_add(root, "profiles", profs);

    json_object *sess = json_object_new_array();
    for (size_t i = 0U; i < st->session_count; ++i) {
        const snet_assignment *a = &st->sessions[i];
        const snet_profile *p = find_profile(st, a->profile_id);
        snet_eval ev;
        evaluate_profile(p, d, a->session_id, &ev);
        json_object *o = json_object_new_object();
        json_object_object_add(o, "sessionId", json_object_new_string(a->session_id));
        json_object_object_add(o, "windowId", json_object_new_string(a->window_id));
        json_object_object_add(o, "profileId", json_object_new_string(a->profile_id));
        json_object_object_add(o, "profileKind", json_object_new_string(p ? kind_name(p->kind) : "direct"));
        json_object_object_add(o, "availability", json_object_new_string(ev.availability));
        json_object_object_add(o, "admitted", json_object_new_boolean(ev.admitted));
        json_object_object_add(o, "reason", json_object_new_string(ev.reason));
        if (ev.rfc1929_user_hash[0])
            json_object_object_add(o, "rfc1929UserHash", json_object_new_string(ev.rfc1929_user_hash));
        explicit_bzero(&ev, sizeof(ev));
        json_object_array_add(sess, o);
    }
    json_object_object_add(root, "sessions", sess);
    return root;
}

static void emit_json(json_object *obj) {
    const char *txt = json_object_to_json_string_ext(
        obj, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (txt) printf("%s\n", txt);
    json_object_put(obj);
}

static void emit_error(const char *op, const char *reason, bool json_fmt) {
    if (!json_fmt) {
        fprintf(stderr, "synapse-settings network session %s: %s\n", op, reason);
        return;
    }
    json_object *o = json_object_new_object();
    json_object_object_add(o, "schema", json_object_new_string(SNET_SCHEMA));
    json_object_object_add(o, "operation", json_object_new_string(op));
    json_object_object_add(o, "status", json_object_new_string("error"));
    json_object_object_add(o, "reason", json_object_new_string(reason));
    emit_json(o);
}

static void session_net_usage(FILE *out) {
    fputs("Usage:\n"
          "  synapse-settings network session discover [--format text|json]\n"
          "  synapse-settings network session status [--format text|json]\n"
          "  synapse-settings network session profile-add --id ID --kind direct|vpn|thunderbolt|tor|wlan --label LABEL [options]\n"
          "  synapse-settings network session profile-remove --id ID [--format text|json]\n"
          "  synapse-settings network session assign --session SID --profile PID [--window WID] [--format text|json]\n"
          "  synapse-settings network session unassign --session SID [--format text|json]\n"
          "  synapse-settings network session resolve --session SID [--format text|json]\n"
          "  synapse-settings network session check-dest --session SID --host HOST [--port PORT] [--format text|json]\n"
          "  synapse-settings network session exec --session SID -- /abs/path/to/bin [args...]\n",
          out);
}

int settings_session_network_command(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        session_net_usage(argc < 2 ? stderr : stdout);
        return argc < 2 ? 2 : 0;
    }

    const char *sub = argv[1];
    bool json_fmt = false;

    /* Special handling for `exec` because flags after `--` belong to target binary */
    if (strcmp(sub, "exec") == 0) {
        const char *session_id = NULL;
        int sep = -1;
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "--") == 0) {
                sep = i;
                break;
            }
            if (strcmp(argv[i], "--session") == 0 && i + 1 < argc) {
                session_id = argv[++i];
            } else {
                session_net_usage(stderr);
                return 2;
            }
        }
        if (!session_id || !valid_slug(session_id) || sep < 0 || sep + 1 >= argc) {
            fputs("synapse-settings network session exec: requires --session SID -- /abs/binary [args...]\n",
                  stderr);
            return 2;
        }
        const char *target_bin = argv[sep + 1];
        if (target_bin[0] != '/' || access(target_bin, X_OK) != 0) {
            fputs("synapse-settings network session exec: target binary must be an absolute executable path\n",
                  stderr);
            return 2;
        }

        snet_store *st = calloc(1U, sizeof(*st));
        snet_discovery *disc = calloc(1U, sizeof(*disc));
        if (!st || !disc) {
            free(st);
            free(disc);
            return 1;
        }
        if (store_load(st) != 0) {
            free(st);
            free(disc);
            fputs("synapse-settings network session exec: failed to load profile store\n", stderr);
            return 1;
        }
        const snet_assignment *asgn = find_session(st, session_id);
        const snet_profile *prof = asgn ? find_profile(st, asgn->profile_id) : find_profile(st, "direct");
        run_discovery(disc, st);
        snet_eval ev;
        evaluate_profile(prof, disc, session_id, &ev);

        if (!prof || !ev.admitted) {
            fprintf(stderr, "synapse-settings network session exec: fail-closed blocked (session=%s availability=%s reason=%s)\n",
                    session_id, ev.availability, ev.reason);
            explicit_bzero(&ev, sizeof(ev));
            free(st);
            free(disc);
            return 3;
        }

        /* Apply strictly process-scoped session isolation environment (never alters host routing) */
        (void)setenv("SYNAPSE_NET_SESSION_ID", session_id, 1);
        (void)setenv("SYNAPSE_NET_PROFILE_ID", prof->id, 1);
        (void)setenv("SYNAPSE_NET_PROFILE_KIND", kind_name(prof->kind), 1);
        (void)setenv("SYNAPSE_NET_ISOLATION", ev.isolation_mechanism, 1);
        (void)setenv("SYNAPSE_NET_FAIL_CLOSED", prof->fail_closed ? "1" : "0", 1);

        if (prof->kind == PROF_TOR) {
            char proxy_url[192];
            snprintf(proxy_url, sizeof(proxy_url), "socks5h://%s:%s@%s",
                     ev.rfc1929_user, ev.rfc1929_pass, ev.socks_endpoint);
            (void)setenv("ALL_PROXY", proxy_url, 1);
            (void)setenv("all_proxy", proxy_url, 1);
            (void)setenv("HTTPS_PROXY", proxy_url, 1);
            (void)setenv("https_proxy", proxy_url, 1);
            (void)setenv("HTTP_PROXY", proxy_url, 1);
            (void)setenv("http_proxy", proxy_url, 1);
            (void)setenv("NO_PROXY", "", 1);
            (void)setenv("no_proxy", "", 1);
            (void)setenv("SYNAPSE_NET_DNS_MODE", "socks5h-remote-atyp03", 1);
            explicit_bzero(proxy_url, sizeof(proxy_url));
        } else {
            (void)unsetenv("ALL_PROXY");
            (void)unsetenv("all_proxy");
            (void)unsetenv("HTTPS_PROXY");
            (void)unsetenv("https_proxy");
            (void)unsetenv("HTTP_PROXY");
            (void)unsetenv("http_proxy");
            if (prof->iface[0]) (void)setenv("SYNAPSE_NET_INTERFACE", prof->iface, 1);
            if (prof->gateway[0]) (void)setenv("SYNAPSE_NET_GATEWAY", prof->gateway, 1);
            if (prof->vpn_service[0]) (void)setenv("SYNAPSE_NET_VPN_SERVICE", prof->vpn_service, 1);
            if (prof->peer_addr[0]) (void)setenv("SYNAPSE_NET_PEER_ADDR", prof->peer_addr, 1);
            if (prof->mtu_hint > 0U) {
                char mbuf[16];
                snprintf(mbuf, sizeof(mbuf), "%u", prof->mtu_hint);
                (void)setenv("SYNAPSE_NET_MTU_HINT", mbuf, 1);
            }
        }
        explicit_bzero(&ev, sizeof(ev));
        free(st);
        free(disc);

        execv(target_bin, &argv[sep + 1]);
        perror("synapse-settings network session exec");
        return 127;
    }

    /* Parse common flags for non-exec subcommands */
    const char *id = NULL, *kind_s = NULL, *label = NULL;
    const char *vpn_svc = NULL, *iface = NULL, *gateway = NULL, *peer_addr = NULL;
    const char *socks_host = NULL, *session_id = NULL, *window_id = "", *profile_id = NULL;
    const char *host = NULL;
    uint64_t mtu = 0, socks_port = 0, port = 443;
    bool has_mtu = false, has_socks_port = false, has_port = false;
    bool allow_local_exc = false, allow_fallback = false;

    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            const char *f = argv[++i];
            if (strcmp(f, "json") == 0) json_fmt = true;
            else if (strcmp(f, "text") == 0) json_fmt = false;
            else { session_net_usage(stderr); return 2; }
        } else if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) id = argv[++i];
        else if (strcmp(argv[i], "--kind") == 0 && i + 1 < argc) kind_s = argv[++i];
        else if (strcmp(argv[i], "--label") == 0 && i + 1 < argc) label = argv[++i];
        else if (strcmp(argv[i], "--vpn-service") == 0 && i + 1 < argc) vpn_svc = argv[++i];
        else if (strcmp(argv[i], "--interface") == 0 && i + 1 < argc) iface = argv[++i];
        else if (strcmp(argv[i], "--gateway") == 0 && i + 1 < argc) gateway = argv[++i];
        else if (strcmp(argv[i], "--peer") == 0 && i + 1 < argc) peer_addr = argv[++i];
        else if (strcmp(argv[i], "--mtu") == 0 && i + 1 < argc) {
            if (!parse_u64_strict(argv[++i], &mtu)) { emit_error(sub, "invalid-mtu", json_fmt); return 2; }
            has_mtu = true;
        } else if (strcmp(argv[i], "--socks-host") == 0 && i + 1 < argc) socks_host = argv[++i];
        else if (strcmp(argv[i], "--socks-port") == 0 && i + 1 < argc) {
            if (!parse_u64_strict(argv[++i], &socks_port)) { emit_error(sub, "invalid-socks-port", json_fmt); return 2; }
            has_socks_port = true;
        } else if (strcmp(argv[i], "--allow-local-exception") == 0) allow_local_exc = true;
        else if (strcmp(argv[i], "--allow-fallback") == 0) allow_fallback = true;
        else if (strcmp(argv[i], "--session") == 0 && i + 1 < argc) session_id = argv[++i];
        else if (strcmp(argv[i], "--window") == 0 && i + 1 < argc) window_id = argv[++i];
        else if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) profile_id = argv[++i];
        else if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) host = argv[++i];
        else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            if (!parse_u64_strict(argv[++i], &port)) { emit_error(sub, "invalid-port", json_fmt); return 2; }
            has_port = true;
        } else {
            session_net_usage(stderr);
            return 2;
        }
    }

    snet_store *st = calloc(1U, sizeof(*st));
    snet_discovery *disc = calloc(1U, sizeof(*disc));
    if (!st || !disc) {
        free(st);
        free(disc);
        return 1;
    }
    if (store_load(st) != 0) {
        free(st);
        free(disc);
        emit_error(sub, "store-load-failed", json_fmt);
        return 1;
    }

    int rc = 0;

    if (strcmp(sub, "discover") == 0) {
        run_discovery(disc, st);
        if (json_fmt) {
            emit_json(discovery_to_json(disc));
        } else {
            printf("vpn_services: %zu\n", disc->vpn_count);
            for (size_t i = 0U; i < disc->vpn_count; ++i)
                printf("  %s [%s] iface=%s source=%s state=%s\n", disc->vpns[i].name,
                       disc->vpns[i].vpn_type, disc->vpns[i].iface[0] ? disc->vpns[i].iface : "-",
                       disc->vpns[i].source, disc->vpns[i].connected ? "connected" : "disconnected");
            printf("thunderbolt_interfaces: %zu\n", disc->tb_count);
            for (size_t i = 0U; i < disc->tb_count; ++i)
                printf("  %s operstate=%s mtu=%u state=%s\n", disc->tbs[i].iface,
                       disc->tbs[i].operstate, disc->tbs[i].mtu,
                       disc->tbs[i].up ? "connected" : "disconnected");
            printf("wlan_interfaces: %zu\n", disc->wlan_count);
            for (size_t i = 0U; i < disc->wlan_count; ++i)
                printf("  %s role=%s operstate=%s mtu=%u state=%s\n", disc->wlans[i].iface,
                       disc->wlans[i].role, disc->wlans[i].operstate, disc->wlans[i].mtu,
                       disc->wlans[i].up ? "connected" : "disconnected");
            printf("tor_endpoints: %zu\n", disc->tor_count);
            for (size_t i = 0U; i < disc->tor_count; ++i)
                printf("  %s:%u state=%s rfc1929=%s reason=%s\n", disc->tors[i].host,
                       (unsigned)disc->tors[i].port,
                       disc->tors[i].reachable ? "connected" : "unavailable",
                       disc->tors[i].rfc1929_supported ? "true" : "false", disc->tors[i].reason);
        }
        goto done;
    }

    if (strcmp(sub, "status") == 0) {
        run_discovery(disc, st);
        if (json_fmt) {
            emit_json(status_to_json(st, disc, "status"));
        } else {
            printf("profiles: %zu\n", st->profile_count);
            for (size_t i = 0U; i < st->profile_count; ++i) {
                snet_eval ev;
                evaluate_profile(&st->profiles[i], disc, NULL, &ev);
                printf("  %s (%s) availability=%s reason=%s fail_closed=%s\n",
                       st->profiles[i].id, kind_name(st->profiles[i].kind),
                       ev.availability, ev.reason, st->profiles[i].fail_closed ? "true" : "false");
            }
            printf("sessions: %zu\n", st->session_count);
            for (size_t i = 0U; i < st->session_count; ++i) {
                const snet_profile *p = find_profile(st, st->sessions[i].profile_id);
                snet_eval ev;
                evaluate_profile(p, disc, st->sessions[i].session_id, &ev);
                printf("  %s -> %s availability=%s admitted=%s reason=%s\n",
                       st->sessions[i].session_id, st->sessions[i].profile_id,
                       ev.availability, ev.admitted ? "true" : "false", ev.reason);
                explicit_bzero(&ev, sizeof(ev));
            }
        }
        goto done;
    }

    if (strcmp(sub, "profile-add") == 0) {
        snet_kind kind = PROF_DIRECT;
        if (!id || !valid_slug(id) || !parse_kind(kind_s, &kind) || !label || !valid_label(label, false)) {
            emit_error(sub, "invalid-profile-arguments", json_fmt);
            rc = 2;
            goto done;
        }
        snet_profile np;
        memset(&np, 0, sizeof(np));
        copy_str(np.id, sizeof(np.id), id);
        np.kind = kind;
        copy_str(np.label, sizeof(np.label), label);
        np.fail_closed = !allow_fallback;

        if (kind == PROF_VPN) {
            if ((!vpn_svc || !*vpn_svc) && (!iface || !*iface)) {
                emit_error(sub, "vpn-requires-service-or-interface", json_fmt);
                rc = 2;
                goto done;
            }
            if (vpn_svc && (!valid_label(vpn_svc, false) || !copy_str(np.vpn_service, sizeof(np.vpn_service), vpn_svc))) {
                emit_error(sub, "invalid-vpn-service", json_fmt);
                rc = 2;
                goto done;
            }
            if (iface && (!is_vpn_iface_name(iface) || !copy_str(np.iface, sizeof(np.iface), iface))) {
                emit_error(sub, "invalid-vpn-interface", json_fmt);
                rc = 2;
                goto done;
            }
        } else if (kind == PROF_THUNDERBOLT) {
            if (!iface || !is_tb_iface_name(iface) || !copy_str(np.iface, sizeof(np.iface), iface)) {
                emit_error(sub, "invalid-thunderbolt-interface", json_fmt);
                rc = 2;
                goto done;
            }
            if (peer_addr && (!valid_tb_peer_addr(peer_addr) || !copy_str(np.peer_addr, sizeof(np.peer_addr), peer_addr))) {
                emit_error(sub, "invalid-thunderbolt-peer-address", json_fmt);
                rc = 2;
                goto done;
            }
            if (has_mtu) {
                if (mtu < 1280U || mtu > 65535U) {
                    emit_error(sub, "invalid-thunderbolt-mtu", json_fmt);
                    rc = 2;
                    goto done;
                }
                np.mtu_hint = (unsigned)mtu;
            }
        } else if (kind == PROF_TOR) {
            const char *th = socks_host ? socks_host : "127.0.0.1";
            if (!valid_tor_host(th)) {
                emit_error(sub, "tor-socks-host-must-be-loopback", json_fmt);
                rc = 2;
                goto done;
            }
            uint64_t tp = has_socks_port ? socks_port : 9050U;
            if (tp < 1U || tp > 65535U) {
                emit_error(sub, "invalid-tor-socks-port", json_fmt);
                rc = 2;
                goto done;
            }
            copy_str(np.socks_host, sizeof(np.socks_host), th);
            np.socks_port = (uint16_t)tp;
            np.allow_local_exception = allow_local_exc;
        } else if (kind == PROF_WLAN) {
            if (!iface || !is_wlan_iface_name(iface) || !copy_str(np.iface, sizeof(np.iface), iface)) {
                emit_error(sub, "invalid-wlan-interface", json_fmt);
                rc = 2;
                goto done;
            }
            if (gateway && (!valid_ipv4_gateway(gateway) || !copy_str(np.gateway, sizeof(np.gateway), gateway))) {
                emit_error(sub, "invalid-wlan-gateway", json_fmt);
                rc = 2;
                goto done;
            }
        }

        bool replaced = false;
        for (size_t i = 0U; i < st->profile_count; ++i) {
            if (strcmp(st->profiles[i].id, np.id) == 0) {
                st->profiles[i] = np;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            if (st->profile_count >= SNET_MAX_PROFILES) {
                emit_error(sub, "profile-limit-reached", json_fmt);
                rc = 2;
                goto done;
            }
            st->profiles[st->profile_count++] = np;
        }
        if (store_save(st) != 0) {
            emit_error(sub, "store-save-failed", json_fmt);
            rc = 1;
            goto done;
        }
        run_discovery(disc, st);
        if (json_fmt) emit_json(status_to_json(st, disc, "profile-add"));
        else printf("profile %s (%s) saved\n", np.id, kind_name(np.kind));
        goto done;
    }

    if (strcmp(sub, "profile-remove") == 0) {
        if (!id || !valid_slug(id) || strcmp(id, "direct") == 0) {
            emit_error(sub, "cannot-remove-profile", json_fmt);
            rc = 2;
            goto done;
        }
        bool found = false;
        for (size_t i = 0U; i < st->profile_count; ++i) {
            if (strcmp(st->profiles[i].id, id) == 0) {
                memmove(&st->profiles[i], &st->profiles[i + 1U],
                        (st->profile_count - i - 1U) * sizeof(st->profiles[0]));
                st->profile_count--;
                found = true;
                break;
            }
        }
        if (!found || store_save(st) != 0) {
            emit_error(sub, found ? "store-save-failed" : "profile-not-found", json_fmt);
            rc = 2;
            goto done;
        }
        run_discovery(disc, st);
        if (json_fmt) emit_json(status_to_json(st, disc, "profile-remove"));
        else printf("profile %s removed\n", id);
        goto done;
    }

    if (strcmp(sub, "assign") == 0) {
        if (!session_id || !valid_slug(session_id) || !profile_id || !valid_slug(profile_id) ||
            (window_id[0] && !valid_slug(window_id)) || !find_profile(st, profile_id)) {
            emit_error(sub, "invalid-assignment-or-unknown-profile", json_fmt);
            rc = 2;
            goto done;
        }
        bool replaced = false;
        for (size_t i = 0U; i < st->session_count; ++i) {
            if (strcmp(st->sessions[i].session_id, session_id) == 0) {
                copy_str(st->sessions[i].profile_id, sizeof(st->sessions[i].profile_id), profile_id);
                copy_trunc(st->sessions[i].window_id, sizeof(st->sessions[i].window_id), window_id);
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            if (st->session_count >= SNET_MAX_SESSIONS) {
                emit_error(sub, "session-limit-reached", json_fmt);
                rc = 2;
                goto done;
            }
            snet_assignment *a = &st->sessions[st->session_count++];
            memset(a, 0, sizeof(*a));
            copy_str(a->session_id, sizeof(a->session_id), session_id);
            copy_str(a->profile_id, sizeof(a->profile_id), profile_id);
            copy_trunc(a->window_id, sizeof(a->window_id), window_id);
        }
        if (store_save(st) != 0) {
            emit_error(sub, "store-save-failed", json_fmt);
            rc = 1;
            goto done;
        }
        run_discovery(disc, st);
        if (json_fmt) emit_json(status_to_json(st, disc, "assign"));
        else printf("session %s assigned to %s\n", session_id, profile_id);
        goto done;
    }

    if (strcmp(sub, "unassign") == 0) {
        if (!session_id || !valid_slug(session_id)) {
            emit_error(sub, "invalid-session-id", json_fmt);
            rc = 2;
            goto done;
        }
        bool found = false;
        for (size_t i = 0U; i < st->session_count; ++i) {
            if (strcmp(st->sessions[i].session_id, session_id) == 0) {
                memmove(&st->sessions[i], &st->sessions[i + 1U],
                        (st->session_count - i - 1U) * sizeof(st->sessions[0]));
                st->session_count--;
                found = true;
                break;
            }
        }
        if (!found || store_save(st) != 0) {
            emit_error(sub, found ? "store-save-failed" : "session-not-found", json_fmt);
            rc = 2;
            goto done;
        }
        run_discovery(disc, st);
        if (json_fmt) emit_json(status_to_json(st, disc, "unassign"));
        else printf("session %s unassigned\n", session_id);
        goto done;
    }

    if (strcmp(sub, "resolve") == 0) {
        if (!session_id || !valid_slug(session_id)) {
            emit_error(sub, "invalid-session-id", json_fmt);
            rc = 2;
            goto done;
        }
        const snet_assignment *asgn = find_session(st, session_id);
        const snet_profile *prof = asgn ? find_profile(st, asgn->profile_id) : find_profile(st, "direct");
        run_discovery(disc, st);
        snet_eval ev;
        evaluate_profile(prof, disc, session_id, &ev);

        if (json_fmt) {
            json_object *o = json_object_new_object();
            json_object_object_add(o, "schema", json_object_new_string(SNET_SCHEMA));
            json_object_object_add(o, "operation", json_object_new_string("resolve"));
            json_object_object_add(o, "status", json_object_new_string(ev.admitted ? "ok" : "blocked"));
            json_object_object_add(o, "admitted", json_object_new_boolean(ev.admitted));
            json_object_object_add(o, "availability", json_object_new_string(ev.availability));
            json_object_object_add(o, "reason", json_object_new_string(ev.reason));
            json_object_object_add(o, "failClosed", json_object_new_boolean(prof ? prof->fail_closed : true));
            json_object_object_add(o, "kernelEnforced", json_object_new_boolean(false));
            json_object_object_add(o, "isolationMechanism", json_object_new_string(ev.isolation_mechanism));
            json_object_object_add(o, "plannedKernelMechanisms", planned_kernel_array());
            json_object_object_add(o, "physicalProximityAuthenticates", json_object_new_boolean(false));
            json_object_object_add(o, "sessionId", json_object_new_string(session_id));
            json_object_object_add(o, "windowId", json_object_new_string(asgn ? asgn->window_id : ""));
            json_object_object_add(o, "profileId", json_object_new_string(prof ? prof->id : ""));
            json_object_object_add(o, "profileKind", json_object_new_string(prof ? kind_name(prof->kind) : "direct"));
            json_object_object_add(o, "dnsMode", json_object_new_string(ev.dns_mode));
            if (prof && prof->kind == PROF_TOR) {
                json_object_object_add(o, "atyp", json_object_new_string("0x03"));
                json_object_object_add(o, "socksEndpoint", json_object_new_string(ev.socks_endpoint));
                json_object_object_add(o, "rfc1929UserHash", json_object_new_string(ev.rfc1929_user_hash));
            }
            json_object *ek = json_object_new_array();
            json_object_array_add(ek, json_object_new_string("SYNAPSE_NET_SESSION_ID"));
            json_object_array_add(ek, json_object_new_string("SYNAPSE_NET_PROFILE_ID"));
            json_object_array_add(ek, json_object_new_string("SYNAPSE_NET_PROFILE_KIND"));
            if (prof && prof->kind == PROF_TOR) {
                json_object_array_add(ek, json_object_new_string("ALL_PROXY"));
                json_object_array_add(ek, json_object_new_string("HTTPS_PROXY"));
                json_object_array_add(ek, json_object_new_string("HTTP_PROXY"));
                json_object_array_add(ek, json_object_new_string("NO_PROXY"));
            } else if (prof && prof->iface[0]) {
                json_object_array_add(ek, json_object_new_string("SYNAPSE_NET_INTERFACE"));
                if (prof->gateway[0])
                    json_object_array_add(ek, json_object_new_string("SYNAPSE_NET_GATEWAY"));
            }
            json_object_object_add(o, "envKeys", ek);
            emit_json(o);
        } else {
            printf("session=%s profile=%s kind=%s availability=%s admitted=%s reason=%s mechanism=%s\n",
                   session_id, prof ? prof->id : "-", prof ? kind_name(prof->kind) : "-",
                   ev.availability, ev.admitted ? "true" : "false", ev.reason, ev.isolation_mechanism);
        }
        rc = ev.admitted ? 0 : 3;
        explicit_bzero(&ev, sizeof(ev));
        goto done;
    }

    if (strcmp(sub, "check-dest") == 0) {
        char norm[256];
        if (!session_id || !valid_slug(session_id) || !host || !normalize_host(host, norm, sizeof(norm))) {
            emit_error(sub, "invalid-check-dest-arguments", json_fmt);
            rc = 2;
            goto done;
        }
        if (has_port && (port < 1U || port > 65535U)) {
            emit_error(sub, "invalid-port", json_fmt);
            rc = 2;
            goto done;
        }
        const snet_assignment *asgn = find_session(st, session_id);
        const snet_profile *prof = asgn ? find_profile(st, asgn->profile_id) : find_profile(st, "direct");
        run_discovery(disc, st);
        snet_eval ev;
        evaluate_profile(prof, disc, session_id, &ev);

        bool dest_admitted = ev.admitted;
        char dest_reason[64];
        copy_trunc(dest_reason, sizeof(dest_reason), ev.reason);

        bool onion = is_onion_host(norm);
        if (onion && (!prof || prof->kind != PROF_TOR)) {
            dest_admitted = false;
            copy_trunc(dest_reason, sizeof(dest_reason), "onion-requires-tor-profile");
        } else if (prof && prof->kind == PROF_TOR && is_local_or_lan_host(norm) &&
                   !prof->allow_local_exception) {
            dest_admitted = false;
            copy_trunc(dest_reason, sizeof(dest_reason), "tor-local-destination-blocked");
        }

        if (json_fmt) {
            json_object *o = json_object_new_object();
            json_object_object_add(o, "schema", json_object_new_string(SNET_SCHEMA));
            json_object_object_add(o, "operation", json_object_new_string("check-dest"));
            json_object_object_add(o, "status", json_object_new_string(dest_admitted ? "ok" : "blocked"));
            json_object_object_add(o, "admitted", json_object_new_boolean(dest_admitted));
            json_object_object_add(o, "availability", json_object_new_string(ev.availability));
            json_object_object_add(o, "reason", json_object_new_string(dest_reason));
            json_object_object_add(o, "sessionId", json_object_new_string(session_id));
            json_object_object_add(o, "profileId", json_object_new_string(prof ? prof->id : ""));
            json_object_object_add(o, "profileKind", json_object_new_string(prof ? kind_name(prof->kind) : "direct"));
            json_object_object_add(o, "host", json_object_new_string(norm));
            json_object_object_add(o, "port", json_object_new_int((int)port));
            json_object_object_add(o, "dnsMode", json_object_new_string(ev.dns_mode));
            if (prof && prof->kind == PROF_TOR) {
                json_object_object_add(o, "atyp", json_object_new_string("0x03"));
                json_object_object_add(o, "rfc1929UserHash", json_object_new_string(ev.rfc1929_user_hash));
            }
            emit_json(o);
        } else {
            printf("dest=%s:%llu session=%s admitted=%s reason=%s\n",
                   norm, (unsigned long long)port, session_id,
                   dest_admitted ? "true" : "false", dest_reason);
        }
        rc = dest_admitted ? 0 : 3;
        explicit_bzero(&ev, sizeof(ev));
        goto done;
    }

    session_net_usage(stderr);
    rc = 2;

done:
    free(st);
    free(disc);
    return rc;
}

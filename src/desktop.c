// SPDX-License-Identifier: MIT
// Bounded C11 Desktop Settings Authority (S2 Input/Locale/Time, S3 Workflow/DND/Defaults,
// S4 Appearance/About) with atomic 0600 persistence, exact 64-locale inventory check,
// anti-TOCTOU planSha256, and --ack synapse-settings/desktop/v1.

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
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#ifndef SYNAPSE_SETTINGS_VERSION
#define SYNAPSE_SETTINGS_VERSION "1.1.0-alpha.1"
#endif

#define DESK_SCHEMA "synapse.settings.desktop/v1"
#define DESK_STORE_SCHEMA "synapse.settings.desktop-store/v1"
#define DESK_ACK "synapse-settings/desktop/v1"
#define DESK_MAX_BYTES 32768U

/* Exact 64 pinned Synapse/CachyOS release locales (LOCALIZATION-LOCALES.json) */
static const char *const PINNED_LOCALES[64] = {
    "ar", "as", "ast", "az", "az_AZ", "be", "bg", "bn", "ca",
    "ca@valencia", "cs_CZ", "da", "de", "el", "en_US", "en_GB", "eo",
    "es", "es_AR", "es_MX", "et", "eu", "fa", "fi_FI", "fr", "fur",
    "gl", "he", "hi", "hr", "hu", "ia", "id", "is", "it_IT", "ja",
    "ka", "ko", "lt", "ml", "mr", "nb", "nl", "oc", "pl", "pt_BR",
    "pt_PT", "ro", "ru", "si", "sk", "sl", "sq", "sr", "sr@latin",
    "sv", "tg", "th", "tr_TR", "uk", "uz", "vi", "zh_CN", "zh_TW"
};

typedef struct {
    char keyboard_layout[17];
    unsigned repeat_delay_ms;
    unsigned repeat_rate;
    bool touchpad_tap;
    bool touchpad_natural_scroll;

    char locale[25];
    char timezone[65];
    bool ntp_enabled;

    bool do_not_disturb;
    bool sounds_enabled;
    bool osd_enabled;
    char default_browser[65];
    char default_terminal[65];
    char default_files[65];

    bool animations_enabled;
} desktop_prefs;

static bool copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || !src || cap == 0U) return false;
    size_t len = strnlen(src, cap);
    if (len >= cap) return false;
    memcpy(dst, src, len + 1U);
    return true;
}

static void copy_trunc(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t len = strnlen(src, cap - 1U);
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static bool is_pinned_locale(const char *loc) {
    if (!loc) return false;
    for (size_t i = 0U; i < 64U; ++i) {
        if (strcmp(loc, PINNED_LOCALES[i]) == 0) return true;
    }
    return false;
}

static bool valid_kbd_layout(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, 17U);
    if (len == 0U || len >= 17U) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

static bool valid_timezone(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, 65U);
    if (len == 0U || len >= 65U || s[0] == '/' || s[len - 1U] == '/') return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '-' || c == '+';
        if (!ok) return false;
        if (c == '/' && i + 1U < len && s[i + 1U] == '/') return false;
    }
    return true;
}

static bool valid_desktop_id(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, 65U);
    if (len < 9U || len >= 65U) return false;
    if (strcmp(s + len - 8U, ".desktop") != 0) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
        if (!ok) return false;
        if (c == '.' && i > 0U && s[i - 1U] == '.') return false;
    }
    return true;
}

static bool valid_hex64(const char *s) {
    if (!s || strnlen(s, 65U) != 64U) return false;
    for (size_t i = 0U; i < 64U; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static bool parse_bool_strict(const char *s, bool *out) {
    if (!s || !out) return false;
    if (strcmp(s, "true") == 0) { *out = true; return true; }
    if (strcmp(s, "false") == 0) { *out = false; return true; }
    return false;
}

static bool parse_uint_strict(const char *s, unsigned *out) {
    if (!s || !*s || s[0] == '-' || s[0] == '+' || !out) return false;
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || !end || *end != '\0' || v > 1000000UL) return false;
    *out = (unsigned)v;
    return true;
}

static bool sha256_hex(const char *in, char out[65]) {
    unsigned char d[32];
    unsigned int dl = 0U;
    if (EVP_Digest(in, strlen(in), d, &dl, EVP_sha256(), NULL) != 1 || dl != 32U) return false;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0U; i < 32U; ++i) {
        out[i * 2U] = hex[(d[i] >> 4) & 0x0FU];
        out[i * 2U + 1U] = hex[d[i] & 0x0FU];
    }
    out[64] = '\0';
    return true;
}

static void prefs_init_defaults(desktop_prefs *p) {
    memset(p, 0, sizeof(*p));
    copy_str(p->keyboard_layout, sizeof(p->keyboard_layout), "us");
    p->repeat_delay_ms = 300U;
    p->repeat_rate = 35U;
    p->touchpad_tap = true;
    p->touchpad_natural_scroll = false;

    copy_str(p->locale, sizeof(p->locale), "en_US");
    copy_str(p->timezone, sizeof(p->timezone), "UTC");
    p->ntp_enabled = true;

    p->do_not_disturb = false;
    p->sounds_enabled = true;
    p->osd_enabled = true;
    copy_str(p->default_browser, sizeof(p->default_browser), "firefox.desktop");
    copy_str(p->default_terminal, sizeof(p->default_terminal), "ghostty.desktop");
    copy_str(p->default_files, sizeof(p->default_files), "org.synapse.Files.desktop");

    p->animations_enabled = true;
}

static int resolve_state_dir(char *out, size_t cap) {
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *td = getenv("SYNAPSE_SETTINGS_DESKTOP_STATE_DIR");
    if (td && td[0] == '/') return copy_str(out, cap, td) ? 0 : -1;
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

static int prefs_load(desktop_prefs *p) {
    prefs_init_defaults(p);
    char dir[PATH_MAX], path[PATH_MAX];
    if (resolve_state_dir(dir, sizeof(dir)) != 0) return -1;
    int n = snprintf(path, sizeof(path), "%s/desktop-prefs.json", dir);
    if (n <= 0 || (size_t)n >= sizeof(path)) return -1;

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return (errno == ENOENT) ? 0 : -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (uint64_t)st.st_size > DESK_MAX_BYTES) {
        close(fd);
        return -1;
    }
    size_t sz = (size_t)st.st_size;
    char *raw = malloc(sz + 1U);
    if (!raw) { close(fd); return -1; }
    size_t got = 0U;
    while (got < sz) {
        ssize_t r = read(fd, raw + got, sz - got);
        if (r < 0) { if (errno == EINTR) continue; free(raw); close(fd); return -1; }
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

    json_object *o = NULL;
    if (!json_object_object_get_ex(doc, "schema", &o) || !json_object_is_type(o, json_type_string) ||
        strcmp(json_object_get_string(o), DESK_STORE_SCHEMA) != 0) {
        json_object_put(doc);
        return -1;
    }
    if (json_object_object_get_ex(doc, "keyboardLayout", &o) && json_object_is_type(o, json_type_string) &&
        valid_kbd_layout(json_object_get_string(o)))
        copy_trunc(p->keyboard_layout, sizeof(p->keyboard_layout), json_object_get_string(o));
    if (json_object_object_get_ex(doc, "repeatDelayMs", &o) && json_object_is_type(o, json_type_int)) {
        int v = json_object_get_int(o);
        if (v >= 100 && v <= 2000) p->repeat_delay_ms = (unsigned)v;
    }
    if (json_object_object_get_ex(doc, "repeatRate", &o) && json_object_is_type(o, json_type_int)) {
        int v = json_object_get_int(o);
        if (v >= 5 && v <= 100) p->repeat_rate = (unsigned)v;
    }
    if (json_object_object_get_ex(doc, "touchpadTapToClick", &o) && json_object_is_type(o, json_type_boolean))
        p->touchpad_tap = json_object_get_boolean(o) != 0;
    if (json_object_object_get_ex(doc, "touchpadNaturalScroll", &o) && json_object_is_type(o, json_type_boolean))
        p->touchpad_natural_scroll = json_object_get_boolean(o) != 0;
    if (json_object_object_get_ex(doc, "locale", &o) && json_object_is_type(o, json_type_string) &&
        is_pinned_locale(json_object_get_string(o)))
        copy_trunc(p->locale, sizeof(p->locale), json_object_get_string(o));
    if (json_object_object_get_ex(doc, "timezone", &o) && json_object_is_type(o, json_type_string) &&
        valid_timezone(json_object_get_string(o)))
        copy_trunc(p->timezone, sizeof(p->timezone), json_object_get_string(o));
    if (json_object_object_get_ex(doc, "ntpEnabled", &o) && json_object_is_type(o, json_type_boolean))
        p->ntp_enabled = json_object_get_boolean(o) != 0;
    if (json_object_object_get_ex(doc, "doNotDisturb", &o) && json_object_is_type(o, json_type_boolean))
        p->do_not_disturb = json_object_get_boolean(o) != 0;
    if (json_object_object_get_ex(doc, "soundsEnabled", &o) && json_object_is_type(o, json_type_boolean))
        p->sounds_enabled = json_object_get_boolean(o) != 0;
    if (json_object_object_get_ex(doc, "osdEnabled", &o) && json_object_is_type(o, json_type_boolean))
        p->osd_enabled = json_object_get_boolean(o) != 0;
    if (json_object_object_get_ex(doc, "defaultBrowser", &o) && json_object_is_type(o, json_type_string) &&
        valid_desktop_id(json_object_get_string(o)))
        copy_trunc(p->default_browser, sizeof(p->default_browser), json_object_get_string(o));
    if (json_object_object_get_ex(doc, "defaultTerminal", &o) && json_object_is_type(o, json_type_string) &&
        valid_desktop_id(json_object_get_string(o)))
        copy_trunc(p->default_terminal, sizeof(p->default_terminal), json_object_get_string(o));
    if (json_object_object_get_ex(doc, "defaultFiles", &o) && json_object_is_type(o, json_type_string) &&
        valid_desktop_id(json_object_get_string(o)))
        copy_trunc(p->default_files, sizeof(p->default_files), json_object_get_string(o));
    if (json_object_object_get_ex(doc, "animationsEnabled", &o) && json_object_is_type(o, json_type_boolean))
        p->animations_enabled = json_object_get_boolean(o) != 0;

    json_object_put(doc);
    return 0;
}

static int prefs_save(const desktop_prefs *p) {
    char dir[PATH_MAX], path[PATH_MAX], tmp[PATH_MAX];
    if (resolve_state_dir(dir, sizeof(dir)) != 0 || ensure_dir_0700(dir) != 0) return -1;
    int n1 = snprintf(path, sizeof(path), "%s/desktop-prefs.json", dir);
    int n2 = snprintf(tmp, sizeof(tmp), "%s/desktop-prefs.json.tmp.%ld", dir, (long)getpid());
    if (n1 <= 0 || (size_t)n1 >= sizeof(path) || n2 <= 0 || (size_t)n2 >= sizeof(tmp)) return -1;

    json_object *doc = json_object_new_object();
    json_object_object_add(doc, "schema", json_object_new_string(DESK_STORE_SCHEMA));
    json_object_object_add(doc, "keyboardLayout", json_object_new_string(p->keyboard_layout));
    json_object_object_add(doc, "repeatDelayMs", json_object_new_int((int)p->repeat_delay_ms));
    json_object_object_add(doc, "repeatRate", json_object_new_int((int)p->repeat_rate));
    json_object_object_add(doc, "touchpadTapToClick", json_object_new_boolean(p->touchpad_tap));
    json_object_object_add(doc, "touchpadNaturalScroll", json_object_new_boolean(p->touchpad_natural_scroll));
    json_object_object_add(doc, "locale", json_object_new_string(p->locale));
    json_object_object_add(doc, "timezone", json_object_new_string(p->timezone));
    json_object_object_add(doc, "ntpEnabled", json_object_new_boolean(p->ntp_enabled));
    json_object_object_add(doc, "doNotDisturb", json_object_new_boolean(p->do_not_disturb));
    json_object_object_add(doc, "soundsEnabled", json_object_new_boolean(p->sounds_enabled));
    json_object_object_add(doc, "osdEnabled", json_object_new_boolean(p->osd_enabled));
    json_object_object_add(doc, "defaultBrowser", json_object_new_string(p->default_browser));
    json_object_object_add(doc, "defaultTerminal", json_object_new_string(p->default_terminal));
    json_object_object_add(doc, "defaultFiles", json_object_new_string(p->default_files));
    json_object_object_add(doc, "animationsEnabled", json_object_new_boolean(p->animations_enabled));

    const char *txt = json_object_to_json_string_ext(
        doc, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (!txt) { json_object_put(doc); return -1; }

    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) { json_object_put(doc); return -1; }
    size_t len = strlen(txt), off = 0U;
    while (off < len) {
        ssize_t w = write(fd, txt + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd); unlink(tmp); json_object_put(doc); return -1;
        }
        off += (size_t)w;
    }
    json_object_put(doc);
    if (fsync(fd) != 0 || close(fd) != 0 || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static bool validate_and_apply_kv(desktop_prefs *p, const char *key, const char *val, bool mutate) {
    if (!p || !key || !val) return false;
    bool b = false;
    unsigned u = 0U;

    if (strcmp(key, "keyboard.layout") == 0) {
        if (!valid_kbd_layout(val)) return false;
        if (mutate) copy_trunc(p->keyboard_layout, sizeof(p->keyboard_layout), val);
        return true;
    }
    if (strcmp(key, "keyboard.repeatDelayMs") == 0) {
        if (!parse_uint_strict(val, &u) || u < 100U || u > 2000U) return false;
        if (mutate) p->repeat_delay_ms = u;
        return true;
    }
    if (strcmp(key, "keyboard.repeatRate") == 0) {
        if (!parse_uint_strict(val, &u) || u < 5U || u > 100U) return false;
        if (mutate) p->repeat_rate = u;
        return true;
    }
    if (strcmp(key, "touchpad.tapToClick") == 0) {
        if (!parse_bool_strict(val, &b)) return false;
        if (mutate) p->touchpad_tap = b;
        return true;
    }
    if (strcmp(key, "touchpad.naturalScroll") == 0) {
        if (!parse_bool_strict(val, &b)) return false;
        if (mutate) p->touchpad_natural_scroll = b;
        return true;
    }
    if (strcmp(key, "locale") == 0) {
        if (!is_pinned_locale(val)) return false;
        if (mutate) copy_trunc(p->locale, sizeof(p->locale), val);
        return true;
    }
    if (strcmp(key, "timezone") == 0) {
        if (!valid_timezone(val)) return false;
        if (mutate) copy_trunc(p->timezone, sizeof(p->timezone), val);
        return true;
    }
    if (strcmp(key, "ntp") == 0) {
        if (!parse_bool_strict(val, &b)) return false;
        if (mutate) p->ntp_enabled = b;
        return true;
    }
    if (strcmp(key, "notifications.dnd") == 0) {
        if (!parse_bool_strict(val, &b)) return false;
        if (mutate) p->do_not_disturb = b;
        return true;
    }
    if (strcmp(key, "notifications.sounds") == 0) {
        if (!parse_bool_strict(val, &b)) return false;
        if (mutate) p->sounds_enabled = b;
        return true;
    }
    if (strcmp(key, "notifications.osd") == 0) {
        if (!parse_bool_strict(val, &b)) return false;
        if (mutate) p->osd_enabled = b;
        return true;
    }
    if (strcmp(key, "defaults.browser") == 0) {
        if (!valid_desktop_id(val)) return false;
        if (mutate) copy_trunc(p->default_browser, sizeof(p->default_browser), val);
        return true;
    }
    if (strcmp(key, "defaults.terminal") == 0) {
        if (!valid_desktop_id(val)) return false;
        if (mutate) copy_trunc(p->default_terminal, sizeof(p->default_terminal), val);
        return true;
    }
    if (strcmp(key, "defaults.files") == 0) {
        if (!valid_desktop_id(val)) return false;
        if (mutate) copy_trunc(p->default_files, sizeof(p->default_files), val);
        return true;
    }
    if (strcmp(key, "appearance.animations") == 0) {
        if (!parse_bool_strict(val, &b)) return false;
        if (mutate) p->animations_enabled = b;
        return true;
    }
    return false;
}

static void read_os_pretty(char *out, size_t cap) {
    copy_trunc(out, cap, "Synapse Linux");
    FILE *f = fopen("/etc/os-release", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "PRETTY_NAME=", 12) == 0) {
            char *v = line + 12;
            size_t len = strlen(v);
            while (len > 0U && (v[len - 1U] == '\n' || v[len - 1U] == '\r')) v[--len] = '\0';
            if (len >= 2U && v[0] == '"' && v[len - 1U] == '"') {
                v[len - 1U] = '\0';
                v++;
            }
            copy_trunc(out, cap, v);
            break;
        }
    }
    fclose(f);
}

static void compute_plan_sha(const desktop_prefs *p, const char *key, const char *val, char out[65]) {
    char buf[512];
    snprintf(buf, sizeof(buf), "desk-v1|%s|%u|%u|%d|%d|%s|%s|%d|%d|%d|%d|%s|%s|%s|%d|set|%s=%s",
             p->keyboard_layout, p->repeat_delay_ms, p->repeat_rate,
             p->touchpad_tap ? 1 : 0, p->touchpad_natural_scroll ? 1 : 0,
             p->locale, p->timezone, p->ntp_enabled ? 1 : 0,
             p->do_not_disturb ? 1 : 0, p->sounds_enabled ? 1 : 0, p->osd_enabled ? 1 : 0,
             p->default_browser, p->default_terminal, p->default_files,
             p->animations_enabled ? 1 : 0, key, val);
    if (!sha256_hex(buf, out)) memset(out, '0', 64U);
}

static void emit_desktop(const char *op, const char *status, const desktop_prefs *p,
                         const char *plan_key, const char *plan_val, const char *plan_sha,
                         const char *diag, bool json_fmt) {
    struct utsname u;
    memset(&u, 0, sizeof(u));
    (void)uname(&u);
    char host[128] = "localhost";
    (void)gethostname(host, sizeof(host) - 1U);
    host[sizeof(host) - 1U] = '\0';
    char os_name[128];
    read_os_pretty(os_name, sizeof(os_name));

    if (!json_fmt) {
        printf("desktop: op=%s status=%s locale=%s tz=%s kbd=%s dnd=%s\n",
               op, status, p->locale, p->timezone, p->keyboard_layout,
               p->do_not_disturb ? "on" : "off");
        printf("  about: %s | %s (%s) | host=%s\n", os_name, u.release, u.machine, host);
        if (plan_sha && *plan_sha) printf("  planSha256: %s (%s=%s)\n", plan_sha, plan_key, plan_val);
        if (diag && *diag) printf("  diagnostic: %s\n", diag);
        return;
    }

    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(DESK_SCHEMA));
    json_object_object_add(root, "operation", json_object_new_string(op));
    json_object_object_add(root, "status", json_object_new_string(status));

    json_object *inp = json_object_new_object();
    json_object_object_add(inp, "keyboardLayout", json_object_new_string(p->keyboard_layout));
    json_object_object_add(inp, "repeatDelayMs", json_object_new_int((int)p->repeat_delay_ms));
    json_object_object_add(inp, "repeatRate", json_object_new_int((int)p->repeat_rate));
    json_object_object_add(inp, "touchpadTapToClick", json_object_new_boolean(p->touchpad_tap));
    json_object_object_add(inp, "touchpadNaturalScroll", json_object_new_boolean(p->touchpad_natural_scroll));
    json_object_object_add(root, "input", inp);

    json_object *lt = json_object_new_object();
    json_object_object_add(lt, "locale", json_object_new_string(p->locale));
    json_object_object_add(lt, "pinnedLocaleCount", json_object_new_int(64));
    json_object_object_add(lt, "timezone", json_object_new_string(p->timezone));
    json_object_object_add(lt, "ntpEnabled", json_object_new_boolean(p->ntp_enabled));
    json_object_object_add(root, "localeTime", lt);

    json_object *wf = json_object_new_object();
    json_object_object_add(wf, "doNotDisturb", json_object_new_boolean(p->do_not_disturb));
    json_object_object_add(wf, "soundsEnabled", json_object_new_boolean(p->sounds_enabled));
    json_object_object_add(wf, "osdEnabled", json_object_new_boolean(p->osd_enabled));
    json_object_object_add(wf, "defaultBrowser", json_object_new_string(p->default_browser));
    json_object_object_add(wf, "defaultTerminal", json_object_new_string(p->default_terminal));
    json_object_object_add(wf, "defaultFiles", json_object_new_string(p->default_files));
    json_object_object_add(root, "workflow", wf);

    json_object *app = json_object_new_object();
    json_object_object_add(app, "fontPolicy", json_object_new_string("JetBrains Mono / monospace"));
    json_object_object_add(app, "animationsEnabled", json_object_new_boolean(p->animations_enabled));
    json_object_object_add(root, "appearance", app);

    json_object *ab = json_object_new_object();
    json_object_object_add(ab, "hostname", json_object_new_string(host));
    json_object_object_add(ab, "osPrettyName", json_object_new_string(os_name));
    json_object_object_add(ab, "kernelRelease", json_object_new_string(u.release));
    json_object_object_add(ab, "arch", json_object_new_string(u.machine));
    json_object_object_add(ab, "settingsVersion", json_object_new_string(SYNAPSE_SETTINGS_VERSION));
    json_object_object_add(root, "about", ab);

    if (plan_sha && *plan_sha && plan_key && plan_val) {
        json_object *pl = json_object_new_object();
        json_object_object_add(pl, "key", json_object_new_string(plan_key));
        json_object_object_add(pl, "value", json_object_new_string(plan_val));
        json_object_object_add(pl, "planSha256", json_object_new_string(plan_sha));
        json_object_object_add(root, "plan", pl);
    }
    if (diag && *diag) json_object_object_add(root, "diagnostic", json_object_new_string(diag));

    const char *txt = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (txt) printf("%s\n", txt);
    json_object_put(root);
}

static void desktop_usage(FILE *out) {
    fputs("Usage:\n"
          "  synapse-settings desktop status [--format text|json]\n"
          "  synapse-settings desktop plan --key KEY --value VALUE [--format text|json]\n"
          "  synapse-settings desktop apply --key KEY --value VALUE --confirm SHA256 --ack synapse-settings/desktop/v1 [--format text|json]\n",
          out);
}

int settings_desktop_command(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        desktop_usage(argc < 2 ? stderr : stdout);
        return argc < 2 ? 2 : 0;
    }
    const char *sub = argv[1];
    if (strcmp(sub, "status") != 0 && strcmp(sub, "plan") != 0 && strcmp(sub, "apply") != 0) {
        desktop_usage(stderr);
        return 2;
    }

    bool json_fmt = false;
    const char *key = NULL, *val = NULL, *confirm = NULL, *ack = NULL;
    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            const char *f = argv[++i];
            if (strcmp(f, "json") == 0) json_fmt = true;
            else if (strcmp(f, "text") == 0) json_fmt = false;
            else { desktop_usage(stderr); return 2; }
        } else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) key = argv[++i];
        else if (strcmp(argv[i], "--value") == 0 && i + 1 < argc) val = argv[++i];
        else if (strcmp(argv[i], "--confirm") == 0 && i + 1 < argc) confirm = argv[++i];
        else if (strcmp(argv[i], "--ack") == 0 && i + 1 < argc) ack = argv[++i];
        else { desktop_usage(stderr); return 2; }
    }

    desktop_prefs prefs;
    if (prefs_load(&prefs) != 0) {
        prefs_init_defaults(&prefs);
        emit_desktop(sub, "rejected", &prefs, NULL, NULL, NULL, "Failed to load desktop preferences store.", json_fmt);
        return 1;
    }

    if (strcmp(sub, "status") == 0) {
        emit_desktop("status", "ok", &prefs, NULL, NULL, NULL, NULL, json_fmt);
        return 0;
    }

    if (!validate_and_apply_kv(&prefs, key, val, false)) {
        emit_desktop(sub, "rejected", &prefs, NULL, NULL, NULL, "Invalid desktop setting key or value.", json_fmt);
        return 2;
    }

    char sha[65];
    compute_plan_sha(&prefs, key, val, sha);
    if (strcmp(sub, "plan") == 0) {
        emit_desktop("plan", "planned", &prefs, key, val, sha, NULL, json_fmt);
        return 0;
    }

    if (!ack || strcmp(ack, DESK_ACK) != 0) {
        emit_desktop("apply", "rejected", &prefs, key, val, sha, "Missing required --ack synapse-settings/desktop/v1.", json_fmt);
        return 2;
    }
    if (!valid_hex64(confirm) || strcmp(confirm, sha) != 0) {
        emit_desktop("apply", "rejected", &prefs, key, val, sha, "Confirmation token does not match current planSha256.", json_fmt);
        return 2;
    }

    (void)validate_and_apply_kv(&prefs, key, val, true);
    if (prefs_save(&prefs) != 0) {
        emit_desktop("apply", "rejected", &prefs, key, val, sha, "Failed to save desktop preferences store.", json_fmt);
        return 1;
    }
    emit_desktop("apply", "applied", &prefs, key, val, sha, NULL, json_fmt);
    return 0;
}

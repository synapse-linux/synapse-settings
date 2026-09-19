// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "outputs.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void out_oom(void) { fputs("system-controls: allocation failure\n", stderr); exit(1); }
static struct json_object *checked(struct json_object *v) { if (!v) out_oom(); return v; }
static void member(struct json_object *o, const char *k, struct json_object *v) {
    if (json_object_object_add(o, k, v) < 0) out_oom();
}
static void string(struct json_object *o, const char *k, const char *v) { member(o, k, checked(json_object_new_string(v))); }
static void number(struct json_object *o, const char *k, int v, bool known) {
    member(o, k, known ? checked(json_object_new_int(v)) : NULL);
}
static void boolean(struct json_object *o, const char *k, bool v, bool known) {
    member(o, k, known ? checked(json_object_new_boolean(v)) : NULL);
}

#ifdef SYNAPSE_SYSTEM_WAYLAND_OUTPUTS
#include "output-management-client.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <openssl/evp.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#define HEADS 8
#define MODES 128
#define EVENTS 2048
// A queued new_id event occupies at least 12 bytes. After failure no further
// read occurs, but already demarshalled child proxies still need listeners.
#define RETIRED_PROXIES (131072 / 12 + 1)
struct context;
struct head;
struct mode {
    struct context *c;
    struct head *head;
    struct zwlr_output_mode_v1 *proxy;
    int width, height, refresh;
    bool size_known, refresh_known, preferred;
    char id[65];
};
struct head {
    struct context *c;
    struct zwlr_output_head_v1 *proxy;
    struct zwlr_output_mode_v1 *current;
    char name[64], id[65];
    bool named, enabled_known, enabled, position_known, transform_known, scale_known, vrr_known, vrr;
    int x, y, transform, scale, modes;
};
struct context {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_callback *callback;
    struct zwlr_output_manager_v1 *manager;
    struct head heads[HEADS];
    struct mode modes[MODES];
    struct head retired_head;
    struct mode retired_mode;
    struct wl_proxy *retired[RETIRED_PROXIES];
    int retired_count;
    int head_count, mode_count, events, globals, dir;
    uint32_t global, version;
    bool barrier, done, dirty;
    uint64_t deadline;
    const char *reason;
    struct stat socket_stat;
    struct ucred peer;
    char socket_name[64];
};
static void fail(struct context *c, const char *why) { if (!c->reason) c->reason = why; }
static bool tick(struct context *c) {
    if (c->reason) return false;
    if (++c->events > EVENTS) { fail(c, "limit-exceeded"); return false; }
    c->dirty = true;
    return true;
}
static void quiet_log(const char *format, va_list args) { (void)format; (void)args; }
static uint64_t milliseconds(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
static int remaining(struct context *c) {
    uint64_t now = milliseconds();
    if (!now) { fail(c, "backend-error"); return 0; }
    if (now >= c->deadline) { fail(c, "timeout"); return 0; }
    return (int)(c->deadline - now);
}
static bool component(const char *s, bool display) {
    if (!s || !*s || strnlen(s, 64) > 63 || !strcmp(s, ".") || !strcmp(s, "..")) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' ||
              (display && (*p == '_' || *p == '.')))) return false;
    return true;
}
static bool same_stat(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_uid == b->st_uid && a->st_mode == b->st_mode &&
        a->st_ctim.tv_sec == b->st_ctim.tv_sec && a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}
static bool socket_valid(struct context *c, struct stat *st) {
    if (fstatat(c->dir, c->socket_name, st, AT_SYMLINK_NOFOLLOW) < 0) {
        fail(c, errno == EACCES ? "access-denied" : "provider-unavailable"); return false;
    }
    if (!S_ISSOCK(st->st_mode) || st->st_uid != getuid() || (st->st_mode & (0022 | S_ISUID | S_ISGID))) {
        fail(c, "access-denied"); return false;
    }
    return true;
}
static int session_socket(struct context *c) {
    if (getuid() != geteuid() || getgid() != getegid()) { fail(c, "access-denied"); return -1; }
    char runtime[PATH_MAX];
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    const char *fixture = getenv("SYNAPSE_SYSTEM_TEST_OUTPUT_ROOT");
    if (!fixture || !*fixture) fixture = "/nonexistent"; // Never fall back to the host.
    if (fixture[0] != '/' || strnlen(fixture, sizeof(runtime)) >= sizeof(runtime)) { fail(c, "session-unavailable"); return -1; }
    (void)snprintf(runtime, sizeof(runtime), "%s", fixture);
#else
    (void)snprintf(runtime, sizeof(runtime), "/run/user/%ju", (uintmax_t)getuid());
#endif
    const char *xdg = getenv("XDG_RUNTIME_DIR"), *name = getenv("WAYLAND_DISPLAY");
    if (!xdg || strnlen(xdg, sizeof(runtime)) >= sizeof(runtime) || strcmp(xdg, runtime) || !component(name, true) || getenv("WAYLAND_SOCKET")) {
        fail(c, "session-unavailable"); return -1;
    }
    memcpy(c->socket_name, name, strlen(name) + 1);
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    c->dir = open(runtime, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
#else
    // No writable or symlink ancestors of the canonical runtime directory.
    const int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    int run = open("/run", flags), users = -1;
    struct stat ancestor;
    if (run >= 0 && fstat(run, &ancestor) == 0 && ancestor.st_uid == 0 && !(ancestor.st_mode & 0022)) users = openat(run, "user", flags);
    if (users >= 0 && fstat(users, &ancestor) == 0 && ancestor.st_uid == 0 && !(ancestor.st_mode & 0022))
        c->dir = openat(users, strrchr(runtime, '/') + 1, flags);
    if (users >= 0) close(users);
    if (run >= 0) close(run);
#endif
    if (c->dir < 0) { fail(c, errno == EACCES || errno == ELOOP ? "access-denied" : "session-unavailable"); return -1; }
    struct stat st;
    if (fstat(c->dir, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 07777) != 0700) {
        fail(c, "access-denied"); return -1;
    }
    if (!socket_valid(c, &c->socket_stat)) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) { fail(c, "backend-error"); return -1; }
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    int n = snprintf(address.sun_path, sizeof(address.sun_path), "/proc/self/fd/%d/%s", c->dir, c->socket_name);
    if (n < 0 || (size_t)n >= sizeof(address.sun_path)) { fail(c, "session-unavailable"); close(fd); return -1; }
    int r = connect(fd, (struct sockaddr *)&address, sizeof(address));
    if (r < 0 && errno == EINPROGRESS) {
        struct pollfd p = {.fd = fd, .events = POLLOUT};
        r = poll(&p, 1, remaining(c));
        int error = 0; socklen_t len = sizeof(error);
        if (r > 0 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) == 0 && !error) r = 0;
        else { if (r == 0) fail(c, "timeout"); r = -1; }
    }
    if (r < 0) { fail(c, errno == EACCES ? "access-denied" : "provider-unavailable"); close(fd); return -1; }
    socklen_t size = sizeof(c->peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &c->peer, &size) < 0 || size != sizeof(c->peer) || c->peer.uid != getuid() || c->peer.pid <= 0) {
        fail(c, "access-denied"); close(fd); return -1;
    }
    if (!socket_valid(c, &st) || !same_stat(&st, &c->socket_stat)) { fail(c, "state-conflict"); close(fd); return -1; }
    return fd;
}
static void mode_size(void *data, struct zwlr_output_mode_v1 *proxy, int32_t w, int32_t h) {
    (void)proxy; struct mode *m = data;
    if (!tick(m->c)) return;
    if (w < 1 || h < 1 || w > 65535 || h > 65535) { fail(m->c, "protocol-error"); return; }
    m->width = w; m->height = h; m->size_known = true;
}
static void mode_refresh(void *data, struct zwlr_output_mode_v1 *proxy, int32_t hz) {
    (void)proxy; struct mode *m = data;
    if (!tick(m->c)) return;
    if (hz < 1 || hz > 2000000) { fail(m->c, "protocol-error"); return; }
    m->refresh = hz; m->refresh_known = true;
}
static void mode_preferred(void *data, struct zwlr_output_mode_v1 *proxy) {
    (void)proxy; struct mode *m = data; if (tick(m->c)) m->preferred = true;
}
static void mode_finished(void *data, struct zwlr_output_mode_v1 *proxy) {
    (void)proxy; struct mode *m = data; fail(m->c, "state-conflict");
}
static const struct zwlr_output_mode_v1_listener mode_listener = {mode_size, mode_refresh, mode_preferred, mode_finished};
static void head_name(void *data, struct zwlr_output_head_v1 *proxy, const char *name) {
    (void)proxy; struct head *h = data;
    if (!tick(h->c)) return;
    if (h->named || !component(name, false)) { fail(h->c, "identity-unavailable"); return; }
    memcpy(h->name, name, strlen(name) + 1); h->named = true;
}
static void head_metadata(void *data, struct zwlr_output_head_v1 *proxy, const char *value) {
    (void)proxy; struct head *h = data;
    if (tick(h->c) && (!value || strnlen(value, 513) > 512)) fail(h->c, "limit-exceeded");
    // Description and make/model/serial are not copied, logged or projected.
}
static void head_physical(void *data, struct zwlr_output_head_v1 *proxy, int32_t w, int32_t h) {
    (void)proxy; struct head *head = data;
    if (tick(head->c) && (w < 1 || h < 1 || w > 65535 || h > 65535)) fail(head->c, "protocol-error");
}
static void head_mode(void *data, struct zwlr_output_head_v1 *proxy, struct zwlr_output_mode_v1 *mode) {
    (void)proxy; struct head *h = data; struct context *c = h->c;
    if (!tick(c) || c->mode_count >= MODES || h->modes >= 64) {
        fail(c, "limit-exceeded");
        if (c->retired_count >= RETIRED_PROXIES) out_oom();
        c->retired[c->retired_count++] = (struct wl_proxy *)mode;
        (void)zwlr_output_mode_v1_add_listener(mode, &mode_listener, &c->retired_mode);
        return;
    }
    struct mode *m = &c->modes[c->mode_count++]; ++h->modes;
    m->c = c; m->head = h; m->proxy = mode;
    if (zwlr_output_mode_v1_add_listener(mode, &mode_listener, m) < 0) fail(c, "backend-error");
}
static void head_enabled(void *data, struct zwlr_output_head_v1 *proxy, int32_t enabled) {
    (void)proxy; struct head *h = data;
    if (tick(h->c)) { h->enabled = enabled != 0; h->enabled_known = true; }
}
static void head_current(void *data, struct zwlr_output_head_v1 *proxy, struct zwlr_output_mode_v1 *mode) {
    (void)proxy; struct head *h = data; if (tick(h->c)) h->current = mode;
}
static void head_position(void *data, struct zwlr_output_head_v1 *proxy, int32_t x, int32_t y) {
    (void)proxy; struct head *h = data;
    if (tick(h->c)) { h->x = x; h->y = y; h->position_known = true; }
}
static void head_transform(void *data, struct zwlr_output_head_v1 *proxy, int32_t transform) {
    (void)proxy; struct head *h = data;
    if (!tick(h->c)) return;
    if (transform < 0 || transform > 7) { fail(h->c, "protocol-error"); return; }
    h->transform = transform; h->transform_known = true;
}
static void head_scale(void *data, struct zwlr_output_head_v1 *proxy, wl_fixed_t scale) {
    (void)proxy; struct head *h = data;
    if (!tick(h->c)) return;
    if (scale < 1 || scale > 8192) { fail(h->c, "protocol-error"); return; }
    h->scale = scale; h->scale_known = true;
}
static void head_finished(void *data, struct zwlr_output_head_v1 *proxy) {
    (void)proxy; struct head *h = data; fail(h->c, "state-conflict");
}
static void head_vrr(void *data, struct zwlr_output_head_v1 *proxy, uint32_t vrr) {
    (void)proxy; struct head *h = data;
    if (!tick(h->c)) return;
    if (h->c->version < 4 || vrr > 1) { fail(h->c, "protocol-error"); return; }
    h->vrr = vrr != 0; h->vrr_known = true;
}
static const struct zwlr_output_head_v1_listener head_listener = {
    head_name, head_metadata, head_physical, head_mode, head_enabled, head_current,
    head_position, head_transform, head_scale, head_finished, head_metadata, head_metadata, head_metadata, head_vrr
};
static void manager_head(void *data, struct zwlr_output_manager_v1 *manager, struct zwlr_output_head_v1 *head) {
    (void)manager; struct context *c = data;
    if (!tick(c) || c->head_count >= HEADS) {
        fail(c, "limit-exceeded");
        if (c->retired_count >= RETIRED_PROXIES) out_oom(); // Impossible within the bounded pending buffer.
        c->retired[c->retired_count++] = (struct wl_proxy *)head;
        // Do not destroy a parent before its queued new_id events are delivered:
        // libwayland has already allocated their child proxies. The failed-state
        // listener retains child proxies without projecting or allocating rows.
        (void)zwlr_output_head_v1_add_listener(head, &head_listener, &c->retired_head);
        return;
    }
    struct head *h = &c->heads[c->head_count++]; h->c = c; h->proxy = head;
    if (zwlr_output_head_v1_add_listener(head, &head_listener, h) < 0) fail(c, "backend-error");
}
static void manager_done(void *data, struct zwlr_output_manager_v1 *manager, uint32_t serial) {
    (void)manager; (void)serial; struct context *c = data;
    if (tick(c)) { c->done = true; c->dirty = false; }
}
static void manager_finished(void *data, struct zwlr_output_manager_v1 *manager) {
    (void)manager; fail(data, "state-conflict");
}
static const struct zwlr_output_manager_v1_listener manager_listener = {manager_head, manager_done, manager_finished};
static void registry_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
    (void)registry; struct context *c = data;
    if (!tick(c)) return;
    if (++c->globals > 256 || strnlen(interface, 129) > 128) { fail(c, "limit-exceeded"); return; }
    if (strcmp(interface, "zwlr_output_manager_v1")) return;
    if (c->global || !name || !version) { fail(c, "unsupported-provider"); return; }
    c->global = name; c->version = version > 4 ? 4 : version;
}
static void registry_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)registry; struct context *c = data;
    if (!tick(c)) return;
    if (c->global == name) fail(c, "state-conflict");
}
static const struct wl_registry_listener registry_listener = {registry_global, registry_remove};
static void barrier_done(void *data, struct wl_callback *callback, uint32_t serial) {
    (void)serial; struct context *c = data;
    c->barrier = true; c->callback = NULL; wl_callback_destroy(callback);
}
static const struct wl_callback_listener barrier_listener = {barrier_done};
static void barrier(struct context *c) {
    c->barrier = false;
    c->callback = wl_display_sync(c->display);
    if (!c->callback || wl_callback_add_listener(c->callback, &barrier_listener, c) < 0) { fail(c, "backend-error"); return; }
    while (!c->reason && !c->barrier) {
        if (!remaining(c)) break;
        if (wl_display_dispatch_pending(c->display) < 0) { fail(c, "backend-error"); break; }
        if (c->reason || c->barrier) break;
        if (wl_display_prepare_read(c->display) != 0) continue;
        short wanted = POLLIN;
        if (wl_display_flush(c->display) < 0) {
            if (errno == EAGAIN) wanted |= POLLOUT;
            else { wl_display_cancel_read(c->display); fail(c, "backend-error"); break; }
        }
        struct pollfd p = {.fd = wl_display_get_fd(c->display), .events = wanted};
        int r = poll(&p, 1, remaining(c));
        if (r <= 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            wl_display_cancel_read(c->display);
            fail(c, r == 0 ? "timeout" : "backend-error"); break;
        }
        if (p.revents & POLLIN) {
            if (wl_display_read_events(c->display) < 0) { fail(c, "backend-error"); break; }
        } else wl_display_cancel_read(c->display);
    }
}
static bool digest(const char *data, char out[65]) {
    unsigned char bytes[32]; unsigned int size = 0;
    if (!EVP_Digest(data, strlen(data), bytes, &size, EVP_sha256(), NULL) || size != sizeof(bytes)) return false;
    for (size_t i = 0; i < sizeof(bytes); ++i) (void)snprintf(out + i*2, 3, "%02x", bytes[i]);
    return true;
}
static void validate(struct context *c) {
    if (!c->done || c->dirty) { fail(c, "state-conflict"); return; }
    if (!c->head_count) { fail(c, "no-devices"); return; }
    for (int i = 0; i < c->head_count; ++i) {
        struct head *h = &c->heads[i];
        if (!h->named) { fail(c, "identity-unavailable"); return; }
        if (!h->enabled_known) { fail(c, "protocol-error"); return; }
        for (int j = 0; j < i; ++j)
            if (!strcmp(h->name, c->heads[j].name)) { fail(c, "identity-unavailable"); return; }
        bool found = !h->current;
        for (int j = 0; j < c->mode_count; ++j)
            if (c->modes[j].head == h && c->modes[j].proxy == h->current) found = true;
        if (!found) { fail(c, "protocol-error"); return; }
        char seed[512];
        int n = snprintf(seed, sizeof(seed), "synapse.settings.display.outputs.identity/v1|%ju|%ju|%ju|%jd|%ld|%jd|%s|%u",
            (uintmax_t)getuid(), (uintmax_t)c->socket_stat.st_dev, (uintmax_t)c->socket_stat.st_ino,
            (intmax_t)c->socket_stat.st_ctim.tv_sec, c->socket_stat.st_ctim.tv_nsec,
            (intmax_t)c->peer.pid, h->name, wl_proxy_get_id((struct wl_proxy *)h->proxy));
        if (n < 0 || (size_t)n >= sizeof(seed) || !digest(seed, h->id)) { fail(c, "backend-error"); return; }
        for (int j = 0; j < c->mode_count; ++j) {
            struct mode *m = &c->modes[j]; if (m->head != h) continue;
            n = snprintf(seed, sizeof(seed), "%s|mode|%u", h->id, wl_proxy_get_id((struct wl_proxy *)m->proxy));
            if (n < 0 || (size_t)n >= sizeof(seed) || !digest(seed, m->id)) { fail(c, "backend-error"); return; }
        }
    }
    struct stat st;
    if (!socket_valid(c, &st) || !same_stat(&st, &c->socket_stat)) fail(c, "state-conflict");
}
static void collect(struct context *c) {
    c->retired_head.c = c; c->retired_mode.c = c;
    uint64_t now = milliseconds();
    if (!now) { fail(c, "backend-error"); return; }
    c->deadline = now + 2000;
    int fd = session_socket(c); if (fd < 0) return;
    unsetenv("WAYLAND_DEBUG"); // The CLI must not emit raw provider metadata either.
    wl_log_set_handler_client(quiet_log);
    c->display = wl_display_connect_to_fd(fd);
    if (!c->display) { fail(c, "backend-error"); return; } // libwayland already closed fd on failure.
    wl_display_set_max_buffer_size(c->display, 131072);
    c->registry = wl_display_get_registry(c->display);
    if (!c->registry || wl_registry_add_listener(c->registry, &registry_listener, c) < 0) { fail(c, "backend-error"); return; }
    barrier(c);
    if (c->reason) return;
    if (!c->global) { fail(c, "unsupported-provider"); return; }
    c->dirty = false;
    c->manager = wl_registry_bind(c->registry, c->global, &zwlr_output_manager_v1_interface, c->version);
    if (!c->manager || zwlr_output_manager_v1_add_listener(c->manager, &manager_listener, c) < 0) { fail(c, "backend-error"); return; }
    barrier(c);
    if (!c->reason) validate(c);
}
static struct json_object *rows(struct context *c) {
    struct json_object *array = checked(json_object_new_array());
    if (c->reason) return array;
    for (int i = 0; i < c->head_count; ++i) {
        struct head *h = &c->heads[i];
        struct json_object *o = checked(json_object_new_object()), *modes = checked(json_object_new_array());
        string(o, "id", h->id); string(o, "label", h->name); boolean(o, "enabled", h->enabled, true);
        const char *current = NULL;
        for (int j = 0; j < c->mode_count; ++j) {
            struct mode *m = &c->modes[j]; if (m->head != h) continue;
            struct json_object *mode = checked(json_object_new_object());
            string(mode, "id", m->id); number(mode, "width", m->width, m->size_known); number(mode, "height", m->height, m->size_known);
            number(mode, "refreshMilliHz", m->refresh, m->refresh_known); boolean(mode, "preferred", m->preferred, true);
            if (json_object_array_add(modes, mode) < 0) out_oom();
            if (m->proxy == h->current && h->enabled) current = m->id;
        }
        if (current) string(o, "currentModeId", current); else member(o, "currentModeId", NULL);
        number(o, "x", h->x, h->enabled && h->position_known); number(o, "y", h->y, h->enabled && h->position_known);
        number(o, "transform", h->transform, h->enabled && h->transform_known); number(o, "scale256", h->scale, h->enabled && h->scale_known);
        boolean(o, "adaptiveSync", h->vrr, h->enabled && h->vrr_known);
        member(o, "modes", modes);
        if (json_object_array_add(array, o) < 0) out_oom();
    }
    return array;
}
static void cleanup(struct context *c) {
    // A deadline can expire after read_events but before dispatch. Consume only
    // already queued callbacks (no read/flush) so their proxies acquire owners.
    if (c->display) (void)wl_display_dispatch_pending(c->display);
    if (c->callback) wl_callback_destroy(c->callback);
    for (int i = 0; i < c->mode_count; ++i) wl_proxy_destroy((struct wl_proxy *)c->modes[i].proxy);
    for (int i = 0; i < c->head_count; ++i) wl_proxy_destroy((struct wl_proxy *)c->heads[i].proxy);
    for (int i = 0; i < c->retired_count; ++i) wl_proxy_destroy(c->retired[i]);
    if (c->manager) wl_proxy_destroy((struct wl_proxy *)c->manager);
    if (c->registry) wl_registry_destroy(c->registry);
    if (c->display) wl_display_disconnect(c->display);
    if (c->dir >= 0) close(c->dir);
}
#endif

static const char *value_text(struct json_object *o, const char *key) {
    struct json_object *v = NULL;
    if (!json_object_object_get_ex(o, key, &v) || !v) return "unknown";
    return json_object_get_string(v);
}
static void text_rows(struct json_object *items) {
    for (size_t i = 0; i < json_object_array_length(items); ++i) {
        struct json_object *h = json_object_array_get_idx(items, i), *modes = NULL;
        printf("Output: %s\n  Enabled: %s\n  Position (logical): %s, %s\n  Scale (1/256): %s\n  Transform (0..7): %s\n  Adaptive sync: %s\n",
            value_text(h, "label"), value_text(h, "enabled"), value_text(h, "x"), value_text(h, "y"), value_text(h, "scale256"), value_text(h, "transform"), value_text(h, "adaptiveSync"));
        if (!json_object_object_get_ex(h, "modes", &modes)) continue;
        for (size_t j = 0; j < json_object_array_length(modes); ++j) {
            struct json_object *m = json_object_array_get_idx(modes, j);
            printf("  Mode: %s x %s; refresh (mHz): %s; preferred: %s%s\n", value_text(m, "width"), value_text(m, "height"),
                value_text(m, "refreshMilliHz"), value_text(m, "preferred"), !strcmp(value_text(h, "currentModeId"), value_text(m, "id")) ? "; current" : "");
        }
    }
}
int sc_outputs_command(bool json) {
    const char *reason = "unsupported-provider";
    int version = 0;
    struct json_object *items;
#ifdef SYNAPSE_SYSTEM_WAYLAND_OUTPUTS
    struct context c = {.dir = -1};
    collect(&c); reason = c.reason ? c.reason : "none"; version = c.reason ? 0 : (int)c.version;
    items = rows(&c); cleanup(&c);
#else
    items = checked(json_object_new_array());
#endif
    bool available = !strcmp(reason, "none");
    struct json_object *o = checked(json_object_new_object());
    string(o, "schema", "synapse.settings.display.outputs.inventory/v1");
    boolean(o, "available", available, true); string(o, "reason", reason); number(o, "protocolVersion", version, true); member(o, "items", items);
    if (json) puts(json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
    else {
        puts("Read-only compositor snapshot; no configuration test/apply or recovery is performed.");
        printf("Status: %s\nProtocol version: %d\n", reason, version);
        text_rows(items);
    }
    json_object_put(o);
    return available ? 0 : 3;
}

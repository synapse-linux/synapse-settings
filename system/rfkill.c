// SPDX-License-Identifier: MIT
// Independent implementation against the Linux rfkill UAPI; no kernel source copied.
#define _GNU_SOURCE
#include "rfkill.h"
#include <linux/rfkill.h>
#include <linux/openat2.h>
#include <linux/magic.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <unistd.h>

#define RF_NODES 64
#define RF_ITEMS 32
#define RF_EVENTS 256
_Static_assert(sizeof(struct rfkill_event) == 8, "rfkill v1 ABI");
struct rf_node { uint32_t index; uint8_t type, soft, hard, reasons; bool present, extended; unsigned serial; };
struct rf_item { struct rf_node node; char id[65], label[128]; struct stat identity; };
struct rf_snapshot { struct rf_item items[RF_ITEMS]; unsigned count; };
struct rf_context {
    int fd, sysfd; bool writable, watching, lost; uint32_t target; unsigned serial, events;
    struct stat device; char boot[37]; const char *reason;
    struct rf_node nodes[RF_NODES];
};

#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
// This build NEVER falls back to host rfkill, even when fixture variables are absent.
static const char *rf_test_root(void) { const char *p = getenv("SYNAPSE_SYSTEM_TEST_RFKILL_ROOT"); return p ? p : "/nonexistent"; }
static bool rf_test_path(char out[512], const char *suffix) {
    int n = snprintf(out, 512, "%s/%s", rf_test_root(), suffix); return n > 0 && n < 512;
}
// Tiny synchronous syscall fixture protocol, compiled out of production.
static ssize_t rf_test_rpc(int fd, const void *data, size_t length, void *out, size_t capacity) {
    if (send(fd, data, length, MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)length) return -1;
    struct pollfd wait = { .fd = fd, .events = POLLIN };
    if (poll(&wait, 1, 1000) != 1 || !(wait.revents & POLLIN)) { errno = ETIMEDOUT; return -1; }
    ssize_t n = recv(fd, out, capacity, MSG_TRUNC | MSG_DONTWAIT);
    if (n <= 0 || n > (ssize_t)capacity) { errno = EPROTO; return -1; }
    return n;
}
#endif

static uid_t rf_owner(void) {
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    return getuid();
#else
    return 0;
#endif
}
static bool rf_error(struct rf_context *c, const char *reason) { c->reason = reason; return false; }
static bool rf_stat_equal(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_rdev == b->st_rdev &&
        a->st_ctim.tv_sec == b->st_ctim.tv_sec && a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}
static bool rf_device_stat(struct stat *st, bool *writable) {
    const char *path = "/dev/rfkill";
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    char buffer[512]; if (!rf_test_path(buffer, "device")) return false; path = buffer;
#endif
    if (lstat(path, st) || st->st_uid != rf_owner() || (st->st_mode & (0002 | S_ISUID | S_ISGID))) return false;
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    if (!S_ISREG(st->st_mode)) return false;
    *writable = (st->st_mode & S_IWUSR) != 0;
#else
    if (!S_ISCHR(st->st_mode) || major(st->st_rdev) != 10 || minor(st->st_rdev) != 242) return false;
    *writable = faccessat(AT_FDCWD, path, W_OK, AT_EACCESS | AT_SYMLINK_NOFOLLOW) == 0;
#endif
    return true;
}
static bool rf_read_text(int fd, char *out, size_t capacity) {
    struct stat st; size_t used = 0; bool ok = false;
    if (fd < 0) return false;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != rf_owner() || (st.st_mode & 0022)) goto done;
    for (unsigned i = 0; i < 4 && used < capacity - 1; ++i) {
        ssize_t n = read(fd, out + used, capacity - 1 - used);
        if (n < 0) { if (errno == EINTR) continue; goto done; }
        if (!n) { ok = used > 0 && !memchr(out, 0, used) && out[used-1] == '\n'; break; }
        used += (size_t)n;
    }
    if (ok) out[used-1] = 0;
done:
    close(fd); return ok;
}
static int rf_beneath(int dir, const char *path) {
    struct open_how how = { .flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC,
        .resolve = RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS | RESOLVE_NO_XDEV };
    return (int)syscall(SYS_openat2, dir, path, &how, sizeof how);
}
static bool rf_boot(struct rf_context *c) {
    const char *path = "/proc/sys/kernel/random/boot_id";
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    char buffer[512]; if (!rf_test_path(buffer, "boot_id")) return false; path = buffer;
#endif
    char text[64];
    if (!rf_read_text(open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK), text, sizeof text) || strlen(text) != 36) return false;
    for (unsigned i = 0; i < 36; ++i)
        if (i == 8 || i == 13 || i == 18 || i == 23 ? text[i] != '-' : !((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'a' && text[i] <= 'f'))) return false;
    memcpy(c->boot, text, 37); return true;
}
static bool rf_open(struct rf_context *c, bool write_access) {
    memset(c, 0, sizeof *c); c->fd = -1; c->sysfd = -1; c->reason = "provider-unavailable";
    const char *sys = "/sys";
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    char path[512]; if (!rf_test_path(path, "sys")) return false; sys = path;
#endif
    c->sysfd = open(sys, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (c->sysfd < 0 || fstat(c->sysfd, &st) || st.st_uid != rf_owner() || (st.st_mode & 0022) ||
        !rf_device_stat(&c->device, &c->writable) || !rf_boot(c)) return false;
#ifndef SYNAPSE_SYSTEM_TEST_HOOKS
    struct statfs fs;
    if (fstatfs(c->sysfd, &fs) || fs.f_type != SYSFS_MAGIC) return rf_error(c, "unsupported-provider");
    // Do not open a stale device node when rfkill is not registered in sysfs.
    int misc = rf_beneath(c->sysfd, "class/misc/rfkill"); char dev[32];
    bool registered = misc >= 0 && rf_read_text(openat(misc, "dev", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK), dev, sizeof dev) && !strcmp(dev, "10:242");
    if (misc >= 0) close(misc);
    if (!registered) return false;
#endif
    if (write_access && !c->writable) return rf_error(c, "not-writable");
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    if (!rf_test_path(path, "io") || strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) return false;
    c->fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    struct sockaddr_un address = { .sun_family = AF_UNIX }; memcpy(address.sun_path, path, strlen(path) + 1);
    if (c->fd < 0 || connect(c->fd, (struct sockaddr *)&address, sizeof address)) return false;
    const char request[2] = {'I', write_access ? '1' : '0'}; char answer;
    if (rf_test_rpc(c->fd, request, sizeof request, &answer, 1) != 1) return rf_error(c, "backend-error");
    if (answer == 'D') return rf_error(c, "access-denied");
    if (answer != '8' && answer != '9') return rf_error(c, "unsupported-provider");
#else
    c->fd = open("/dev/rfkill", (write_access ? O_RDWR : O_RDONLY) | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (c->fd < 0) return rf_error(c, errno == EACCES || errno == EPERM ? "access-denied" : "provider-unavailable");
    if (fstat(c->fd, &st) || !rf_stat_equal(&st, &c->device)) return rf_error(c, "state-conflict");
    uint32_t size = 9;
    if (ioctl(c->fd, RFKILL_IOCTL_MAX_SIZE, &size) < 0 && errno != ENOTTY && errno != EINVAL)
        return rf_error(c, "unsupported-provider");
#endif
    c->reason = "none"; return true;
}
static void rf_close(struct rf_context *c) {
    if (c->fd >= 0) close(c->fd);
    if (c->sysfd >= 0) close(c->sysfd);
    c->fd = c->sysfd = -1;
}
static ssize_t rf_read(int fd, void *out) {
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    ssize_t n = rf_test_rpc(fd, "R", 1, out, 10);
    if (n == 1 && ((char *)out)[0] == 'E') { errno = EAGAIN; return -1; }
    return n;
#else
    return read(fd, out, 9);
#endif
}
static ssize_t rf_write(int fd, const struct rfkill_event *event) {
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    unsigned char data[9] = {'W'}; memcpy(data+1, event, 8); int32_t answer;
    if (rf_test_rpc(fd, data, sizeof data, &answer, sizeof answer) != sizeof answer) return -1;
    if (answer < 0) { errno = -answer; return -1; }
    return answer;
#else
    return write(fd, event, sizeof *event); // One syscall, no retry even on EINTR.
#endif
}
static struct rf_node *rf_find(struct rf_context *c, uint32_t index) {
    for (unsigned i = 0; i < RF_NODES; ++i) if (c->nodes[i].present && c->nodes[i].index == index) return &c->nodes[i];
    return NULL;
}
static bool rf_drain(struct rf_context *c) {
    for (;;) {
        unsigned char bytes[10] = {0}; ssize_t n = rf_read(c->fd, bytes);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
        if (n != 8 && n != 9) return rf_error(c, "backend-error");
        if (++c->events > RF_EVENTS) return rf_error(c, "limit-exceeded");
        struct rfkill_event e; memcpy(&e, bytes, sizeof e);
        if (!e.type || e.soft > 1 || e.hard > 1 || e.op > RFKILL_OP_CHANGE || (n == 9 && !e.hard && bytes[8])) return rf_error(c, "backend-error");
        struct rf_node *node = rf_find(c, e.idx);
        if (c->watching && e.idx == c->target && e.op != RFKILL_OP_CHANGE) c->lost = true;
        if (e.op == RFKILL_OP_ADD) {
            if (node) return rf_error(c, "state-conflict");
            for (unsigned i = 0; i < RF_NODES; ++i) if (!c->nodes[i].present) { node = &c->nodes[i]; break; }
            if (!node) return rf_error(c, "limit-exceeded");
        } else if (!node || node->type != e.type) return rf_error(c, "backend-error");
        *node = (struct rf_node){ .index = e.idx, .type = e.type, .soft = e.soft, .hard = e.hard, .reasons = bytes[8],
            .extended = n == 9, .present = e.op != RFKILL_OP_DEL, .serial = ++c->serial };
    }
}
static bool rf_hash(const char *text, char out[65]) {
    unsigned char bytes[32]; unsigned length = 0;
    if (EVP_Digest(text, strlen(text), bytes, &length, EVP_sha256(), NULL) != 1 || length != 32) return false;
    for (unsigned i = 0; i < 32; ++i) (void)snprintf(out + 2*i, 3, "%02x", bytes[i]);
    return true;
}
static bool rf_field(int dir, const char *field, char out[128]) {
    return rf_read_text(openat(dir, field, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK), out, 128);
}
static int rf_directory(struct rf_context *c, uint32_t index) {
    char path[64]; (void)snprintf(path, sizeof path, "class/rfkill/rfkill%" PRIu32, index);
    return rf_beneath(c->sysfd, path);
}
static bool rf_metadata(struct rf_context *c, struct rf_item *it) {
    int dir = rf_directory(c, it->node.index); char name[128], type[128], index[128], expected[32], basis[768];
    bool ok = dir >= 0 && !fstat(dir, &it->identity) && it->identity.st_uid == rf_owner() && !(it->identity.st_mode & 0022) &&
        rf_field(dir, "name", name) && rf_field(dir, "type", type) && rf_field(dir, "index", index);
    if (dir >= 0) close(dir);
    if (!ok) return rf_error(c, "identity-unavailable");
    (void)snprintf(expected, sizeof expected, "%" PRIu32, it->node.index);
    if (strcmp(type, "bluetooth") || strcmp(index, expected) || !name[0]) return rf_error(c, "identity-unavailable");
    int n = snprintf(basis, sizeof basis, "synapse.settings.bluetooth.rfkill.identity/v1|%ju|%ju|%s|%ju:%ju:%ju:%jd:%ld|%ju:%ju:%jd:%ld|%s|bluetooth|%s",
        (uintmax_t)getuid(), (uintmax_t)geteuid(), c->boot,
        (uintmax_t)c->device.st_dev, (uintmax_t)c->device.st_ino, (uintmax_t)c->device.st_rdev, (intmax_t)c->device.st_ctim.tv_sec, c->device.st_ctim.tv_nsec,
        (uintmax_t)it->identity.st_dev, (uintmax_t)it->identity.st_ino, (intmax_t)it->identity.st_ctim.tv_sec, it->identity.st_ctim.tv_nsec, index, name);
    if (n <= 0 || n >= (int)sizeof basis || !rf_hash(basis, it->id)) return rf_error(c, "backend-error");
    bool safe = true;
    for (const unsigned char *p = (unsigned char *)name; *p; ++p) if (*p < 32 || *p > 126) safe = false;
    for (size_t i = 0; i + 17 <= strlen(name); ++i) {
        bool mac = true;
        for (unsigned j = 0; j < 17; ++j) if (j % 3 == 2 ? name[i+j] != ':' : !isxdigit((unsigned char)name[i+j])) mac = false;
        if (mac) safe = false;
    }
    (void)snprintf(it->label, sizeof it->label, "%s", safe ? name : "Bluetooth radio switch");
    return true;
}
static int rf_order(const void *a, const void *b) {
    uint32_t x = ((const struct rf_item *)a)->node.index, y = ((const struct rf_item *)b)->node.index;
    return x < y ? -1 : x > y;
}
static bool rf_snapshot(struct rf_context *c, struct rf_snapshot *s) {
    memset(s, 0, sizeof *s);
    if (!rf_drain(c)) return false;
    for (unsigned i = 0; i < RF_NODES; ++i) {
        const struct rf_node *node = &c->nodes[i];
        if (!node->present || node->type != RFKILL_TYPE_BLUETOOTH) continue;
        if (s->count == RF_ITEMS) return rf_error(c, "limit-exceeded");
        struct rf_item *it = &s->items[s->count++]; it->node = *node;
        if (!rf_metadata(c, it)) return false;
    }
    if (!rf_drain(c)) return false;
    unsigned count = 0;
    for (unsigned i = 0; i < RF_NODES; ++i) if (c->nodes[i].present && c->nodes[i].type == RFKILL_TYPE_BLUETOOTH) ++count;
    if (count != s->count) return rf_error(c, "state-conflict");
    for (unsigned i = 0; i < s->count; ++i) {
        struct rf_node *current = rf_find(c, s->items[i].node.index);
        if (!current || current->serial != s->items[i].node.serial) return rf_error(c, "state-conflict");
    }
    qsort(s->items, s->count, sizeof s->items[0], rf_order);
    return true;
}
static const char *rf_hard_reason(const struct rf_node *node) {
    if (!node) return "unknown";
    if (!node->hard) return "none";
    if (!node->extended) return "unknown";
    switch (node->reasons) {
        case 1: return "signal";
        case 2: return "not-owner";
        case 3: return "signal-and-not-owner";
        default: return "unknown";
    }
}
static const char *rf_allowed(const struct rf_context *c, const struct rf_item *it) {
    if (it->node.hard) return "hardware-blocked";
    if (!it->node.soft) return "already-unblocked";
    return c->writable ? "none" : "not-writable";
}
static const struct rf_item *rf_target(const struct rf_snapshot *s, const char *id) {
    for (unsigned i = 0; i < s->count; ++i) if (!strcmp(s->items[i].id, id)) return &s->items[i];
    return NULL;
}
static bool rf_confirmation(const struct rf_context *c, const struct rf_item *it, char out[65]) {
    char basis[192]; (void)snprintf(basis, sizeof basis, "synapse.settings.bluetooth.rfkill.plan/v1|%s|soft=0|%u|%u|%u|%u|%u",
        it->id, it->node.soft, it->node.hard, it->node.reasons, it->node.extended, c->writable);
    return rf_hash(basis, out);
}
static json_object *rf_checked(json_object *o) {
    if (!o) { fputs("system-controls: allocation failure\n", stderr); exit(1); } return o;
}
static void rf_member(json_object *o, const char *key, json_object *v) {
    if (json_object_object_add(o, key, v) < 0) { fputs("system-controls: allocation failure\n", stderr); exit(1); }
}
static void rf_string(json_object *o, const char *key, const char *v) { rf_member(o, key, rf_checked(json_object_new_string(v))); }
static void rf_boolean(json_object *o, const char *key, bool v) { rf_member(o, key, rf_checked(json_object_new_boolean(v))); }
static void rf_states(json_object *o, const struct rf_node *n) {
    if (n) { rf_boolean(o, "softBlocked", n->soft); rf_boolean(o, "hardBlocked", n->hard); }
    else { rf_member(o, "softBlocked", NULL); rf_member(o, "hardBlocked", NULL); }
    rf_string(o, "hardBlockReason", rf_hard_reason(n));
}
static void rf_emit(json_object *o, bool json) {
    if (json) puts(json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
    else {
        puts("Bluetooth radio blocks (kernel model; not BlueZ Powered or Device1.Blocked)");
        struct json_object_iter iter;
        json_object_object_foreachC(o, iter) {
            if (!strcmp(iter.key, "schema") || !strcmp(iter.key, "items")) continue;
            printf("%s: %s\n", iter.key, iter.val ? json_object_get_string(iter.val) : "unknown");
        }
        json_object *items = NULL;
        if (json_object_object_get_ex(o, "items", &items)) {
            for (size_t i = 0; i < json_object_array_length(items); ++i) {
                json_object *row = json_object_array_get_idx(items, i);
                printf("%s\n", json_object_to_json_string_ext(row, JSON_C_TO_STRING_PLAIN));
            }
        }
        puts("Only one Bluetooth software block may be cleared. Hardware blocks cannot be overridden. Existing kernel policies may synchronize even on read; radio activity and reconnections may follow. No power/agent/trust/routing request.");
    }
    json_object_put(o);
}
int sc_rfkill_command(bool inventory, bool apply, const char *id, const char *ack, bool json) {
    struct rf_context c; struct rf_snapshot before;
    bool ready = rf_open(&c, apply) && rf_snapshot(&c, &before);
    if (inventory) {
        if (ready && !before.count) { ready = false; c.reason = "no-devices"; }
        json_object *o = rf_checked(json_object_new_object()), *items = rf_checked(json_object_new_array());
        rf_string(o, "schema", "synapse.settings.bluetooth.rfkill.inventory/v1"); rf_boolean(o, "available", ready); rf_string(o, "reason", c.reason);
        if (ready) for (unsigned i = 0; i < before.count; ++i) {
            const struct rf_item *it = &before.items[i]; const char *reason = rf_allowed(&c, it);
            json_object *row = rf_checked(json_object_new_object());
            rf_string(row, "id", it->id); rf_string(row, "label", it->label); rf_states(row, &it->node);
            rf_boolean(row, "unblockAvailable", !strcmp(reason, "none")); rf_string(row, "reason", reason);
            if (json_object_array_add(items, row) < 0) { fputs("system-controls: allocation failure\n", stderr); exit(1); }
        }
        rf_member(o, "items", items); rf_close(&c); rf_emit(o, json); return ready ? 0 : 3;
    }
    const struct rf_item *it = ready ? rf_target(&before, id) : NULL;
    const struct rf_node *observed = it ? &it->node : NULL;
    const char *status = "unavailable", *reason = c.reason;
    char confirmation[65] = ""; bool attempted = false, applied = false; int code = 3, hold = -1;
    struct rf_snapshot check, after; struct rf_context post = { .fd = -1, .sysfd = -1 };
    if (!ready) { if (apply && !strcmp(reason, "state-conflict")) { status = "conflict"; code = 4; } goto done; }
    if (!it) { reason = "state-conflict"; if (apply) { status = "conflict"; code = 4; } goto done; }
    reason = rf_allowed(&c, it);
    if (strcmp(reason, "none")) goto done;
    if (!rf_confirmation(&c, it, confirmation)) { reason = "backend-error"; goto done; }
    if (!apply) { status = "planned"; code = 0; goto done; }
    status = "conflict"; reason = "state-conflict"; code = 4;
    if (strcmp(confirmation, ack)) goto done;
    c.watching = true; c.target = it->node.index;
    hold = rf_directory(&c, it->node.index); struct stat held, device; bool writable = false;
    if (hold < 0 || fstat(hold, &held) || !rf_stat_equal(&held, &it->identity) || !rf_snapshot(&c, &check)) goto done;
    const struct rf_item *fresh = rf_target(&check, id);
    if (!fresh || fresh->node.serial != it->node.serial || c.lost || strcmp(rf_allowed(&c, fresh), "none") ||
        !rf_device_stat(&device, &writable) || !writable || !rf_stat_equal(&device, &c.device)) goto done;
    // Last event check on the original descriptor. No user-selected type or index.
    if (!rf_drain(&c) || c.lost || !rf_find(&c, c.target) || rf_find(&c, c.target)->serial != it->node.serial) goto done;
    struct rfkill_event request = { .idx = it->node.index, .type = RFKILL_TYPE_BLUETOOTH, .op = RFKILL_OP_CHANGE, .soft = 0, .hard = 0 };
    attempted = true; bool wrote = rf_write(c.fd, &request) == sizeof request;
    status = "uncertain"; code = 1; reason = wrote ? "readback-failed" : "request-failed"; observed = NULL;
    if (rf_open(&post, false) && rf_snapshot(&post, &after) && rf_stat_equal(&post.device, &c.device) && !strcmp(post.boot, c.boot) &&
        rf_drain(&c) && !c.lost) {
        fresh = rf_target(&after, id); const struct rf_node *current = rf_find(&c, c.target);
        if (fresh && current && current->soft == fresh->node.soft && current->hard == fresh->node.hard) {
            observed = &fresh->node;
            applied = wrote && !observed->soft && !observed->hard;
            if (applied) { status = "applied"; reason = "none"; code = 0; }
        }
    }
done:
    if (hold >= 0) close(hold);
    rf_close(&post); rf_close(&c);
    json_object *o = rf_checked(json_object_new_object());
    rf_string(o, "schema", apply ? "synapse.settings.bluetooth.rfkill.result/v1" : "synapse.settings.bluetooth.rfkill.plan/v1");
    rf_string(o, "id", id); rf_string(o, "label", it ? it->label : ""); rf_string(o, "status", status); rf_string(o, "reason", reason);
    rf_boolean(o, "attempted", attempted); rf_boolean(o, "applied", applied); rf_states(o, observed);
    if (!apply) rf_string(o, "confirmation", code == 0 ? confirmation : "");
    rf_emit(o, json); return code;
}

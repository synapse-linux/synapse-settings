// SPDX-License-Identifier: MIT
// Phase 2 Kernel Enforcement Helper for per-session network isolation.
// Builds deterministic, isolated policy-routing tables (52000..52999) + fwmark rules
// + blackhole kill-switch + per-profile nftables cgroupv2 confinement without ever
// modifying the host global routing table (table main / 254).
// Requires CAP_NET_ADMIN for live apply/teardown (checked via /proc/self/status CapEff),
// anti-TOCTOU planSha256 confirmation, and exact acknowledgement token.
// Executes only allowlisted absolute binaries (`ip`, `nft`) via fork+execv (never /bin/sh).

#define _GNU_SOURCE

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <limits.h>
#include <openssl/evp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SYNAPSE_SETTINGS_VERSION
#define SYNAPSE_SETTINGS_VERSION "1.1.0-alpha.1"
#endif

#define KERNEL_SCHEMA "synapse.settings.session-net-kernel/v1"
#define KERNEL_ACK "synapse-settings/session-net-kernel/v1"
#define MAX_OPS 8U
#define MAX_ARGV 12U
#define ARG_LEN 128U
#define MAX_NFT_RULESET 4096U

typedef enum {
    KPROF_VPN = 1,
    KPROF_THUNDERBOLT = 2,
    KPROF_TOR = 3,
    KPROF_WLAN = 4
} kernel_prof_kind;

typedef struct {
    char step[64];
    char tool[8]; /* "ip" or "nft" */
    char status[16];
    char argv[MAX_ARGV][ARG_LEN];
    size_t argc;
    bool stdin_nft; /* pipe nft_ruleset to stdin for `nft -f -` */
} kernel_op;

typedef struct {
    char profile_id[65];
    kernel_prof_kind kind;
    char cgroup_path[128];
    char iface[33];
    char gateway[48];
    char peer_addr[80];
    char socks_host[48];
    uint16_t socks_port;

    unsigned table_id; /* 52000..52999 (never 254/main) */
    unsigned fwmark;   /* 0x5300..0x53FF */
    char fwmark_hex[16];
    unsigned priority; /* 20000..29999 */
    char nft_table[64];
    char nft_ruleset[MAX_NFT_RULESET];

    kernel_op ops[MAX_OPS];
    size_t op_count;
    char plan_sha256[65];
    bool cap_net_admin;
} kernel_plan;

static void copy_trunc(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t len = strnlen(src, cap - 1U);
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static bool valid_slug(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, 65U);
    if (len == 0U || len >= 65U) return false;
    unsigned char c0 = (unsigned char)s[0];
    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9'))) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

static bool valid_iface_chars(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, 33U);
    if (len == 0U || len >= 33U) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

static bool is_vpn_iface(const char *s) {
    if (!valid_iface_chars(s)) return false;
    return strncmp(s, "wg", 2) == 0 || strncmp(s, "tun", 3) == 0 ||
           strncmp(s, "tap", 3) == 0 || strncmp(s, "tailscale", 9) == 0 ||
           strncmp(s, "ppp", 3) == 0;
}

static bool is_tb_iface(const char *s) {
    if (!valid_iface_chars(s)) return false;
    return strncmp(s, "thunderbolt", 11) == 0 || strncmp(s, "tb", 2) == 0 ||
           strncmp(s, "bridge", 6) == 0;
}

static bool is_wlan_iface(const char *s) {
    if (!valid_iface_chars(s)) return false;
    return strncmp(s, "wl", 2) == 0;
}

static bool valid_ipv4_gw(const char *addr) {
    if (!addr || !*addr) return true;
    struct in_addr v4;
    return inet_pton(AF_INET, addr, &v4) == 1 && v4.s_addr != 0;
}

static bool valid_cgroup_rel(const char *p) {
    if (!p) return false;
    size_t len = strnlen(p, 128U);
    if (len == 0U || len >= 128U || p[0] == '/' || p[len - 1U] == '/') return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)p[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '/';
        if (!ok) return false;
        if (c == '.' && i + 1U < len && p[i + 1U] == '.') return false;
        if (c == '/' && i + 1U < len && p[i + 1U] == '/') return false;
    }
    return true;
}

static bool valid_tb_peer(const char *addr) {
    if (!addr || !*addr) return true;
    struct in_addr v4;
    if (inet_pton(AF_INET, addr, &v4) == 1) {
        const uint8_t *b = (const uint8_t *)&v4.s_addr;
        return b[0] == 169U && b[1] == 254U;
    }
    const char *pct = strchr(addr, '%');
    if (!pct || pct == addr || !valid_iface_chars(pct + 1)) return false;
    char ip[64];
    size_t n = (size_t)(pct - addr);
    if (n >= sizeof(ip)) return false;
    memcpy(ip, addr, n);
    ip[n] = '\0';
    struct in6_addr v6;
    if (inet_pton(AF_INET6, ip, &v6) != 1) return false;
    return v6.s6_addr[0] == 0xFEU && (v6.s6_addr[1] & 0xC0U) == 0x80U;
}

static bool valid_hex64(const char *s) {
    if (!s || strnlen(s, 65U) != 64U) return false;
    for (size_t i = 0U; i < 64U; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static bool sha256_bytes(const void *data, size_t len, unsigned char out[32], char hex_out[65]) {
    unsigned int dlen = 0U;
    if (EVP_Digest(data, len, out, &dlen, EVP_sha256(), NULL) != 1 || dlen != 32U) return false;
    if (hex_out) {
        static const char hex[] = "0123456789abcdef";
        for (size_t i = 0U; i < 32U; ++i) {
            hex_out[i * 2U] = hex[(out[i] >> 4) & 0x0FU];
            hex_out[i * 2U + 1U] = hex[out[i] & 0x0FU];
        }
        hex_out[64] = '\0';
    }
    return true;
}

static const char *kind_str(kernel_prof_kind k) {
    switch (k) {
    case KPROF_VPN: return "vpn";
    case KPROF_THUNDERBOLT: return "thunderbolt";
    case KPROF_TOR: return "tor";
    case KPROF_WLAN: return "wlan";
    default: return "vpn";
    }
}

/* Check Linux CAP_NET_ADMIN (bit 12) in /proc/self/status CapEff. */
static bool has_cap_net_admin(void) {
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *sim = getenv("SYNAPSE_SETTINGS_TEST_CAP_NET_ADMIN");
    if (sim && strcmp(sim, "1") == 0) return true;
    if (sim && strcmp(sim, "0") == 0) return false;
#endif
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return false;
    char line[256];
    bool cap = false;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "CapEff:", 7) == 0) {
            unsigned long long mask = strtoull(line + 7, NULL, 16);
            cap = ((mask & (1ULL << 12)) != 0ULL);
            break;
        }
    }
    fclose(f);
    return cap;
}

static bool resolve_allowlisted_tool(const char *tool, char *out, size_t cap) {
    if (!tool || (strcmp(tool, "ip") != 0 && strcmp(tool, "nft") != 0)) return false;
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *override = getenv("SYNAPSE_SETTINGS_TEST_KERNEL_BIN_DIR");
    if (override && override[0] == '/') {
        int n = snprintf(out, cap, "%s/%s", override, tool);
        return n > 0 && (size_t)n < cap && access(out, X_OK) == 0;
    }
#endif
    static const char *const dirs[] = {"/usr/bin", "/usr/sbin", "/sbin", "/bin"};
    for (size_t i = 0U; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        int n = snprintf(out, cap, "%s/%s", dirs[i], tool);
        if (n > 0 && (size_t)n < cap && access(out, X_OK) == 0) return true;
    }
    return false;
}

static kernel_op *add_op(kernel_plan *p, const char *step, const char *tool, bool stdin_nft) {
    if (p->op_count >= MAX_OPS) return NULL;
    kernel_op *op = &p->ops[p->op_count++];
    memset(op, 0, sizeof(*op));
    copy_trunc(op->step, sizeof(op->step), step);
    copy_trunc(op->tool, sizeof(op->tool), tool);
    copy_trunc(op->status, sizeof(op->status), "planned");
    op->stdin_nft = stdin_nft;
    return op;
}

static void op_arg(kernel_op *op, const char *arg) {
    if (!op || !arg || op->argc >= MAX_ARGV) return;
    copy_trunc(op->argv[op->argc++], ARG_LEN, arg);
}

static unsigned cgroup_level(const char *rel) {
    unsigned level = 1U;
    for (const char *c = rel; *c; ++c) {
        if (*c == '/') level++;
    }
    return level;
}

static int build_kernel_plan(kernel_plan *p, bool teardown) {
    unsigned char digest[32];
    if (!sha256_bytes(p->profile_id, strlen(p->profile_id), digest, NULL)) return -1;

    uint16_t slot = (uint16_t)(((unsigned)digest[0] << 8) | digest[1]);
    p->table_id = 52000U + (slot % 1000U);     /* isolated table: NEVER 254 (main) */
    p->fwmark = 0x5300U + (digest[2] & 0xFFU); /* dedicated Synapse fwmark range */
    snprintf(p->fwmark_hex, sizeof(p->fwmark_hex), "0x%04x", p->fwmark);
    p->priority = 20000U + ((slot % 1000U) * 2U);

    char safe_tbl[40];
    size_t w = 0U;
    for (size_t i = 0U; p->profile_id[i] && w < 32U; ++i) {
        char c = p->profile_id[i];
        safe_tbl[w++] = (c == '-') ? '_' : c;
    }
    safe_tbl[w] = '\0';
    snprintf(p->nft_table, sizeof(p->nft_table), "synapse_snet_%s", safe_tbl);

    char tbl_s[16], prio_s[16], kill_prio_s[16];
    snprintf(tbl_s, sizeof(tbl_s), "%u", p->table_id);
    snprintf(prio_s, sizeof(prio_s), "%u", p->priority);
    snprintf(kill_prio_s, sizeof(kill_prio_s), "%u", p->priority + 1U);

    p->op_count = 0U;
    p->nft_ruleset[0] = '\0';
    p->cap_net_admin = has_cap_net_admin();

    if (teardown) {
        if (p->kind == KPROF_VPN || p->kind == KPROF_THUNDERBOLT || p->kind == KPROF_WLAN) {
            kernel_op *r1 = add_op(p, "delete-policy-rule", "ip", false);
            op_arg(r1, "ip"); op_arg(r1, "rule"); op_arg(r1, "del");
            op_arg(r1, "fwmark"); op_arg(r1, p->fwmark_hex);
            op_arg(r1, "lookup"); op_arg(r1, tbl_s);
            op_arg(r1, "priority"); op_arg(r1, prio_s);

            kernel_op *r2 = add_op(p, "delete-killswitch-rule", "ip", false);
            op_arg(r2, "ip"); op_arg(r2, "rule"); op_arg(r2, "del");
            op_arg(r2, "fwmark"); op_arg(r2, p->fwmark_hex);
            op_arg(r2, "blackhole"); op_arg(r2, "priority"); op_arg(r2, kill_prio_s);

            kernel_op *r3 = add_op(p, "flush-isolated-table", "ip", false);
            op_arg(r3, "ip"); op_arg(r3, "route"); op_arg(r3, "flush");
            op_arg(r3, "table"); op_arg(r3, tbl_s);
        }
        kernel_op *rn = add_op(p, "delete-nft-table", "nft", false);
        op_arg(rn, "nft"); op_arg(rn, "delete"); op_arg(rn, "table");
        op_arg(rn, "inet"); op_arg(rn, p->nft_table);
    } else {
        unsigned lvl = cgroup_level(p->cgroup_path);
        if (p->kind == KPROF_VPN) {
            kernel_op *o1 = add_op(p, "install-isolated-vpn-route", "ip", false);
            op_arg(o1, "ip"); op_arg(o1, "route"); op_arg(o1, "replace");
            op_arg(o1, "default"); op_arg(o1, "dev"); op_arg(o1, p->iface);
            op_arg(o1, "table"); op_arg(o1, tbl_s);

            kernel_op *o2 = add_op(p, "install-fwmark-rule", "ip", false);
            op_arg(o2, "ip"); op_arg(o2, "rule"); op_arg(o2, "add");
            op_arg(o2, "fwmark"); op_arg(o2, p->fwmark_hex);
            op_arg(o2, "lookup"); op_arg(o2, tbl_s);
            op_arg(o2, "priority"); op_arg(o2, prio_s);

            kernel_op *o3 = add_op(p, "install-blackhole-killswitch", "ip", false);
            op_arg(o3, "ip"); op_arg(o3, "rule"); op_arg(o3, "add");
            op_arg(o3, "fwmark"); op_arg(o3, p->fwmark_hex);
            op_arg(o3, "blackhole"); op_arg(o3, "priority"); op_arg(o3, kill_prio_s);

            snprintf(p->nft_ruleset, sizeof(p->nft_ruleset),
                     "table inet %s {\n"
                     "  chain route_mark {\n"
                     "    type route hook output priority mangle; policy accept;\n"
                     "    socket cgroupv2 level %u \"%s\" meta mark set %s\n"
                     "  }\n"
                     "  chain killswitch {\n"
                     "    type filter hook output priority filter; policy accept;\n"
                     "    meta mark %s oifname \"lo\" accept\n"
                     "    meta mark %s oifname != \"%s\" drop\n"
                     "  }\n"
                     "}\n",
                     p->nft_table, lvl, p->cgroup_path, p->fwmark_hex,
                     p->fwmark_hex, p->fwmark_hex, p->iface);

            kernel_op *o4 = add_op(p, "install-nft-cgroup-killswitch", "nft", true);
            op_arg(o4, "nft"); op_arg(o4, "-f"); op_arg(o4, "-");
        } else if (p->kind == KPROF_THUNDERBOLT) {
            const char *dest = p->peer_addr[0] ? p->peer_addr : "169.254.0.0/16";
            bool is_v6 = (strchr(dest, ':') != NULL);
            char clean_dest[80];
            copy_trunc(clean_dest, sizeof(clean_dest), dest);
            char *pct = strchr(clean_dest, '%');
            if (pct) *pct = '\0';

            kernel_op *o1 = add_op(p, "install-isolated-tb-route", "ip", false);
            op_arg(o1, "ip");
            if (is_v6) op_arg(o1, "-6");
            op_arg(o1, "route"); op_arg(o1, "replace");
            op_arg(o1, clean_dest); op_arg(o1, "dev"); op_arg(o1, p->iface);
            op_arg(o1, "table"); op_arg(o1, tbl_s);

            kernel_op *o2 = add_op(p, "install-fwmark-rule", "ip", false);
            op_arg(o2, "ip");
            if (is_v6) op_arg(o2, "-6");
            op_arg(o2, "rule"); op_arg(o2, "add");
            op_arg(o2, "fwmark"); op_arg(o2, p->fwmark_hex);
            op_arg(o2, "lookup"); op_arg(o2, tbl_s);
            op_arg(o2, "priority"); op_arg(o2, prio_s);

            kernel_op *o3 = add_op(p, "install-blackhole-killswitch", "ip", false);
            op_arg(o3, "ip");
            if (is_v6) op_arg(o3, "-6");
            op_arg(o3, "rule"); op_arg(o3, "add");
            op_arg(o3, "fwmark"); op_arg(o3, p->fwmark_hex);
            op_arg(o3, "blackhole"); op_arg(o3, "priority"); op_arg(o3, kill_prio_s);

            snprintf(p->nft_ruleset, sizeof(p->nft_ruleset),
                     "table inet %s {\n"
                     "  chain route_mark {\n"
                     "    type route hook output priority mangle; policy accept;\n"
                     "    socket cgroupv2 level %u \"%s\" meta mark set %s\n"
                     "  }\n"
                     "  chain killswitch {\n"
                     "    type filter hook output priority filter; policy accept;\n"
                     "    meta mark %s oifname != \"%s\" drop\n"
                     "  }\n"
                     "}\n",
                     p->nft_table, lvl, p->cgroup_path, p->fwmark_hex,
                     p->fwmark_hex, p->iface);

            kernel_op *o4 = add_op(p, "install-nft-tb-confinement", "nft", true);
            op_arg(o4, "nft"); op_arg(o4, "-f"); op_arg(o4, "-");
        } else if (p->kind == KPROF_TOR) {
            bool is_v6 = (strcmp(p->socks_host, "::1") == 0);
            snprintf(p->nft_ruleset, sizeof(p->nft_ruleset),
                     "table inet %s {\n"
                     "  chain tor_killswitch {\n"
                     "    type filter hook output priority filter; policy accept;\n"
                     "    socket cgroupv2 level %u \"%s\" oifname \"lo\" %s daddr %s tcp dport %u accept\n"
                     "    socket cgroupv2 level %u \"%s\" drop\n"
                     "  }\n"
                     "}\n",
                     p->nft_table, lvl, p->cgroup_path,
                     is_v6 ? "ip6" : "ip", p->socks_host, (unsigned)p->socks_port,
                     lvl, p->cgroup_path);

            kernel_op *o1 = add_op(p, "install-nft-tor-killswitch", "nft", true);
            op_arg(o1, "nft"); op_arg(o1, "-f"); op_arg(o1, "-");
        } else if (p->kind == KPROF_WLAN) {
            kernel_op *o1 = add_op(p, "install-isolated-wlan-route", "ip", false);
            op_arg(o1, "ip"); op_arg(o1, "route"); op_arg(o1, "replace");
            op_arg(o1, "default");
            if (p->gateway[0]) {
                op_arg(o1, "via"); op_arg(o1, p->gateway);
            }
            op_arg(o1, "dev"); op_arg(o1, p->iface);
            if (p->gateway[0]) op_arg(o1, "onlink");
            op_arg(o1, "table"); op_arg(o1, tbl_s);

            kernel_op *o2 = add_op(p, "install-fwmark-rule", "ip", false);
            op_arg(o2, "ip"); op_arg(o2, "rule"); op_arg(o2, "add");
            op_arg(o2, "fwmark"); op_arg(o2, p->fwmark_hex);
            op_arg(o2, "lookup"); op_arg(o2, tbl_s);
            op_arg(o2, "priority"); op_arg(o2, prio_s);

            kernel_op *o3 = add_op(p, "install-blackhole-killswitch", "ip", false);
            op_arg(o3, "ip"); op_arg(o3, "rule"); op_arg(o3, "add");
            op_arg(o3, "fwmark"); op_arg(o3, p->fwmark_hex);
            op_arg(o3, "blackhole"); op_arg(o3, "priority"); op_arg(o3, kill_prio_s);

            snprintf(p->nft_ruleset, sizeof(p->nft_ruleset),
                     "table inet %s {\n"
                     "  chain route_mark {\n"
                     "    type route hook output priority mangle; policy accept;\n"
                     "    socket cgroupv2 level %u \"%s\" meta mark set %s\n"
                     "  }\n"
                     "  chain killswitch {\n"
                     "    type filter hook output priority filter; policy accept;\n"
                     "    meta mark %s oifname \"lo\" accept\n"
                     "    meta mark %s oifname != \"%s\" drop\n"
                     "  }\n"
                     "}\n",
                     p->nft_table, lvl, p->cgroup_path, p->fwmark_hex,
                     p->fwmark_hex, p->fwmark_hex, p->iface);

            kernel_op *o4 = add_op(p, "install-nft-wlan-killswitch", "nft", true);
            op_arg(o4, "nft"); op_arg(o4, "-f"); op_arg(o4, "-");
        }
    }

    /* Compute deterministic anti-TOCTOU planSha256 over all planned ops and ruleset */
    char hash_in[8192];
    size_t pos = (size_t)snprintf(hash_in, sizeof(hash_in),
                                  "v1|%s|%s|%s|%s|%u|%s|%u|%s|%s\n",
                                  teardown ? "teardown" : "apply",
                                  p->profile_id, kind_str(p->kind), p->cgroup_path,
                                  p->table_id, p->fwmark_hex, p->priority, p->nft_table,
                                  p->nft_ruleset);
    for (size_t i = 0U; i < p->op_count && pos < sizeof(hash_in) - 1U; ++i) {
        for (size_t k = 0U; k < p->ops[i].argc && pos < sizeof(hash_in) - 1U; ++k) {
            int added = snprintf(hash_in + pos, sizeof(hash_in) - pos, "%s ", p->ops[i].argv[k]);
            if (added > 0) pos += (size_t)added;
        }
        if (pos < sizeof(hash_in) - 1U) hash_in[pos++] = '\n';
    }
    hash_in[pos < sizeof(hash_in) ? pos : sizeof(hash_in) - 1U] = '\0';
    unsigned char plan_digest[32];
    if (!sha256_bytes(hash_in, strlen(hash_in), plan_digest, p->plan_sha256)) return -1;
    return 0;
}

static int exec_op(const kernel_op *op, const char *nft_ruleset) {
    char bin_path[PATH_MAX];
    if (!resolve_allowlisted_tool(op->tool, bin_path, sizeof(bin_path))) return -1;

    int pipefd[2] = {-1, -1};
    if (op->stdin_nft && pipe(pipefd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        if (pipefd[0] >= 0) { close(pipefd[0]); close(pipefd[1]); }
        return -1;
    }
    if (pid == 0) {
        if (op->stdin_nft) {
            (void)dup2(pipefd[0], STDIN_FILENO);
            close(pipefd[0]);
            close(pipefd[1]);
        } else {
            int dn = open("/dev/null", O_RDONLY);
            if (dn >= 0) { (void)dup2(dn, STDIN_FILENO); if (dn > 2) close(dn); }
        }
        int dn_out = open("/dev/null", O_WRONLY);
        if (dn_out >= 0) {
            (void)dup2(dn_out, STDOUT_FILENO);
            (void)dup2(dn_out, STDERR_FILENO);
            if (dn_out > 2) close(dn_out);
        }
        char *exec_argv[MAX_ARGV + 1U];
        for (size_t i = 0U; i < op->argc; ++i) exec_argv[i] = (char *)op->argv[i];
        exec_argv[op->argc] = NULL;
        execv(bin_path, exec_argv);
        _exit(127);
    }

    if (op->stdin_nft) {
        close(pipefd[0]);
        if (nft_ruleset && *nft_ruleset) {
            size_t len = strlen(nft_ruleset), off = 0U;
            while (off < len) {
                ssize_t w = write(pipefd[1], nft_ruleset + off, len - off);
                if (w < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                off += (size_t)w;
            }
        }
        close(pipefd[1]);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static void print_plan(const kernel_plan *p, const char *op_name, const char *status,
                       const char *reason, bool dry_run, bool json_fmt) {
    if (!json_fmt) {
        printf("kernel-helper: op=%s status=%s profile=%s kind=%s table=%u fwmark=%s prio=%u cap_net_admin=%s main_table_untouched=true\n",
               op_name, status, p->profile_id, kind_str(p->kind),
               p->table_id, p->fwmark_hex, p->priority, p->cap_net_admin ? "true" : "false");
        if (reason && *reason) printf("  reason: %s\n", reason);
        printf("  planSha256: %s\n", p->plan_sha256);
        for (size_t i = 0U; i < p->op_count; ++i) {
            printf("  - [%s] %s:", p->ops[i].status, p->ops[i].step);
            for (size_t k = 0U; k < p->ops[i].argc; ++k) printf(" %s", p->ops[i].argv[k]);
            fputc('\n', stdout);
        }
        return;
    }

    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(KERNEL_SCHEMA));
    json_object_object_add(root, "operation", json_object_new_string(op_name));
    json_object_object_add(root, "status", json_object_new_string(status));
    if (reason && *reason) json_object_object_add(root, "reason", json_object_new_string(reason));
    json_object_object_add(root, "profileId", json_object_new_string(p->profile_id));
    json_object_object_add(root, "profileKind", json_object_new_string(kind_str(p->kind)));
    json_object_object_add(root, "cgroupPath", json_object_new_string(p->cgroup_path));
    json_object_object_add(root, "tableId", json_object_new_int((int)p->table_id));
    json_object_object_add(root, "fwmark", json_object_new_string(p->fwmark_hex));
    json_object_object_add(root, "priority", json_object_new_int((int)p->priority));
    json_object_object_add(root, "nftTable", json_object_new_string(p->nft_table));
    json_object_object_add(root, "touchesGlobalMainTable", json_object_new_boolean(false));
    json_object_object_add(root, "capNetAdminPresent", json_object_new_boolean(p->cap_net_admin));
    json_object_object_add(root, "dryRun", json_object_new_boolean(dry_run));
    json_object_object_add(root, "planSha256", json_object_new_string(p->plan_sha256));
    if (p->nft_ruleset[0]) json_object_object_add(root, "nftRuleset", json_object_new_string(p->nft_ruleset));

    json_object *arr = json_object_new_array();
    for (size_t i = 0U; i < p->op_count; ++i) {
        json_object *item = json_object_new_object();
        json_object_object_add(item, "step", json_object_new_string(p->ops[i].step));
        json_object_object_add(item, "tool", json_object_new_string(p->ops[i].tool));
        json_object_object_add(item, "status", json_object_new_string(p->ops[i].status));
        json_object *argv_a = json_object_new_array();
        for (size_t k = 0U; k < p->ops[i].argc; ++k)
            json_object_array_add(argv_a, json_object_new_string(p->ops[i].argv[k]));
        json_object_object_add(item, "argv", argv_a);
        json_object_array_add(arr, item);
    }
    json_object_object_add(root, "operations", arr);

    const char *txt = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (txt) printf("%s\n", txt);
    json_object_put(root);
}

static void usage(FILE *out) {
    fputs("Usage:\n"
          "  synapse-session-net-helper <plan|apply|teardown> --profile ID --kind vpn|thunderbolt|tor|wlan \\\n"
          "    --cgroup REL_CGROUP [--interface IFACE] [--gateway IPV4] [--peer ADDR] [--socks-host 127.0.0.1|::1] [--socks-port PORT] \\\n"
          "    [--dry-run] [--confirm SHA256 --ack synapse-settings/session-net-kernel/v1] [--format text|json]\n",
          out);
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        puts("synapse-session-net-helper " SYNAPSE_SETTINGS_VERSION);
        return 0;
    }
    if (argc < 2 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        usage(argc < 2 ? stderr : stdout);
        return argc < 2 ? 2 : 0;
    }

    const char *op = argv[1];
    bool is_plan = strcmp(op, "plan") == 0;
    bool is_apply = strcmp(op, "apply") == 0;
    bool is_teardown = strcmp(op, "teardown") == 0;
    if (!is_plan && !is_apply && !is_teardown) {
        usage(stderr);
        return 2;
    }

    kernel_plan *p = calloc(1U, sizeof(*p));
    if (!p) return 1;
    copy_trunc(p->socks_host, sizeof(p->socks_host), "127.0.0.1");
    p->socks_port = 9050U;

    const char *kind_s = NULL, *confirm = NULL, *ack = NULL;
    bool dry_run = false, json_fmt = false;

    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) copy_trunc(p->profile_id, sizeof(p->profile_id), argv[++i]);
        else if (strcmp(argv[i], "--kind") == 0 && i + 1 < argc) kind_s = argv[++i];
        else if (strcmp(argv[i], "--cgroup") == 0 && i + 1 < argc) copy_trunc(p->cgroup_path, sizeof(p->cgroup_path), argv[++i]);
        else if (strcmp(argv[i], "--interface") == 0 && i + 1 < argc) copy_trunc(p->iface, sizeof(p->iface), argv[++i]);
        else if (strcmp(argv[i], "--gateway") == 0 && i + 1 < argc) copy_trunc(p->gateway, sizeof(p->gateway), argv[++i]);
        else if (strcmp(argv[i], "--peer") == 0 && i + 1 < argc) copy_trunc(p->peer_addr, sizeof(p->peer_addr), argv[++i]);
        else if (strcmp(argv[i], "--socks-host") == 0 && i + 1 < argc) copy_trunc(p->socks_host, sizeof(p->socks_host), argv[++i]);
        else if (strcmp(argv[i], "--socks-port") == 0 && i + 1 < argc) {
            unsigned long v = strtoul(argv[++i], NULL, 10);
            if (v < 1UL || v > 65535UL) { free(p); usage(stderr); return 2; }
            p->socks_port = (uint16_t)v;
        } else if (strcmp(argv[i], "--dry-run") == 0) dry_run = true;
        else if (strcmp(argv[i], "--confirm") == 0 && i + 1 < argc) confirm = argv[++i];
        else if (strcmp(argv[i], "--ack") == 0 && i + 1 < argc) ack = argv[++i];
        else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            const char *f = argv[++i];
            if (strcmp(f, "json") == 0) json_fmt = true;
            else if (strcmp(f, "text") == 0) json_fmt = false;
            else { free(p); usage(stderr); return 2; }
        } else {
            free(p);
            usage(stderr);
            return 2;
        }
    }

    if (!valid_slug(p->profile_id) || !kind_s || !valid_cgroup_rel(p->cgroup_path)) {
        free(p);
        fputs("synapse-session-net-helper: invalid --profile, --kind, or --cgroup\n", stderr);
        return 2;
    }
    if (strcmp(kind_s, "vpn") == 0) {
        p->kind = KPROF_VPN;
        if (!is_vpn_iface(p->iface)) {
            free(p);
            fputs("synapse-session-net-helper: vpn requires valid --interface (wg*/tun*/tap*/tailscale*/ppp*)\n", stderr);
            return 2;
        }
    } else if (strcmp(kind_s, "thunderbolt") == 0) {
        p->kind = KPROF_THUNDERBOLT;
        if (!is_tb_iface(p->iface) || !valid_tb_peer(p->peer_addr)) {
            free(p);
            fputs("synapse-session-net-helper: thunderbolt requires valid --interface and link-local --peer\n", stderr);
            return 2;
        }
    } else if (strcmp(kind_s, "tor") == 0) {
        p->kind = KPROF_TOR;
        if (strcmp(p->socks_host, "127.0.0.1") != 0 && strcmp(p->socks_host, "::1") != 0) {
            free(p);
            fputs("synapse-session-net-helper: tor requires loopback --socks-host (127.0.0.1 or ::1)\n", stderr);
            return 2;
        }
    } else if (strcmp(kind_s, "wlan") == 0) {
        p->kind = KPROF_WLAN;
        if (!is_wlan_iface(p->iface) || !valid_ipv4_gw(p->gateway)) {
            free(p);
            fputs("synapse-session-net-helper: wlan requires valid --interface (wl*) and optional IPv4 --gateway\n", stderr);
            return 2;
        }
    } else {
        free(p);
        fputs("synapse-session-net-helper: unsupported --kind\n", stderr);
        return 2;
    }

    if (build_kernel_plan(p, is_teardown) != 0) {
        free(p);
        return 1;
    }

    if (is_plan) {
        print_plan(p, "plan", "planned", NULL, false, json_fmt);
        free(p);
        return 0;
    }

    if (dry_run) {
        for (size_t i = 0U; i < p->op_count; ++i)
            copy_trunc(p->ops[i].status, sizeof(p->ops[i].status), "dry-run");
        print_plan(p, op, "dry-run", NULL, true, json_fmt);
        free(p);
        return 0;
    }

    if (!ack || strcmp(ack, KERNEL_ACK) != 0) {
        print_plan(p, op, "rejected", "missing-or-invalid-ack", false, json_fmt);
        free(p);
        return 2;
    }
    if (!valid_hex64(confirm) || strcmp(confirm, p->plan_sha256) != 0) {
        print_plan(p, op, "rejected", "plan-sha256-mismatch", false, json_fmt);
        free(p);
        return 2;
    }
    if (!p->cap_net_admin) {
        print_plan(p, op, "rejected", "cap-net-admin-required", false, json_fmt);
        free(p);
        return 4;
    }

    bool all_ok = true;
    for (size_t i = 0U; i < p->op_count; ++i) {
        if (exec_op(&p->ops[i], p->ops[i].stdin_nft ? p->nft_ruleset : NULL) == 0) {
            copy_trunc(p->ops[i].status, sizeof(p->ops[i].status), "applied");
        } else {
            copy_trunc(p->ops[i].status, sizeof(p->ops[i].status), "failed");
            all_ok = false;
            break;
        }
    }

    print_plan(p, op, all_ok ? (is_teardown ? "torn-down" : "applied") : "error",
               all_ok ? NULL : "kernel-tool-failed", false, json_fmt);
    free(p);
    return all_ok ? 0 : 1;
}

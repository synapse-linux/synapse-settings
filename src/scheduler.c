// SPDX-License-Identifier: MIT
// Bounded C11 mediation layer in synapse-settings for /usr/bin/synapse-scheduler.
// Enforces fixed-argv direct execve, bounded stdout/time, strict JSON contract
// validation against synapse.scheduler.scx/v1, and explicit ack on apply.

#define _GNU_SOURCE

#include "settings_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SCHEDULER_SCHEMA "synapse.scheduler.scx/v1"
#define SCHEDULER_ACK "synapse-settings/scheduler-scx/v1"
#define PROD_SCHEDULER_BIN "/usr/bin/synapse-scheduler"
#define SCHEDULER_OUTPUT_LIMIT 65536U
#define SCHEDULER_TIMEOUT_MS 5000

static const char *resolve_scheduler_bin(void) {
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
    const char *env = getenv("SYNAPSE_SETTINGS_TEST_SCHEDULER_BIN");
    if (env != NULL && env[0] == '/') return env;
#endif
    return PROD_SCHEDULER_BIN;
}

static bool is_valid_preset(const char *s) {
    if (s == NULL) return false;
    return strcmp(s, "default-kernel") == 0 ||
           strcmp(s, "desktop-interactive") == 0 ||
           strcmp(s, "low-power-mobile") == 0 ||
           strcmp(s, "local-ai-unified") == 0;
}

static bool is_valid_hex64(const char *s) {
    if (s == NULL || strnlen(s, 65U) != 64U) return false;
    for (size_t i = 0; i < 64U; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static int64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}

static void emit_fallback(const char *operation, const char *status,
                          const char *diagnostic, bool json_fmt) {
    struct utsname uts;
    const char *release = "unknown";
    const char *arch = "x86_64";
    if (uname(&uts) == 0) {
        release = uts.release;
        if (strcmp(uts.machine, "aarch64") == 0) arch = "aarch64";
    }
    if (!json_fmt) {
        printf("synapse-settings scheduler %s: %s\n", operation, status);
        printf("  kernel: %s (%s)\n", release, arch);
        printf("  diagnostic: %s\n", diagnostic);
        return;
    }
    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(SCHEDULER_SCHEMA));
    json_object_object_add(root, "operation", json_object_new_string(operation));
    json_object_object_add(root, "status", json_object_new_string(status));

    json_object *kobj = json_object_new_object();
    json_object_object_add(kobj, "release", json_object_new_string(release));
    json_object_object_add(kobj, "architecture", json_object_new_string(arch));
    json_object_object_add(kobj, "layerId", NULL);
    json_object_object_add(kobj, "variant", NULL);
    json_object_object_add(root, "kernel", kobj);

    json_object *sobj = json_object_new_object();
    json_object_object_add(sobj, "supported", json_object_new_boolean(false));
    json_object_object_add(sobj, "state", json_object_new_string("unsupported"));
    json_object_object_add(sobj, "ops", NULL);
    json_object_object_add(sobj, "scxLoaderAvailable", json_object_new_boolean(false));
    json_object_object_add(sobj, "activePreset", json_object_new_string("unknown"));
    json_object_object_add(sobj, "availableSchedulers", json_object_new_array());
    json_object_object_add(root, "schedExt", sobj);
    json_object_object_add(root, "diagnostic", json_object_new_string(diagnostic));

    const char *text = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (text != NULL) printf("%s\n", text);
    json_object_put(root);
}

static bool validate_backend_json(json_object *doc, const char *expected_op) {
    if (doc == NULL || !json_object_is_type(doc, json_type_object)) return false;
    json_object *schema = NULL, *op = NULL, *st = NULL, *kobj = NULL, *sobj = NULL;
    if (!json_object_object_get_ex(doc, "schema", &schema) ||
        !json_object_is_type(schema, json_type_string) ||
        strcmp(json_object_get_string(schema), SCHEDULER_SCHEMA) != 0)
        return false;
    if (!json_object_object_get_ex(doc, "operation", &op) ||
        !json_object_is_type(op, json_type_string) ||
        strcmp(json_object_get_string(op), expected_op) != 0)
        return false;
    if (!json_object_object_get_ex(doc, "status", &st) ||
        !json_object_is_type(st, json_type_string))
        return false;
    const char *status_str = json_object_get_string(st);
    bool valid_status = strcmp(status_str, "ok") == 0 ||
                        strcmp(status_str, "planned") == 0 ||
                        strcmp(status_str, "applied") == 0 ||
                        strcmp(status_str, "unsupported") == 0 ||
                        strcmp(status_str, "unavailable") == 0 ||
                        strcmp(status_str, "rejected") == 0;
    if (!valid_status) return false;
    if (!json_object_object_get_ex(doc, "kernel", &kobj) ||
        !json_object_is_type(kobj, json_type_object))
        return false;
    if (!json_object_object_get_ex(doc, "schedExt", &sobj) ||
        !json_object_is_type(sobj, json_type_object))
        return false;
    json_object *rel = NULL, *arch = NULL, *sup = NULL, *sstate = NULL, *avail = NULL;
    if (!json_object_object_get_ex(kobj, "release", &rel) ||
        !json_object_is_type(rel, json_type_string) ||
        !json_object_object_get_ex(kobj, "architecture", &arch) ||
        !json_object_is_type(arch, json_type_string))
        return false;
    if (!json_object_object_get_ex(sobj, "supported", &sup) ||
        !json_object_is_type(sup, json_type_boolean) ||
        !json_object_object_get_ex(sobj, "state", &sstate) ||
        !json_object_is_type(sstate, json_type_string) ||
        !json_object_object_get_ex(sobj, "availableSchedulers", &avail) ||
        !json_object_is_type(avail, json_type_array))
        return false;
    return true;
}

static void print_validated_text(json_object *doc) {
    json_object *op = NULL, *st = NULL, *kobj = NULL, *sobj = NULL, *pobj = NULL, *diag = NULL;
    json_object_object_get_ex(doc, "operation", &op);
    json_object_object_get_ex(doc, "status", &st);
    json_object_object_get_ex(doc, "kernel", &kobj);
    json_object_object_get_ex(doc, "schedExt", &sobj);
    printf("synapse-settings scheduler %s: %s\n",
           json_object_get_string(op), json_object_get_string(st));

    json_object *rel = NULL, *arch = NULL, *lid = NULL;
    json_object_object_get_ex(kobj, "release", &rel);
    json_object_object_get_ex(kobj, "architecture", &arch);
    printf("  kernel: %s (%s)\n", json_object_get_string(rel), json_object_get_string(arch));
    if (json_object_object_get_ex(kobj, "layerId", &lid) && lid != NULL &&
        json_object_is_type(lid, json_type_string)) {
        printf("  kernel_layer: %s\n", json_object_get_string(lid));
    }

    json_object *sstate = NULL, *ops = NULL, *preset = NULL;
    json_object_object_get_ex(sobj, "state", &sstate);
    json_object_object_get_ex(sobj, "activePreset", &preset);
    printf("  sched_ext: %s (preset=%s)\n",
           json_object_get_string(sstate),
           preset != NULL ? json_object_get_string(preset) : "unknown");
    if (json_object_object_get_ex(sobj, "ops", &ops) && ops != NULL &&
        json_object_is_type(ops, json_type_string)) {
        printf("  active_ops: %s\n", json_object_get_string(ops));
    }

    if (json_object_object_get_ex(doc, "plan", &pobj) && pobj != NULL &&
        json_object_is_type(pobj, json_type_object)) {
        json_object *pp = NULL, *pm = NULL, *psha = NULL;
        json_object_object_get_ex(pobj, "preset", &pp);
        json_object_object_get_ex(pobj, "mode", &pm);
        json_object_object_get_ex(pobj, "planSha256", &psha);
        printf("  plan: preset=%s mode=%s sha256=%s\n",
               pp ? json_object_get_string(pp) : "",
               pm ? json_object_get_string(pm) : "",
               psha ? json_object_get_string(psha) : "");
    }
    if (json_object_object_get_ex(doc, "diagnostic", &diag) && diag != NULL &&
        json_object_is_type(diag, json_type_string)) {
        printf("  diagnostic: %s\n", json_object_get_string(diag));
    }
}

static int run_scheduler_backend(const char *bin_path, char *const argv[],
                                 char **out_buf, size_t *out_len,
                                 bool *timed_out, bool *overflowed) {
    *out_buf = NULL;
    *out_len = 0U;
    *timed_out = false;
    *overflowed = false;

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    if (pid == 0) {
        (void)setpgid(0, 0);
        (void)prctl(PR_SET_PDEATHSIG, SIGKILL);
        int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        (void)dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);

        char *envp[10];
        size_t envc = 0U;
        envp[envc++] = "PATH=/usr/bin:/bin";
        envp[envc++] = "LC_ALL=C";
        envp[envc++] = "LANG=C";
#ifdef SYNAPSE_SETTINGS_TEST_HOOKS
        static const char *const pass_vars[] = {
            "SYNAPSE_SCHED_TEST_SYSFS",
            "SYNAPSE_SCHED_TEST_SCXCTL",
            "SYNAPSE_SCHED_TEST_BINDIR",
            "SYNAPSE_SCHED_TEST_LOCK",
            "SYNAPSE_SCHED_TEST_TIMEOUT_MS",
        };
        char env_storage[5][512];
        for (size_t i = 0; i < 5U; ++i) {
            const char *v = getenv(pass_vars[i]);
            if (v != NULL && v[0] != '\0') {
                int n = snprintf(env_storage[i], sizeof(env_storage[i]), "%s=%s", pass_vars[i], v);
                if (n > 0 && (size_t)n < sizeof(env_storage[i]))
                    envp[envc++] = env_storage[i];
            }
        }
#endif
        envp[envc] = NULL;
        execve(bin_path, argv, envp);
        _exit(127);
    }

    close(pipefd[1]);
    int flags = fcntl(pipefd[0], F_GETFL, 0);
    if (flags >= 0) (void)fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);

    char *buf = malloc(SCHEDULER_OUTPUT_LIMIT + 1U);
    if (buf == NULL) {
        (void)kill(-pid, SIGKILL);
        (void)waitpid(pid, NULL, 0);
        close(pipefd[0]);
        return -1;
    }

    size_t len = 0U;
    int status = 0;
    bool reaped = false;
    bool eof = false;
    int64_t deadline = monotonic_ms() + SCHEDULER_TIMEOUT_MS;

    while (!reaped || !eof) {
        if (!reaped) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) reaped = true;
        }
        int64_t rem = deadline - monotonic_ms();
        if (rem <= 0 && !reaped) {
            *timed_out = true;
            (void)kill(-pid, SIGKILL);
            (void)waitpid(pid, &status, 0);
            reaped = true;
            break;
        }
        if (!eof) {
            struct pollfd pfd = { .fd = pipefd[0], .events = POLLIN };
            int wait_ms = reaped ? 0 : (rem > 50 ? 50 : (int)rem);
            int pr = poll(&pfd, 1, wait_ms);
            if (pr > 0) {
                char chunk[1024];
                ssize_t r = read(pipefd[0], chunk, sizeof(chunk));
                if (r > 0) {
                    if (len + (size_t)r > SCHEDULER_OUTPUT_LIMIT) {
                        *overflowed = true;
                        (void)kill(-pid, SIGKILL);
                        (void)waitpid(pid, &status, 0);
                        free(buf);
                        close(pipefd[0]);
                        return -2;
                    }
                    memcpy(buf + len, chunk, (size_t)r);
                    len += (size_t)r;
                } else if (r == 0) {
                    eof = true;
                } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    eof = true;
                }
            } else if (reaped) {
                eof = true;
            }
        }
    }
    close(pipefd[0]);
    if (*timed_out) {
        free(buf);
        return -3;
    }
    buf[len] = '\0';
    *out_buf = buf;
    *out_len = len;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void scheduler_usage(FILE *out) {
    fputs("Usage:\n"
          "  synapse-settings scheduler status [--format text|json]\n"
          "  synapse-settings scheduler plan --preset <preset> [--format text|json]\n"
          "  synapse-settings scheduler apply --preset <preset> --confirm <planSha256> --ack synapse-settings/scheduler-scx/v1 [--format text|json]\n",
          out);
}

int settings_scheduler_command(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        scheduler_usage(argc < 2 ? stderr : stdout);
        return argc < 2 ? 2 : 0;
    }

    const char *sub = argv[1];
    if (strcmp(sub, "status") != 0 && strcmp(sub, "plan") != 0 && strcmp(sub, "apply") != 0) {
        scheduler_usage(stderr);
        return 2;
    }

    bool json_fmt = false;
    const char *preset = NULL;
    const char *confirm = NULL;
    const char *ack = NULL;

    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            const char *f = argv[++i];
            if (strcmp(f, "json") == 0) json_fmt = true;
            else if (strcmp(f, "text") == 0) json_fmt = false;
            else { scheduler_usage(stderr); return 2; }
        } else if (strcmp(argv[i], "--preset") == 0 && i + 1 < argc) {
            preset = argv[++i];
        } else if (strcmp(argv[i], "--confirm") == 0 && i + 1 < argc) {
            confirm = argv[++i];
        } else if (strcmp(argv[i], "--ack") == 0 && i + 1 < argc) {
            ack = argv[++i];
        } else {
            scheduler_usage(stderr);
            return 2;
        }
    }

    if (strcmp(sub, "status") == 0 && (preset != NULL || confirm != NULL || ack != NULL)) {
        scheduler_usage(stderr);
        return 2;
    }
    if ((strcmp(sub, "plan") == 0 || strcmp(sub, "apply") == 0) && !is_valid_preset(preset)) {
        emit_fallback(sub, "rejected", "Unknown or missing scheduler preset.", json_fmt);
        return 2;
    }
    if (strcmp(sub, "plan") == 0 && (confirm != NULL || ack != NULL)) {
        scheduler_usage(stderr);
        return 2;
    }
    if (strcmp(sub, "apply") == 0) {
        if (ack == NULL || strcmp(ack, SCHEDULER_ACK) != 0) {
            emit_fallback("apply", "rejected",
                          "Missing required --ack synapse-settings/scheduler-scx/v1.", json_fmt);
            return 2;
        }
        if (!is_valid_hex64(confirm)) {
            emit_fallback("apply", "rejected",
                          "Invalid or missing 64-hex --confirm planSha256 token.", json_fmt);
            return 2;
        }
    }

    const char *bin_path = resolve_scheduler_bin();
    struct stat st;
    if (stat(bin_path, &st) != 0 || !S_ISREG(st.st_mode) || access(bin_path, X_OK) != 0) {
        emit_fallback(sub, "unavailable",
                      "Authoritative synapse-scheduler backend is not installed.", json_fmt);
        return strcmp(sub, "status") == 0 ? 0 : 4;
    }

    char *child_argv[9];
    size_t idx = 0U;
    child_argv[idx++] = (char *)bin_path;
    child_argv[idx++] = (char *)sub;
    if (preset != NULL) {
        child_argv[idx++] = "--preset";
        child_argv[idx++] = (char *)preset;
    }
    if (confirm != NULL) {
        child_argv[idx++] = "--confirm";
        child_argv[idx++] = (char *)confirm;
    }
    child_argv[idx++] = "--format";
    child_argv[idx++] = "json";
    child_argv[idx] = NULL;

    char *raw = NULL;
    size_t raw_len = 0U;
    bool timed_out = false;
    bool overflowed = false;
    int rc = run_scheduler_backend(bin_path, child_argv, &raw, &raw_len, &timed_out, &overflowed);
    if (timed_out) {
        emit_fallback(sub, "unavailable", "synapse-scheduler timed out.", json_fmt);
        return 5;
    }
    if (overflowed || raw == NULL || raw_len == 0U) {
        free(raw);
        emit_fallback(sub, "unavailable", "synapse-scheduler produced invalid or oversized output.", json_fmt);
        return 1;
    }

    struct json_tokener *tok = json_tokener_new();
    json_object *doc = tok != NULL ? json_tokener_parse_ex(tok, raw, (int)raw_len) : NULL;
    enum json_tokener_error jerr = tok != NULL ? json_tokener_get_error(tok) : json_tokener_error_parse_null;
    if (tok != NULL) json_tokener_free(tok);
    free(raw);

    if (doc == NULL || jerr != json_tokener_success || !validate_backend_json(doc, sub)) {
        if (doc != NULL) json_object_put(doc);
        emit_fallback(sub, "rejected",
                      "synapse-scheduler output failed synapse.scheduler.scx/v1 validation.",
                      json_fmt);
        return 1;
    }

    if (json_fmt) {
        const char *serialized = json_object_to_json_string_ext(
            doc, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
        if (serialized != NULL) printf("%s\n", serialized);
    } else {
        print_validated_text(doc);
    }
    json_object_put(doc);
    return rc >= 0 ? rc : 1;
}

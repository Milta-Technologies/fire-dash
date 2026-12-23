#ifndef FIRE_DASH_APP_H
#define FIRE_DASH_APP_H

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>

#define FIRE_VERSION "1.1.3"
#define FIRE_UNIT_PREFIX "fire-"
#define MAX_NAME_LEN 64
#define MAX_PATH_LEN 1024
#define MAX_CMD_LEN 2048
#define MAX_ENV_VARS 128
#define MAX_IGNORE_LEN 2048
#define DEFAULT_RESTART_SEC 2
#define DEFAULT_MAX_RESTARTS 30
#define MAX_RESTART_SETTING 100000

#define WRITE_LIT(fd, lit) write((fd), (lit), sizeof(lit) - 1)

/* Shared memory size formatter — used by both CLI list and TUI dashboard */
static inline void format_mem(uint64_t bytes, char *out, size_t max_len) {
    if (bytes == 0 || bytes == (uint64_t)-1 || bytes == 18446744073709551615ULL) {
        snprintf(out, max_len, "0 B");
    } else if (bytes < 1024) {
        snprintf(out, max_len, "%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024 * 1024) {
        snprintf(out, max_len, "%.1f KB", (double)bytes / 1024.0);
    } else if (bytes < 1024ULL * 1024 * 1024) {
        snprintf(out, max_len, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else {
        snprintf(out, max_len, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    }
}

bool is_valid_name(const char *name);

typedef enum {
    SCOPE_USER = 0,
    SCOPE_SYSTEM = 1
} SystemdScope;

typedef struct {
    char key[128];
    char value[1024];
} EnvVar;

typedef struct {
    char name[MAX_NAME_LEN];
    char script[MAX_CMD_LEN];
    char cwd[MAX_PATH_LEN];
    char user[64];
    EnvVar envs[MAX_ENV_VARS];
    int env_count;
    char watch[MAX_PATH_LEN];
    char ignore_watch[MAX_IGNORE_LEN]; /* Newline separated patterns */
    int restart_sec;
    int restart_max_delay;   /* Seconds; >0 enables growing restart delays (systemd 254+) */
    int max_restarts;        /* 0 = DEFAULT_MAX_RESTARTS, <0 = never give up */
    bool no_autorestart;     /* Run once: do not restart on exit or crash */
    char max_memory[32];     /* Normalized limit for MemoryMax= (e.g. "300M"), empty = no limit */
    SystemdScope scope;
} AppService;

typedef struct {
    char name[MAX_NAME_LEN];
    char unit_name[MAX_NAME_LEN + 16];
    char active_state[32];   /* "active", "inactive", "failed", "activating", etc. */
    char sub_state[32];      /* "running", "dead", "failed", "exited", etc. */
    pid_t pid;
    uint64_t memory_bytes;
    double cpu_percent;
    uint64_t cpu_usage_nsec;
    uint64_t prev_cpu_usage_nsec;
    uint64_t prev_timestamp_nsec;
    time_t start_time;
    uint32_t restart_count;
    int exit_status;         /* Exit code (or signal) of the last main process */
    char result[32];         /* systemd Result=: "success", "exit-code", "signal", "oom-kill", ... */
    bool run_once;           /* Restart=no */
    bool has_watch;
    char watch_state[32];    /* ActiveState of the .path unit */
    char watch_path[MAX_PATH_LEN];
    bool enabled;
    SystemdScope scope;
} ProcessInfo;

/* Waiting between two restarts after dying */
static inline bool app_is_restarting(const ProcessInfo *p) {
    return strcmp(p->active_state, "activating") == 0 && strcmp(p->sub_state, "auto-restart") == 0;
}

/* Status shown to the user. At most 10 characters. */
static inline const char *app_status_label(const ProcessInfo *p) {
    if (app_is_restarting(p)) return p->restart_count >= 2 ? "crash-loop" : "restarting";
    if (strcmp(p->active_state, "active") == 0 || strcmp(p->active_state, "reloading") == 0) return "active";
    if (strcmp(p->active_state, "failed") == 0) return "failed";
    if (strcmp(p->active_state, "activating") == 0) return "starting";
    if (strcmp(p->active_state, "deactivating") == 0) return "stopping";
    return "stopped";
}

/* Colored table cells, always 12 columns wide. printf's %-12s cannot be used on
 * them because it counts color codes and UTF-8 bytes as visible characters. */
static inline void format_status_cell(const ProcessInfo *p, char *out, size_t max_len) {
    const char *label = app_status_label(p);
    const char *style = "244m■";
    if (strcmp(label, "active") == 0) style = "48;1m●";
    else if (strcmp(label, "failed") == 0 || strcmp(label, "crash-loop") == 0) style = "196;1m▲";
    else if (strcmp(label, "stopped") != 0) style = "214;1m◌";
    snprintf(out, max_len, "\033[38;5;%s %-10s\033[0m", style, label);
}

static inline void format_watch_cell(const char *state, char *out, size_t max_len) {
    if (!state || !*state) {
        snprintf(out, max_len, "\033[38;5;240m%-12s\033[0m", "-");
    } else if (strcmp(state, "active") == 0) {
        snprintf(out, max_len, "\033[38;5;51m✓ %-10s\033[0m", "active");
    } else if (strcmp(state, "failed") == 0) {
        snprintf(out, max_len, "\033[38;5;196;1m✗ %-10s\033[0m", "failed");
    } else {
        snprintf(out, max_len, "\033[38;5;244m✗ %-10s\033[0m", "off");
    }
}

#endif /* FIRE_DASH_APP_H */

#include "watch.h"
#include "unit_gen.h"
#include "dbus_systemd.h"
#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <unistd.h>

/* An app that rewrites its own watched files would restart forever: stop watching
 * after this many restarts within the window. */
#define WATCH_MAX_RESTARTS 12
#define WATCH_WINDOW_SEC 60
#define WATCH_MAX_DEPTH 32

#if defined(__APPLE__)
#define CTIME_NS(st) ((int64_t)(st).st_ctimespec.tv_sec * 1000000000 + (st).st_ctimespec.tv_nsec)
#else
#define CTIME_NS(st) ((int64_t)(st).st_ctim.tv_sec * 1000000000 + (st).st_ctim.tv_nsec)
#endif

/* Things apps and editors write that are never source code */
static const char *const default_ignores[] = {
    "logs", "*.log", "*.log.*", "*.pid", "*.sock", "*.swp", "*~",
    "*.db", "*.db-*", "*.sqlite", "*.sqlite-*", "*.sqlite3", "*.sqlite3-*",
};

bool watch_skip_dir(const char *name) {
    return name[0] == '.' || strcmp(name, "node_modules") == 0 ||
           strcmp(name, "__pycache__") == 0 || strcmp(name, "venv") == 0;
}

bool watch_is_ignored(const char *patterns, const char *rel_path) {
    const char *base = strrchr(rel_path, '/');
    base = base ? base + 1 : rel_path;

    for (size_t i = 0; i < sizeof(default_ignores) / sizeof(default_ignores[0]); i++) {
        if (fnmatch(default_ignores[i], base, 0) == 0) return true;
    }
    while (patterns && *patterns) {
        size_t len = strcspn(patterns, "\n");
        char pattern[MAX_PATH_LEN];
        if (len > 0 && len < sizeof(pattern)) {
            memcpy(pattern, patterns, len);
            pattern[len] = '\0';
            if (fnmatch(pattern, base, 0) == 0 || fnmatch(pattern, rel_path, 0) == 0) return true;
        }
        patterns += len;
        if (*patterns == '\n') patterns++;
    }
    return false;
}

static bool find_change(const char *dir, size_t root_len, const char *patterns, int64_t since_ns,
                        int depth, char *out, size_t out_len) {
    DIR *d = opendir(dir);
    if (!d) return false;

    bool found = false;
    struct dirent *entry;
    while (!found && (entry = readdir(d)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;

        char path[MAX_PATH_LEN];
        int n = snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(path)) continue;
        if (watch_is_ignored(patterns, path + root_len + 1)) continue;

        struct stat st;
        if (lstat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < WATCH_MAX_DEPTH && !watch_skip_dir(entry->d_name)) {
                found = find_change(path, root_len, patterns, since_ns, depth + 1, out, out_len);
            }
            continue;
        }
        if (S_ISLNK(st.st_mode) && (stat(path, &st) != 0 || S_ISDIR(st.st_mode))) continue;

        /* ctime rather than mtime: rsync -t and cp -p preserve old mtimes */
        if (CTIME_NS(st) > since_ns) {
            snprintf(out, out_len, "%s", path);
            found = true;
        }
    }
    closedir(d);
    return found;
}

bool watch_find_change(const char *root, const char *patterns, int64_t since_ns, char *out, size_t out_len) {
    struct stat st;
    if (stat(root, &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) {
        if (CTIME_NS(st) <= since_ns) return false;
        snprintf(out, out_len, "%s", root);
        return true;
    }
    return find_change(root, strlen(root), patterns, since_ns, 0, out, out_len);
}

/* Lives in the runtime directory, so it is gone after a reboot */
static void state_path(const char *name, SystemdScope scope, char *out, size_t out_len) {
    char dir[MAX_PATH_LEN - MAX_NAME_LEN - 16];
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (scope == SCOPE_SYSTEM) {
        snprintf(dir, sizeof(dir), "/run/fdash");
    } else if (xdg && *xdg) {
        snprintf(dir, sizeof(dir), "%s/fdash", xdg);
    } else {
        snprintf(dir, sizeof(dir), "/run/user/%d/fdash", (int)getuid());
    }
    mkdir(dir, 0700);
    snprintf(out, out_len, "%s/%s.watch", dir, name);
}

void watch_reset(const char *name, SystemdScope scope) {
    char path[MAX_PATH_LEN];
    if (!is_valid_name(name)) return;
    state_path(name, scope, path, sizeof(path));
    unlink(path);
}

static int64_t clock_ns(clockid_t id) {
    struct timespec ts;
    clock_gettime(id, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

int watch_run_check(const char *name, SystemdScope scope) {
    char root[MAX_PATH_LEN];
    char patterns[MAX_IGNORE_LEN];
    if (!unit_gen_has_watch(name, scope, root, sizeof(root))) return 1;
    unit_gen_read_ignores(name, scope, patterns, sizeof(patterns));

    /* Let a multi-file save or git checkout finish. This also means that an app which
     * writes ignored files all the time causes at most one cheap check per second. */
    sleep(1);

    char state_file[MAX_PATH_LEN];
    state_path(name, scope, state_file, sizeof(state_file));

    long long last_check = 0;
    long long restarts[WATCH_MAX_RESTARTS] = {0}; /* newest first, epoch seconds */
    FILE *fp = fopen(state_file, "r");
    if (fp) {
        if (fscanf(fp, "%lld", &last_check) != 1) last_check = 0;
        for (int i = 0; i < WATCH_MAX_RESTARTS; i++) {
            if (fscanf(fp, "%lld", &restarts[i]) != 1) break;
        }
        fclose(fp);
    }

    /* Files changed before the app started are already loaded */
    int64_t since = last_check;
    uint64_t started_us = systemd_main_start_monotonic(name, scope);
    if (started_us > 0) {
        int64_t started = clock_ns(CLOCK_REALTIME) - (clock_ns(CLOCK_MONOTONIC) - (int64_t)started_us * 1000);
        if (started > since) since = started;
    }

#if defined(__linux__)
    int64_t checked_at = clock_ns(CLOCK_REALTIME_COARSE); /* the clock file timestamps use */
#else
    int64_t checked_at = clock_ns(CLOCK_REALTIME);
#endif
    char changed[MAX_PATH_LEN] = "";
    bool restart = watch_find_change(root, patterns, since, changed, sizeof(changed));

    long long now = (long long)time(NULL);
    bool too_many = restart && restarts[WATCH_MAX_RESTARTS - 1] > now - WATCH_WINDOW_SEC;
    if (restart) {
        memmove(&restarts[1], &restarts[0], sizeof(restarts) - sizeof(restarts[0]));
        restarts[0] = now;
    }

    fp = fopen(state_file, "w");
    if (fp) {
        fprintf(fp, "%lld", (long long)checked_at);
        for (int i = 0; i < WATCH_MAX_RESTARTS; i++) fprintf(fp, " %lld", restarts[i]);
        fputc('\n', fp);
        fclose(fp);
    }

    if (!restart) return 0;

    /* "<4>" marks the line as a warning for the journal; the unit hides anything less important */
    if (too_many) {
        printf("<4>fdash: stopped watching %s: %s keeps changing. Add it to ignore_watch, then run fdash restart %s\n",
               name, changed, name);
        fflush(stdout);
        systemd_stop_watch(name, scope);
        return 1;
    }
    printf("<4>fdash: restarting %s because %s changed\n", name, changed);
    fflush(stdout);
    return systemd_restart_service_only(name, scope) == 0 ? 0 : 1;
}

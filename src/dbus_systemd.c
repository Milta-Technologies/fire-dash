#include "dbus_systemd.h"
#include "unit_gen.h"
#include "watch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <time.h>
#include <errno.h>
#include <pwd.h>
#include <ctype.h>

#if defined(__APPLE__)
#include <libproc.h>
#endif

#if defined(__linux__) && defined(HAVE_LIBSYSTEMD)
#include <systemd/sd-bus.h>
static sd_bus *g_user_bus = NULL;
static sd_bus *g_system_bus = NULL;

static sd_bus *get_bus(SystemdScope scope) {
    if (scope == SCOPE_SYSTEM) {
        if (!g_system_bus) {
            sd_bus_default_system(&g_system_bus);
        }
        return g_system_bus;
    } else {
        if (!g_user_bus) {
            sd_bus_default_user(&g_user_bus);
        }
        return g_user_bus;
    }
}
#endif

#include <fcntl.h>

/* Helper: run a command synchronously via fork+execvp and capture exit status (no shell) */
static int exec_argv_silent(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

/* Helper: run command via fork+execvp and read output lines (no shell) */
static char *exec_argv_output(char *const argv[]) {
    int fds[2];
    if (pipe(fds) < 0) return NULL;

    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return NULL;
    }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(fds[1]);
        execvp(argv[0], argv);
        _exit(127);
    }

    close(fds[1]);
    size_t cap = 4096;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        close(fds[0]);
        waitpid(pid, NULL, 0);
        return NULL;
    }
    buf[0] = '\0';

    char chunk[512];
    ssize_t n;
    while ((n = read(fds[0], chunk, sizeof(chunk))) > 0) {
        if (len + (size_t)n + 1 >= cap) {
            cap = (cap * 2) + (size_t)n;
            char *new_buf = realloc(buf, cap);
            if (!new_buf) {
                free(buf);
                close(fds[0]);
                waitpid(pid, NULL, 0);
                return NULL;
            }
            buf = new_buf;
        }
        memcpy(buf + len, chunk, (size_t)n);
        len += (size_t)n;
        buf[len] = '\0';
    }
    close(fds[0]);
    waitpid(pid, NULL, 0);
    return buf;
}

int systemd_init(SystemdScope scope) {
    (void)scope;
#if defined(__linux__) && defined(HAVE_LIBSYSTEMD)
    get_bus(scope);
#endif
    return 0;
}

void systemd_cleanup(void) {
#if defined(__linux__) && defined(HAVE_LIBSYSTEMD)
    if (g_user_bus) {
        sd_bus_flush_close_unref(g_user_bus);
        g_user_bus = NULL;
    }
    if (g_system_bus) {
        sd_bus_flush_close_unref(g_system_bus);
        g_system_bus = NULL;
    }
#endif
}

int systemd_daemon_reload(SystemdScope scope) {
#if defined(__linux__) && defined(HAVE_LIBSYSTEMD)
    sd_bus *bus = get_bus(scope);
    if (bus) {
        sd_bus_error error = SD_BUS_ERROR_NULL;
        sd_bus_message *m = NULL;
        int r = sd_bus_call_method(bus,
                                   "org.freedesktop.systemd1",
                                   "/org/freedesktop/systemd1",
                                   "org.freedesktop.systemd1.Manager",
                                   "Reload",
                                   &error,
                                   &m,
                                   "");
        sd_bus_error_free(&error);
        if (m) sd_bus_message_unref(m);
        if (r >= 0) return 0;
    }
#endif
    if (scope == SCOPE_USER) {
        char *argv[] = {"systemctl", "--user", "daemon-reload", NULL};
        return exec_argv_silent(argv);
    } else {
        char *argv[] = {"systemctl", "daemon-reload", NULL};
        return exec_argv_silent(argv);
    }
}

int systemd_start_unit(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return -1;

    char unit_svc[128];
    char unit_path[128];
    snprintf(unit_svc, sizeof(unit_svc), "%s%s.service", FIRE_UNIT_PREFIX, name);
    snprintf(unit_path, sizeof(unit_path), "%s%s.path", FIRE_UNIT_PREFIX, name);

    /* A deliberate (re)start gets a fresh crash limit; otherwise systemd refuses it */
    watch_reset(name, scope);
    systemd_reset_failed(name, scope);

#if defined(__linux__) && defined(HAVE_LIBSYSTEMD)
    sd_bus *bus = get_bus(scope);
    if (bus) {
        sd_bus_error error = SD_BUS_ERROR_NULL;
        sd_bus_message *m = NULL;
        int r = sd_bus_call_method(bus,
                                   "org.freedesktop.systemd1",
                                   "/org/freedesktop/systemd1",
                                   "org.freedesktop.systemd1.Manager",
                                   "StartUnit",
                                   &error,
                                   &m,
                                   "ss",
                                   unit_svc,
                                   "replace");
        sd_bus_error_free(&error);
        if (m) sd_bus_message_unref(m);

        if (unit_gen_has_watch(name, scope, NULL, 0)) {
            sd_bus_error err_p = SD_BUS_ERROR_NULL;
            sd_bus_message *mp = NULL;
            sd_bus_call_method(bus,
                               "org.freedesktop.systemd1",
                               "/org/freedesktop/systemd1",
                               "org.freedesktop.systemd1.Manager",
                               "StartUnit",
                               &err_p,
                               &mp,
                               "ss",
                               unit_path,
                               "replace");
            sd_bus_error_free(&err_p);
            if (mp) sd_bus_message_unref(mp);
        }

        if (r >= 0) return 0;
    }
#endif
    bool has_watch = unit_gen_has_watch(name, scope, NULL, 0);
    if (scope == SCOPE_USER) {
        if (has_watch) {
            char *argv[] = {"systemctl", "--user", "start", unit_svc, unit_path, NULL};
            return exec_argv_silent(argv);
        } else {
            char *argv[] = {"systemctl", "--user", "start", unit_svc, NULL};
            return exec_argv_silent(argv);
        }
    } else {
        if (has_watch) {
            char *argv[] = {"systemctl", "start", unit_svc, unit_path, NULL};
            return exec_argv_silent(argv);
        } else {
            char *argv[] = {"systemctl", "start", unit_svc, NULL};
            return exec_argv_silent(argv);
        }
    }
}

int systemd_stop_unit(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return -1;

    char unit_svc[128];
    char unit_path[128];
    snprintf(unit_svc, sizeof(unit_svc), "%s%s.service", FIRE_UNIT_PREFIX, name);
    snprintf(unit_path, sizeof(unit_path), "%s%s.path", FIRE_UNIT_PREFIX, name);

#if defined(__linux__) && defined(HAVE_LIBSYSTEMD)
    sd_bus *bus = get_bus(scope);
    if (bus) {
        sd_bus_error error = SD_BUS_ERROR_NULL;
        sd_bus_message *m = NULL;
        int r = sd_bus_call_method(bus,
                                   "org.freedesktop.systemd1",
                                   "/org/freedesktop/systemd1",
                                   "org.freedesktop.systemd1.Manager",
                                   "StopUnit",
                                   &error,
                                   &m,
                                   "ss",
                                   unit_svc,
                                   "replace");
        sd_bus_error_free(&error);
        if (m) sd_bus_message_unref(m);

        if (unit_gen_has_watch(name, scope, NULL, 0)) {
            sd_bus_error err_p = SD_BUS_ERROR_NULL;
            sd_bus_message *mp = NULL;
            sd_bus_call_method(bus,
                               "org.freedesktop.systemd1",
                               "/org/freedesktop/systemd1",
                               "org.freedesktop.systemd1.Manager",
                               "StopUnit",
                               &err_p,
                               &mp,
                               "ss",
                               unit_path,
                               "replace");
            sd_bus_error_free(&err_p);
            if (mp) sd_bus_message_unref(mp);
        }

        if (r >= 0) return 0;
    }
#endif
    if (scope == SCOPE_USER) {
        char *argv[] = {"systemctl", "--user", "stop", unit_svc, unit_path, NULL};
        return exec_argv_silent(argv);
    } else {
        char *argv[] = {"systemctl", "stop", unit_svc, unit_path, NULL};
        return exec_argv_silent(argv);
    }
}

int systemd_restart_unit(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return -1;

    char unit_svc[128];
    snprintf(unit_svc, sizeof(unit_svc), "%s%s.service", FIRE_UNIT_PREFIX, name);

    /* A deliberate (re)start gets a fresh crash limit; otherwise systemd refuses it */
    systemd_reset_failed(name, scope);

#if defined(__linux__) && defined(HAVE_LIBSYSTEMD)
    sd_bus *bus = get_bus(scope);
    if (bus) {
        sd_bus_error error = SD_BUS_ERROR_NULL;
        sd_bus_message *m = NULL;
        int r = sd_bus_call_method(bus,
                                   "org.freedesktop.systemd1",
                                   "/org/freedesktop/systemd1",
                                   "org.freedesktop.systemd1.Manager",
                                   "RestartUnit",
                                   &error,
                                   &m,
                                   "ss",
                                   unit_svc,
                                   "replace");
        sd_bus_error_free(&error);
        if (m) sd_bus_message_unref(m);
        if (r >= 0) {
            systemd_restart_watch(name, scope);
            return 0;
        }
    }
#endif
    int res;
    if (scope == SCOPE_USER) {
        char *argv[] = {"systemctl", "--user", "restart", unit_svc, NULL};
        res = exec_argv_silent(argv);
    } else {
        char *argv[] = {"systemctl", "restart", unit_svc, NULL};
        res = exec_argv_silent(argv);
    }
    systemd_restart_watch(name, scope);
    return res;
}

int systemd_restart_watch(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return -1;
    if (!unit_gen_has_watch(name, scope, NULL, 0)) return 0;
    watch_reset(name, scope);

    char unit_path[128];
    char unit_helper[128];
    snprintf(unit_path, sizeof(unit_path), "%s%s.path", FIRE_UNIT_PREFIX, name);
    snprintf(unit_helper, sizeof(unit_helper), "%s%s-restart.service", FIRE_UNIT_PREFIX, name);

    if (scope == SCOPE_USER) {
        char *reset[] = {"systemctl", "--user", "reset-failed", unit_path, unit_helper, NULL};
        char *argv[] = {"systemctl", "--user", "restart", unit_path, NULL};
        exec_argv_silent(reset);
        return exec_argv_silent(argv);
    } else {
        char *reset[] = {"systemctl", "reset-failed", unit_path, unit_helper, NULL};
        char *argv[] = {"systemctl", "restart", unit_path, NULL};
        exec_argv_silent(reset);
        return exec_argv_silent(argv);
    }
}

int systemd_stop_watch(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return -1;
    char unit_path[128];
    snprintf(unit_path, sizeof(unit_path), "%s%s.path", FIRE_UNIT_PREFIX, name);
    char *argv[] = {"systemctl", scope == SCOPE_USER ? "--user" : "--system", "stop", unit_path, NULL};
    return exec_argv_silent(argv);
}

int systemd_restart_service_only(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return -1;
    char unit_svc[128];
    snprintf(unit_svc, sizeof(unit_svc), "%s%s.service", FIRE_UNIT_PREFIX, name);
    /* Restarts caused by file edits must not count towards the crash limit */
    systemd_reset_failed(name, scope);
    char *argv[] = {"systemctl", scope == SCOPE_USER ? "--user" : "--system", "restart", unit_svc, NULL};
    return exec_argv_silent(argv);
}

uint64_t systemd_main_start_monotonic(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return 0;
    char unit_svc[128];
    snprintf(unit_svc, sizeof(unit_svc), "%s%s.service", FIRE_UNIT_PREFIX, name);
    char *argv[] = {"systemctl", scope == SCOPE_USER ? "--user" : "--system", "show", unit_svc,
                    "-p", "ExecMainStartTimestampMonotonic", "--value", NULL};
    char *output = exec_argv_output(argv);
    uint64_t usec = output ? strtoull(output, NULL, 10) : 0;
    free(output);
    return usec;
}

int systemd_remove_watch(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return -1;

    char unit_path[128];
    snprintf(unit_path, sizeof(unit_path), "%s%s.path", FIRE_UNIT_PREFIX, name);

    if (scope == SCOPE_USER) {
        char *argv[] = {"systemctl", "--user", "disable", "--now", unit_path, NULL};
        return exec_argv_silent(argv);
    } else {
        char *argv[] = {"systemctl", "disable", "--now", unit_path, NULL};
        return exec_argv_silent(argv);
    }
}

const char *systemd_current_user(void) {
    struct passwd *pw = getpwuid(getuid());
    return (pw && pw->pw_name) ? pw->pw_name : "";
}

bool systemd_linger_enabled(void) {
    const char *user = systemd_current_user();
    if (!*user) return false;
    char path[MAX_PATH_LEN];
    snprintf(path, sizeof(path), "/var/lib/systemd/linger/%s", user);
    return access(path, F_OK) == 0;
}

int systemd_enable_linger(void) {
    if (systemd_linger_enabled()) return 0;
    char user[256];
    snprintf(user, sizeof(user), "%s", systemd_current_user());
    if (!user[0]) return -1;
    char *argv[] = {"loginctl", "--no-ask-password", "enable-linger", user, NULL};
    exec_argv_silent(argv);
    return systemd_linger_enabled() ? 0 : -1;
}

int systemd_enable_unit(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return -1;

    char unit_svc[128];
    char unit_path[128];
    snprintf(unit_svc, sizeof(unit_svc), "%s%s.service", FIRE_UNIT_PREFIX, name);
    snprintf(unit_path, sizeof(unit_path), "%s%s.path", FIRE_UNIT_PREFIX, name);

    bool has_watch = unit_gen_has_watch(name, scope, NULL, 0);
    if (scope == SCOPE_USER) {
        if (has_watch) {
            char *argv[] = {"systemctl", "--user", "enable", unit_svc, unit_path, NULL};
            return exec_argv_silent(argv);
        } else {
            char *argv[] = {"systemctl", "--user", "enable", unit_svc, NULL};
            return exec_argv_silent(argv);
        }
    } else {
        if (has_watch) {
            char *argv[] = {"systemctl", "enable", unit_svc, unit_path, NULL};
            return exec_argv_silent(argv);
        } else {
            char *argv[] = {"systemctl", "enable", unit_svc, NULL};
            return exec_argv_silent(argv);
        }
    }
}

int systemd_disable_unit(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return -1;

    char unit_svc[128];
    char unit_path[128];
    snprintf(unit_svc, sizeof(unit_svc), "%s%s.service", FIRE_UNIT_PREFIX, name);
    snprintf(unit_path, sizeof(unit_path), "%s%s.path", FIRE_UNIT_PREFIX, name);

    if (scope == SCOPE_USER) {
        char *argv[] = {"systemctl", "--user", "disable", unit_svc, unit_path, NULL};
        return exec_argv_silent(argv);
    } else {
        char *argv[] = {"systemctl", "disable", unit_svc, unit_path, NULL};
        return exec_argv_silent(argv);
    }
}

int systemd_reset_failed(const char *name, SystemdScope scope) {
    if (!name || !is_valid_name(name)) return -1;

    char unit_svc[128];
    snprintf(unit_svc, sizeof(unit_svc), "%s%s.service", FIRE_UNIT_PREFIX, name);

    if (scope == SCOPE_USER) {
        char *argv[] = {"systemctl", "--user", "reset-failed", unit_svc, NULL};
        return exec_argv_silent(argv);
    } else {
        char *argv[] = {"systemctl", "reset-failed", unit_svc, NULL};
        return exec_argv_silent(argv);
    }
}

#if defined(__linux__)
static uint64_t linux_get_single_rss(pid_t pid) {
    char path[128];
    snprintf(path, sizeof(path), "/proc/%d/statm", pid);
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;
    long total_pages = 0;
    long resident_pages = 0;
    uint64_t mem = 0;
    if (fscanf(fp, "%ld %ld", &total_pages, &resident_pages) == 2) {
        long page_size = sysconf(_SC_PAGESIZE);
        if (page_size > 0 && resident_pages > 0) {
            mem = (uint64_t)resident_pages * (uint64_t)page_size;
        }
    }
    fclose(fp);
    return mem;
}

static uint64_t linux_sum_proc_tree(pid_t pid, int depth) {
    if (pid <= 0 || depth > 8) return 0;
    uint64_t total = linux_get_single_rss(pid);

    char path[128];
    snprintf(path, sizeof(path), "/proc/%d/task/%d/children", pid, pid);
    FILE *fp = fopen(path, "r");
    if (fp) {
        pid_t child_pid;
        while (fscanf(fp, "%d", &child_pid) == 1) {
            if (child_pid > 0 && child_pid != pid) {
                total += linux_sum_proc_tree(child_pid, depth + 1);
            }
        }
        fclose(fp);
    }
    return total;
}

static uint64_t linux_read_cgroup_memory(pid_t pid) {
    char path[128];
    snprintf(path, sizeof(path), "/proc/%d/cgroup", pid);
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;

    char line[512];
    char cg_path[512] = {0};
    while (fgets(line, sizeof(line), fp)) {
        /* cgroup v2 format: "0::<path>" */
        if (strncmp(line, "0::", 3) == 0) {
            char *p = line + 3;
            size_t len = strlen(p);
            while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == '\n' || p[len - 1] == ' ')) {
                p[--len] = '\0';
            }
            if (len > 0 && strcmp(p, "/") != 0) {
                snprintf(cg_path, sizeof(cg_path), "%s", p);
                break;
            }
        }
    }
    fclose(fp);

    if (cg_path[0]) {
        char mem_file[1024];
        snprintf(mem_file, sizeof(mem_file), "/sys/fs/cgroup%s/memory.current", cg_path);
        FILE *mfp = fopen(mem_file, "r");
        if (mfp) {
            uint64_t bytes = 0;
            if (fscanf(mfp, "%llu", (unsigned long long *)&bytes) == 1) {
                fclose(mfp);
                if (bytes > 0 && bytes != (uint64_t)-1) return bytes;
            } else {
                fclose(mfp);
            }
        }
    }
    return 0;
}
#elif defined(__APPLE__)
static uint64_t macos_sum_proc_tree(pid_t pid, int depth) {
    if (pid <= 0 || depth > 8) return 0;
    uint64_t total = 0;

    struct proc_taskinfo pti;
    int ret = proc_pidinfo(pid, PROC_PIDTASKINFO, 0, &pti, sizeof(pti));
    if (ret == (int)sizeof(pti) && pti.pti_resident_size > 0) {
        total += (uint64_t)pti.pti_resident_size;
    }

    pid_t children[64];
    int bytes = proc_listchildpids(pid, children, sizeof(children));
    if (bytes > 0) {
        int count = bytes / (int)sizeof(pid_t);
        for (int i = 0; i < count; i++) {
            if (children[i] > 0 && children[i] != pid) {
                total += macos_sum_proc_tree(children[i], depth + 1);
            }
        }
    }
    return total;
}
#endif

/* Reads live process memory & CPU with multi-process tree aggregation */
static void read_proc_stats(pid_t pid, uint64_t *mem_bytes, double *cpu_percent) {
    if (pid <= 0) return;

#if defined(__linux__)
    /* Tier 1: Authoritative cgroup v2 memory.current */
    uint64_t cg_mem = linux_read_cgroup_memory(pid);
    if (cg_mem > 0) {
        *mem_bytes = cg_mem;
        (void)cpu_percent;
        return;
    }

    /* Tier 2: Sum memory across process tree (workers / child processes) */
    uint64_t tree_mem = linux_sum_proc_tree(pid, 0);
    if (tree_mem > 0) {
        *mem_bytes = tree_mem;
        (void)cpu_percent;
        return;
    }

    /* Tier 3: Single PID fallback */
    *mem_bytes = linux_get_single_rss(pid);
    (void)cpu_percent;

#elif defined(__APPLE__)
    *mem_bytes = macos_sum_proc_tree(pid, 0);
    (void)cpu_percent;
#else
    (void)pid;
    (void)mem_bytes;
    (void)cpu_percent;
#endif
}

static void init_info(ProcessInfo *info, const char *name, SystemdScope scope) {
    memset(info, 0, sizeof(*info));
    snprintf(info->name, sizeof(info->name), "%s", name);
    snprintf(info->unit_name, sizeof(info->unit_name), "%s%s.service", FIRE_UNIT_PREFIX, name);
    info->scope = scope;
    snprintf(info->active_state, sizeof(info->active_state), "inactive");
    snprintf(info->sub_state, sizeof(info->sub_state), "dead");
    info->has_watch = unit_gen_has_watch(name, scope, info->watch_path, sizeof(info->watch_path));
    if (info->has_watch) snprintf(info->watch_state, sizeof(info->watch_state), "inactive");
}

static bool parse_u64_property(const char *val, uint64_t *out) {
    if (!isdigit((unsigned char)*val)) return false; /* "[not set]" */
    uint64_t v = strtoull(val, NULL, 10);
    if (v == (uint64_t)-1) return false;
    *out = v;
    return true;
}

static void apply_property(ProcessInfo *p, const char *key, const char *val) {
    uint64_t num;
    if (strcmp(key, "ActiveState") == 0) {
        snprintf(p->active_state, sizeof(p->active_state), "%s", val);
    } else if (strcmp(key, "SubState") == 0) {
        snprintf(p->sub_state, sizeof(p->sub_state), "%s", val);
    } else if (strcmp(key, "MainPID") == 0) {
        p->pid = (pid_t)atoi(val);
    } else if (strcmp(key, "NRestarts") == 0) {
        p->restart_count = (uint32_t)strtoul(val, NULL, 10);
    } else if (strcmp(key, "ExecMainStatus") == 0) {
        p->exit_status = atoi(val);
    } else if (strcmp(key, "Result") == 0) {
        snprintf(p->result, sizeof(p->result), "%s", val);
    } else if (strcmp(key, "Restart") == 0) {
        p->run_once = strcmp(val, "no") == 0;
    } else if (strcmp(key, "CPUUsageNSec") == 0) {
        if (parse_u64_property(val, &num)) p->cpu_usage_nsec = num;
    } else if (strcmp(key, "MemoryCurrent") == 0) {
        if (parse_u64_property(val, &num)) p->memory_bytes = num;
    } else if (strcmp(key, "UnitFileState") == 0) {
        p->enabled = strcmp(val, "enabled") == 0;
    }
}

/* Fills in live state for all apps (and their watch units) with a single systemctl call */
static int query_units(ProcessInfo *list, int count, SystemdScope scope) {
    char **argv = calloc((size_t)count * 2 + 8, sizeof(char *));
    char (*watch_units)[MAX_NAME_LEN + 16] = calloc((size_t)count, sizeof(*watch_units));
    if (!argv || !watch_units) {
        free(argv);
        free(watch_units);
        return -1;
    }

    int n = 0;
    argv[n++] = "systemctl";
    if (scope == SCOPE_USER) argv[n++] = "--user";
    argv[n++] = "show";
    argv[n++] = "-p";
    argv[n++] = "Id,ActiveState,SubState,MainPID,NRestarts,CPUUsageNSec,MemoryCurrent,UnitFileState,ExecMainStatus,Result,Restart";
    for (int i = 0; i < count; i++) {
        argv[n++] = list[i].unit_name;
        if (list[i].has_watch) {
            snprintf(watch_units[i], sizeof(watch_units[i]), "%s%s.path", FIRE_UNIT_PREFIX, list[i].name);
            argv[n++] = watch_units[i];
        }
    }
    argv[n] = NULL;

    char *output = exec_argv_output(argv);
    free(argv);
    if (!output) {
        free(watch_units);
        return -1;
    }

    /* One block of key=value lines per unit, separated by blank lines. The order of keys
     * within a block is up to systemd, so find the block's Id before applying the rest. */
    char *block = output;
    while (block && *block) {
        char *next = strstr(block, "\n\n");
        if (next) {
            *next = '\0';
            next += 2;
        }

        char id[256] = "";
        const char *id_line = strncmp(block, "Id=", 3) == 0 ? block : strstr(block, "\nId=");
        if (id_line) {
            id_line = strchr(id_line, '=') + 1;
            snprintf(id, sizeof(id), "%.*s", (int)strcspn(id_line, "\n"), id_line);
        }

        ProcessInfo *app = NULL;
        ProcessInfo *watched = NULL;
        for (int i = 0; i < count && id[0] && !app && !watched; i++) {
            if (strcmp(list[i].unit_name, id) == 0) app = &list[i];
            else if (strcmp(watch_units[i], id) == 0) watched = &list[i];
        }

        char *saveptr = NULL;
        for (char *line = strtok_r(block, "\n", &saveptr); line; line = strtok_r(NULL, "\n", &saveptr)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            if (app) {
                apply_property(app, line, eq + 1);
            } else if (watched && strcmp(line, "ActiveState") == 0) {
                snprintf(watched->watch_state, sizeof(watched->watch_state), "%s", eq + 1);
            }
        }
        block = next;
    }
    free(output);
    free(watch_units);

    /* If systemd has no cgroup memory figure, read it from /proc */
    for (int i = 0; i < count; i++) {
        if (list[i].pid > 0 && list[i].memory_bytes == 0) {
            read_proc_stats(list[i].pid, &list[i].memory_bytes, &list[i].cpu_percent);
        }
    }
    return 0;
}

int systemd_get_unit_status(const char *name, SystemdScope scope, ProcessInfo *info) {
    if (!name || !info) return -1;
    char own_name[MAX_NAME_LEN]; /* name may point into *info */
    snprintf(own_name, sizeof(own_name), "%s", name);
    init_info(info, own_name, scope);
    return query_units(info, 1, scope);
}

int systemd_list_all(SystemdScope scope, ProcessInfo **out_list, int *out_count) {
    if (!out_list || !out_count) return -1;
    *out_list = NULL;
    *out_count = 0;

    char **names = NULL;
    int count = 0;
    if (unit_gen_list_names(scope, &names, &count) != 0 || count == 0) {
        unit_gen_free_names(names, count);
        return 0;
    }

    ProcessInfo *list = calloc((size_t)count, sizeof(ProcessInfo));
    if (!list) {
        unit_gen_free_names(names, count);
        return -1;
    }

    for (int i = 0; i < count; i++) init_info(&list[i], names[i], scope);
    unit_gen_free_names(names, count);
    query_units(list, count, scope);

    *out_list = list;
    *out_count = count;
    return 0;
}

void systemd_free_list(ProcessInfo *list, int count) {
    (void)count;
    free(list);
}

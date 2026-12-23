#include "app.h"
#include "unit_gen.h"
#include "dbus_systemd.h"
#include "config.h"
#include "updater.h"
#include "tui.h"
#include "watch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <getopt.h>
#include <unistd.h>
#include <libgen.h>
#include <limits.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <time.h>

static void print_usage(const char *prog) {
    (void)prog;
    printf("\033[38;5;208;1m🔥 fdash\033[0m \033[38;5;244mv%s - The ultra-lightweight systemd wrapper & process dashboard\033[0m\n\n", FIRE_VERSION);
    printf("\033[1mUSAGE:\033[0m\n");
    printf("  fdash [command] [options]\n\n");
    printf("\033[1mCOMMANDS:\033[0m\n");
    printf("  \033[38;5;51m(no args)\033[0m                 Launch the interactive live TUI dashboard\n");
    printf("  \033[38;5;51mmonit\033[0m                     Alias to launch the live TUI dashboard\n");
    printf("  \033[38;5;51mstart\033[0m <script|config.json> Start an app or start all apps from a config file\n");
    printf("  \033[38;5;51mstop\033[0m <name|all>            Stop a running app or all apps\n");
    printf("  \033[38;5;51mrestart\033[0m <name|all>         Restart an app or all apps\n");
    printf("  \033[38;5;51mdelete\033[0m <name|all>          Stop, unregister and delete service units\n");
    printf("  \033[38;5;51mlist\033[0m, \033[38;5;51mls\033[0m                 Print formatted status table and exit\n");
    printf("  \033[38;5;51mlogs\033[0m [name] [-f] [-n num]  Tail or view journal logs for an app\n");
    printf("  \033[38;5;51msave\033[0m                      Enable all units to auto-start on boot\n");
    printf("  \033[38;5;51mupdate\033[0m, \033[38;5;51mupgrade\033[0m [ver]      Check for updates and self-update fdash binary\n");
    printf("  \033[38;5;51mhelp\033[0m                      Show this help message\n\n");
    printf("\033[1mSTART OPTIONS:\033[0m\n");
    printf("  \033[38;5;214m--name, -n <name>\033[0m         Custom name for the process\n");
    printf("  \033[38;5;214m--watch, -w <path>\033[0m        Auto-restart on file change via systemd .path unit\n");
    printf("  \033[38;5;214m--ignore-watch <a,b>\033[0m     Files or folders that must not cause a restart, e.g. \"data,*.csv\"\n");
    printf("  \033[38;5;214m--run-as <user>\033[0m          User a --system app runs as (default: you, or the folder's owner)\n");
    printf("  \033[38;5;214m--cwd, -c <path>\033[0m          Working directory for the process\n");
    printf("  \033[38;5;214m--restart-sec <sec>\033[0m       Restart delay in seconds (default: 2)\n");
    printf("  \033[38;5;214m--restart-max-delay <sec>\033[0m Grow the restart delay up to this value (systemd 254+)\n");
    printf("  \033[38;5;214m--max-restarts <n>\033[0m        Give up after n quick crashes (default: %d, 0 = never)\n", DEFAULT_MAX_RESTARTS);
    printf("  \033[38;5;214m--max-memory <size>\033[0m       Kill and restart the app above this size, e.g. 300M or 1G\n");
    printf("  \033[38;5;214m--no-autorestart\033[0m          Run once, do not restart on exit or crash\n\n");
    printf("\033[1mGLOBAL FLAGS:\033[0m\n");
    printf("  \033[38;5;220m--user\033[0m                    Target systemd user scope (~/.config/systemd/user) [default]\n");
    printf("  \033[38;5;220m--system\033[0m                  Target systemd system scope (/etc/systemd/system)\n");
    printf("  \033[38;5;220m-v, --version\033[0m             Show version\n");
    printf("  \033[38;5;220m-h, --help\033[0m                Show help\n\n");
}

static int cmd_list(SystemdScope scope) {
    ProcessInfo *list = NULL;
    int count = 0;

    systemd_list_all(scope, &list, &count);

    printf("\033[38;5;208;1m🔥 fdash\033[0m \033[38;5;244mv%s\033[0m [Scope: \033[38;5;51;1m%s\033[0m]\n\n",
           FIRE_VERSION, scope == SCOPE_SYSTEM ? "SYSTEM" : "USER");

    if (count == 0) {
        printf("  No fdash managed applications found.\n");
        printf("  Start one with: fdash start <script>\n\n");
        return 0;
    }

    printf("  %-4s %-20s %-12s %-8s %-12s %-10s %-12s %-10s\n",
           "ID", "NAME", "STATUS", "PID", "MEMORY", "RESTARTS", "WATCH", "AUTOSTART");
    printf("  ──── ──────────────────── ──────────── ──────── ──────────── ────────── ──────────── ──────────\n");

    for (int i = 0; i < count; i++) {
        char mem_str[32];
        format_mem(list[i].memory_bytes, mem_str, sizeof(mem_str));

        char status_str[64];
        format_status_cell(&list[i], status_str, sizeof(status_str));

        char watch_str[64];
        format_watch_cell(list[i].watch_state, watch_str, sizeof(watch_str));

        char pid_str[16];
        if (list[i].pid > 0) {
            snprintf(pid_str, sizeof(pid_str), "%d", list[i].pid);
        } else {
            snprintf(pid_str, sizeof(pid_str), "-");
        }

        printf("  %-4d \033[1m%-20s\033[0m %s %-8s %-12s %-10u %s %-10s\n",
               i,
               list[i].name,
               status_str,
               pid_str,
               mem_str,
               list[i].restart_count,
               watch_str,
               list[i].enabled ? "\033[38;5;48menabled\033[0m" : "disabled");
    }
    printf("\n");

    systemd_free_list(list, count);
    return 0;
}

/* Returns 0 if the app was (re)started, 1 if it was already running unchanged, -1 on failure */
static int start_single_app(const AppService *app, SystemdScope scope) {
    char err_buf[256];

    struct stat cwd_st;
    if (app->cwd[0] != '/' || stat(app->cwd, &cwd_st) != 0 || !S_ISDIR(cwd_st.st_mode)) {
        printf("  \033[31;1mFAILED\033[0m to start %s: working directory '%s' does not exist\n", app->name, app->cwd);
        return -1;
    }
    size_t name_len = strlen(app->name);
    if (name_len >= 8 && strcmp(app->name + name_len - 8, "-restart") == 0) {
        printf("  \033[31;1mFAILED\033[0m to start %s: names ending in '-restart' are reserved for watch mode\n", app->name);
        return -1;
    }

    if (scope == SCOPE_SYSTEM) {
        char run_as[64];
        if (unit_gen_resolve_user(app, run_as, sizeof(run_as)) != 0) {
            printf("  \033[31;1mFAILED\033[0m to start %s: user '%s' does not exist\n", app->name, app->user);
            return -1;
        }
        printf("  Runs as user \033[1m%s\033[0m%s\n", run_as,
               app->user[0] ? "" : " (change with --run-as <user> or \"user\" in the config)");
        if (!app->user[0] && strcmp(run_as, "root") == 0) {
            printf("  \033[33;1mWarning:\033[0m as root, a bug in this app can damage the whole server. Prefer a normal user.\n");
        }
    }

    char *before = unit_gen_snapshot(app->name, scope);
    ProcessInfo info;
    bool was_running = before && systemd_get_unit_status(app->name, scope, &info) == 0 &&
                       strcmp(info.active_state, "inactive") != 0 &&
                       strcmp(info.active_state, "failed") != 0;

    printf("  Deploying unit \033[1m%s%s.service\033[0m... ", FIRE_UNIT_PREFIX, app->name);
    if (unit_gen_create_service(app, err_buf, sizeof(err_buf)) != 0) {
        printf("\033[31;1mFAILED\033[0m (%s)\n", err_buf);
        free(before);
        return -1;
    }
    printf("\033[32mOK\033[0m\n");

    char *after = unit_gen_snapshot(app->name, scope);
    bool changed = !before || !after || strcmp(before, after) != 0;
    free(before);
    free(after);

    if (app->watch[0]) {
        printf("  Deploying watch trigger \033[1m%s%s.path\033[0m (%s)... ",
               FIRE_UNIT_PREFIX, app->name, app->watch);
        int path_res = unit_gen_create_path(app, err_buf, sizeof(err_buf));
        if (path_res < 0) {
            printf("\033[31;1mFAILED\033[0m (%s)\n", err_buf);
        } else {
            printf("\033[32mOK\033[0m\n");
        }
        if (path_res == 1) {
            printf("  \033[33;1mWarning:\033[0m too many folders, only some are watched. Watch a smaller folder or use ignore_watch.\n");
        }
    } else if (unit_gen_has_watch(app->name, scope, NULL, 0)) {
        printf("  Removing old watch trigger... ");
        systemd_remove_watch(app->name, scope);
        unit_gen_delete_watch(app->name, scope);
        printf("\033[32mOK\033[0m\n");
    }

    printf("  Reloading systemd daemon... ");
    if (systemd_daemon_reload(scope) == 0) {
        printf("\033[32mOK\033[0m\n");
    } else {
        printf("\033[31;1mFAILED\033[0m\n");
    }

    if (was_running && !changed) {
        systemd_restart_watch(app->name, scope);
        printf("  \033[1m%s\033[0m is already running with these settings (use 'fdash restart %s' to restart it)\n",
               app->name, app->name);
        return 1;
    }

    int res;
    if (was_running) {
        printf("  Settings changed, restarting \033[1m%s\033[0m... ", app->name);
        res = systemd_restart_unit(app->name, scope);
    } else {
        printf("  Starting service \033[1m%s\033[0m... ", app->name);
        res = systemd_start_unit(app->name, scope);
    }
    if (res != 0) {
        printf("\033[31;1mFAILED\033[0m\n");
        return -1;
    }
    printf("\033[32mOK\033[0m\n");
    return 0;
}

static void warn_if_no_linger(SystemdScope scope) {
#if defined(__linux__)
    if (scope == SCOPE_USER && !systemd_linger_enabled()) {
        printf("\033[33;1mWarning:\033[0m these apps will stop when you log out. Run \033[1mfdash save\033[0m to keep them running.\n\n");
    }
#else
    (void)scope;
#endif
}

/* Parses a whole number in [0, MAX_RESTART_SETTING] */
static bool parse_count(const char *s, int *out) {
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < 0 || v > MAX_RESTART_SETTING) return false;
    *out = (int)v;
    return true;
}

typedef struct {
    char name[MAX_NAME_LEN];
    SystemdScope scope;
} AppRef;

/* Prints what the app itself wrote since the given time (systemd's own messages excluded) */
static void print_recent_output(const AppRef *app, time_t since) {
    char match[128], since_arg[40];
    snprintf(match, sizeof(match), "%s=%s%s.service",
             app->scope == SCOPE_USER ? "_SYSTEMD_USER_UNIT" : "_SYSTEMD_UNIT", FIRE_UNIT_PREFIX, app->name);
    snprintf(since_arg, sizeof(since_arg), "--since=@%lld", (long long)since);

    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        char *user_argv[] = {"journalctl", "--user", "-q", "--no-pager", "-o", "cat", "-n", "5", since_arg, match, NULL};
        char *system_argv[] = {"journalctl", "-q", "--no-pager", "-o", "cat", "-n", "5", since_arg, match, NULL};
        execvp("journalctl", app->scope == SCOPE_USER ? user_argv : system_argv);
        _exit(127);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}

/* systemd reports a start as successful as soon as the process exists. Watch freshly
 * started apps for two seconds and report the ones that died. Returns how many did. */
static int verify_started(const AppRef *apps, int count, time_t since) {
    if (count <= 0) return 0;
    ProcessInfo *infos = calloc((size_t)count, sizeof(ProcessInfo));
    bool *settled = calloc((size_t)count, sizeof(bool));
    if (!infos || !settled) {
        free(infos);
        free(settled);
        return 0;
    }

    printf("Checking that %s up...\n", count == 1 ? "it stays" : "they stay");
    fflush(stdout);

    for (int tick = 0; tick < 8; tick++) {
        usleep(250000);
        int pending = 0;
        for (int i = 0; i < count; i++) {
            if (settled[i]) continue;
            systemd_get_unit_status(apps[i].name, apps[i].scope, &infos[i]);
            const ProcessInfo *p = &infos[i];
            settled[i] = p->restart_count > 0 || app_is_restarting(p) ||
                         strcmp(p->active_state, "failed") == 0 ||
                         (strcmp(p->active_state, "inactive") == 0 && p->result[0]);
            if (!settled[i]) pending++;
        }
        if (pending == 0) break;
    }

    int dead = 0;
    for (int i = 0; i < count; i++) {
        const ProcessInfo *p = &infos[i];
        if (!settled[i]) {
            printf("  \033[32;1m✔\033[0m \033[1m%s\033[0m is running\n", p->name);
            continue;
        }
        if (p->run_once && strcmp(p->active_state, "inactive") == 0) {
            printf("  \033[32;1m✔\033[0m \033[1m%s\033[0m ran and finished\n", p->name);
            continue;
        }

        dead++;
        printf("  \033[31;1m✗ %s\033[0m ", p->name);
        if (strcmp(p->result, "exit-code") == 0) {
            printf("crashed right after starting (exit code %d)", p->exit_status);
        } else if (p->result[0] && strcmp(p->result, "success") != 0) {
            printf("died right after starting (%s)", p->result);
        } else {
            printf("exited right after starting. If it should only run once, use --no-autorestart");
        }
        printf("\n");
        print_recent_output(&apps[i], since);
        printf("    More: fdash logs %s%s\n", p->name, apps[i].scope == SCOPE_SYSTEM ? " --system" : "");
    }

    free(infos);
    free(settled);
    return dead;
}

/* Reports names that are not registered, so typos are not reported as success */
static bool require_app(const char *name, SystemdScope scope) {
    if (!is_valid_name(name)) {
        fprintf(stderr, "\033[31;1mError:\033[0m Invalid app name '%s'\n", name);
        return false;
    }
    if (unit_gen_exists(name, scope)) return true;

    fprintf(stderr, "\033[31;1mError:\033[0m No app named '%s'", name);
    SystemdScope other = scope == SCOPE_USER ? SCOPE_SYSTEM : SCOPE_USER;
    if (unit_gen_exists(name, other)) {
        fprintf(stderr, " in %s scope. It exists in %s scope: add %s\n",
                scope == SCOPE_USER ? "user" : "system",
                other == SCOPE_USER ? "user" : "system",
                other == SCOPE_USER ? "--user" : "--system");
    } else {
        fprintf(stderr, ". See 'fdash list'\n");
    }
    return false;
}

static int cmd_start(int argc, char **argv, SystemdScope scope) {
    char name[MAX_NAME_LEN] = "";
    char watch[MAX_PATH_LEN] = "";
    char cwd[MAX_PATH_LEN] = "";
    char run_user[64] = "";
    int restart_sec = DEFAULT_RESTART_SEC;
    int restart_max_delay = 0;
    int max_restarts = 0;
    bool no_autorestart = false;
    char max_memory[32] = "";
    char target[MAX_CMD_LEN] = "";
    bool auto_yes = false;
    AppService app;
    memset(&app, 0, sizeof(app));

    /* Parse start specific options */
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--name") == 0 || strcmp(argv[i], "-n") == 0) {
            if (i + 1 < argc) strncpy(name, argv[++i], sizeof(name) - 1);
        } else if (strcmp(argv[i], "--watch") == 0 || strcmp(argv[i], "-w") == 0) {
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                strncpy(watch, argv[++i], sizeof(watch) - 1);
            } else {
                /* Default watch to current directory */
                strncpy(watch, ".", sizeof(watch) - 1);
            }
        } else if (strcmp(argv[i], "--cwd") == 0 || strcmp(argv[i], "-c") == 0) {
            if (i + 1 < argc) strncpy(cwd, argv[++i], sizeof(cwd) - 1);
        } else if (strcmp(argv[i], "--run-as") == 0 || strcmp(argv[i], "--user-name") == 0) {
            if (i + 1 < argc) strncpy(run_user, argv[++i], sizeof(run_user) - 1);
        } else if (strcmp(argv[i], "--restart-sec") == 0) {
            if (i + 1 < argc) restart_sec = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ignore-watch") == 0) {
            const char *p = i + 1 < argc ? argv[++i] : "";
            do {
                size_t len = strcspn(p, ",");
                if (unit_gen_add_ignore(&app, p, len) != 0) {
                    fprintf(stderr, "\033[31;1mError:\033[0m --ignore-watch needs names or patterns, e.g. \"data,*.csv\"\n");
                    return 1;
                }
                p += len;
            } while (*p++ == ',');
        } else if (strcmp(argv[i], "--restart-max-delay") == 0) {
            if (i + 1 >= argc || !parse_count(argv[++i], &restart_max_delay)) {
                fprintf(stderr, "\033[31;1mError:\033[0m --restart-max-delay needs a number of seconds\n");
                return 1;
            }
        } else if (strcmp(argv[i], "--max-restarts") == 0) {
            if (i + 1 >= argc || !parse_count(argv[++i], &max_restarts)) {
                fprintf(stderr, "\033[31;1mError:\033[0m --max-restarts needs a number (0 = never give up)\n");
                return 1;
            }
            if (max_restarts == 0) max_restarts = -1;
        } else if (strcmp(argv[i], "--max-memory") == 0) {
            if (i + 1 >= argc || parse_memory_limit(argv[++i], max_memory, sizeof(max_memory)) != 0) {
                fprintf(stderr, "\033[31;1mError:\033[0m --max-memory needs a size such as 300M or 1G (minimum 1M)\n");
                return 1;
            }
        } else if (strcmp(argv[i], "--no-autorestart") == 0) {
            no_autorestart = true;
        } else if (strcmp(argv[i], "-y") == 0 || strcmp(argv[i], "--yes") == 0) {
            auto_yes = true;
        } else if (argv[i][0] != '-' && target[0] == '\0') {
            if (strlen(argv[i]) >= sizeof(target)) {
                fprintf(stderr, "\033[31;1mError:\033[0m Command is too long\n");
                return 1;
            }
            strncpy(target, argv[i], sizeof(target) - 1);
        }
    }

    /* Check if target is a JSON config file or config exists */
    bool is_config = false;
    bool auto_detected_config = false;
    size_t target_len = strlen(target);
    if (target_len > 5 && strcmp(target + target_len - 5, ".json") == 0 && strpbrk(target, " \t") == NULL) {
        is_config = true;
    } else if (target[0] == '\0') {
        char found_config[MAX_PATH_LEN];
        if (config_find_default(found_config, sizeof(found_config)) == 0) {
            strncpy(target, found_config, sizeof(target) - 1);
            is_config = true;
            auto_detected_config = true;
        }
    }

    if (is_config) {
        if (auto_detected_config && !auto_yes && isatty(STDIN_FILENO)) {
            printf("\033[38;5;208;1m🔥 fdash\033[0m: Found configuration file '\033[1m%s\033[0m' in current directory.\n", target);
            printf("Register and start all configured services? [y/N]: ");
            fflush(stdout);
            char answer[16] = {0};
            if (!fgets(answer, sizeof(answer), stdin) || (answer[0] != 'y' && answer[0] != 'Y')) {
                printf("Aborted.\n");
                return 0;
            }
        }

        printf("\033[38;5;208;1m🔥 fdash\033[0m: Loading configuration from '\033[1m%s\033[0m'...\n", target);
        AppService *apps = NULL;
        int count = 0;
        char err_buf[256];
        if (config_load(target, scope, &apps, &count, err_buf, sizeof(err_buf)) != 0) {
            fprintf(stderr, "\033[31;1mError loading config:\033[0m %s\n", err_buf);
            return 1;
        }

        printf("Found %d application%s defined in config.\n\n", count, count == 1 ? "" : "s");
        int failures = 0;
        int started = 0;
        time_t since = time(NULL);
        AppRef *refs = calloc((size_t)count, sizeof(AppRef));
        bool any_user_scope = false;
        for (int i = 0; i < count; i++) {
            if (!is_valid_name(apps[i].name)) {
                fprintf(stderr, "\033[31;1mError:\033[0m Invalid app name '%s' in config\n", apps[i].name);
                config_free(apps, count);
                free(refs);
                return 1;
            }
            if (run_user[0]) {
                strncpy(apps[i].user, run_user, sizeof(apps[i].user) - 1);
            }
            int res = start_single_app(&apps[i], apps[i].scope);
            if (res < 0) {
                failures++;
            } else if (res == 0 && refs) {
                snprintf(refs[started].name, sizeof(refs[started].name), "%s", apps[i].name);
                refs[started++].scope = apps[i].scope;
            }
            if (apps[i].scope == SCOPE_USER) any_user_scope = true;
            printf("\n");
        }
        config_free(apps, count);
        failures += verify_started(refs, started, since);
        free(refs);
        printf("\n");
        cmd_list(scope);
        if (any_user_scope) warn_if_no_linger(SCOPE_USER);
        return failures ? 1 : 0;
    }

    if (target[0] == '\0') {
        fprintf(stderr, "\033[31;1mError:\033[0m No script, command, or config file specified.\n");
        fprintf(stderr, "Usage: fdash start <script|command|config.json> [--name <name>]\n");
        return 1;
    }

    /* Target is a direct script or command */
    app.scope = scope;
    app.restart_sec = restart_sec;
    app.restart_max_delay = restart_max_delay;
    app.max_restarts = max_restarts;
    app.no_autorestart = no_autorestart;
    snprintf(app.max_memory, sizeof(app.max_memory), "%s", max_memory);
    if (run_user[0]) {
        strncpy(app.user, run_user, sizeof(app.user) - 1);
    }

    /* App name */
    if (name[0]) {
        snprintf(app.name, sizeof(app.name), "%s", name);
    } else {
        /* Derive name from target */
        char tmp_target[MAX_CMD_LEN];
        snprintf(tmp_target, sizeof(tmp_target), "%s", target);
        char *bname = basename(tmp_target);
        char *dot = strrchr(bname, '.');
        if (dot && dot != bname) *dot = '\0';
        snprintf(app.name, sizeof(app.name), "%s", bname);
    }

    if (!is_valid_name(app.name)) {
        fprintf(stderr, "\033[31;1mError:\033[0m Invalid app name: '%s'. Name must contain only alphanumeric characters, dashes, dots, or underscores.\n", app.name);
        return 1;
    }

    /* CWD */
    if (cwd[0]) {
        char resolved[PATH_MAX];
        snprintf(app.cwd, sizeof(app.cwd), "%s", realpath(cwd, resolved) ? resolved : cwd);
    } else {
        if (!getcwd(app.cwd, sizeof(app.cwd))) {
            snprintf(app.cwd, sizeof(app.cwd), ".");
        }
    }

    if (unit_gen_resolve_script(target, app.cwd, app.script, sizeof(app.script)) != 0) {
        fprintf(stderr, "\033[31;1mError:\033[0m Command is too long\n");
        return 1;
    }

    /* Watch */
    if (watch[0]) {
        if (watch[0] == '/') {
            snprintf(app.watch, sizeof(app.watch), "%s", watch);
        } else {
            snprintf(app.watch, sizeof(app.watch), "%s/%s", app.cwd, watch);
        }
    }

    printf("\033[38;5;208;1m🔥 fdash\033[0m: Registering app '\033[1m%s\033[0m'...\n", app.name);
    time_t since = time(NULL);
    int start_res = start_single_app(&app, scope);
    if (start_res == 0) {
        AppRef ref;
        snprintf(ref.name, sizeof(ref.name), "%s", app.name);
        ref.scope = scope;
        if (verify_started(&ref, 1, since) > 0) start_res = -1;
    }
    printf("\n");
    cmd_list(scope);
    warn_if_no_linger(scope);
    return start_res >= 0 ? 0 : 1;
}

static int cmd_stop(const char *target, SystemdScope scope) {
    if (!target || !*target) {
        fprintf(stderr, "\033[31;1mError:\033[0m Missing app name or 'all'\n");
        return 1;
    }

    int status = 0;
    if (strcmp(target, "all") == 0) {
        char **names = NULL;
        int count = 0;
        unit_gen_list_names(scope, &names, &count);
        for (int i = 0; i < count; i++) {
            printf("Stopping '\033[1m%s\033[0m'... ", names[i]);
            if (systemd_stop_unit(names[i], scope) == 0) {
                printf("\033[32mOK\033[0m\n");
            } else {
                printf("\033[31mFAILED\033[0m\n");
                status = 1;
            }
        }
        unit_gen_free_names(names, count);
    } else {
        if (!require_app(target, scope)) return 1;
        printf("Stopping '\033[1m%s\033[0m'... ", target);
        if (systemd_stop_unit(target, scope) == 0) {
            printf("\033[32mOK\033[0m\n");
        } else {
            printf("\033[31mFAILED\033[0m\n");
            status = 1;
        }
    }
    return status;
}

static int cmd_restart(const char *target, SystemdScope scope) {
    if (!target || !*target) {
        fprintf(stderr, "\033[31;1mError:\033[0m Missing app name or 'all'\n");
        return 1;
    }

    int status = 0;
    time_t since = time(NULL);
    if (strcmp(target, "all") == 0) {
        char **names = NULL;
        int count = 0;
        unit_gen_list_names(scope, &names, &count);
        AppRef *refs = calloc((size_t)count + 1, sizeof(AppRef));
        int restarted = 0;
        for (int i = 0; i < count; i++) {
            printf("Restarting '\033[1m%s\033[0m'... ", names[i]);
            if (systemd_restart_unit(names[i], scope) == 0) {
                if (refs) {
                    snprintf(refs[restarted].name, sizeof(refs[restarted].name), "%s", names[i]);
                    refs[restarted++].scope = scope;
                }
                printf("\033[32mOK\033[0m\n");
            } else {
                printf("\033[31mFAILED\033[0m\n");
                status = 1;
            }
        }
        unit_gen_free_names(names, count);
        if (verify_started(refs, restarted, since) > 0) status = 1;
        free(refs);
    } else {
        if (!require_app(target, scope)) return 1;
        printf("Restarting '\033[1m%s\033[0m'... ", target);
        if (systemd_restart_unit(target, scope) == 0) {
            printf("\033[32mOK\033[0m\n");
            AppRef ref;
            snprintf(ref.name, sizeof(ref.name), "%s", target);
            ref.scope = scope;
            if (verify_started(&ref, 1, since) > 0) status = 1;
        } else {
            printf("\033[31mFAILED\033[0m\n");
            status = 1;
        }
    }
    return status;
}

static int cmd_delete(const char *target, SystemdScope scope) {
    if (!target || !*target) {
        fprintf(stderr, "\033[31;1mError:\033[0m Missing app name or 'all'\n");
        return 1;
    }

    int status = 0;
    if (strcmp(target, "all") == 0) {
        char **names = NULL;
        int count = 0;
        unit_gen_list_names(scope, &names, &count);
        for (int i = 0; i < count; i++) {
            printf("Deleting '\033[1m%s\033[0m'... ", names[i]);
            systemd_stop_unit(names[i], scope);
            systemd_disable_unit(names[i], scope);
            if (unit_gen_delete(names[i], scope, NULL, 0) == 0) {
                printf("\033[32mOK\033[0m\n");
            } else {
                printf("\033[31mFAILED\033[0m\n");
                status = 1;
            }
        }
        unit_gen_free_names(names, count);
        systemd_daemon_reload(scope);
    } else {
        if (!require_app(target, scope)) return 1;
        printf("Deleting '\033[1m%s\033[0m'... ", target);
        systemd_stop_unit(target, scope);
        systemd_disable_unit(target, scope);
        if (unit_gen_delete(target, scope, NULL, 0) == 0) {
            printf("\033[32mOK\033[0m\n");
        } else {
            printf("\033[31mFAILED\033[0m\n");
            status = 1;
        }
        systemd_daemon_reload(scope);
    }
    return status;
}

static int cmd_save(SystemdScope scope) {
    char **names = NULL;
    int count = 0;
    unit_gen_list_names(scope, &names, &count);
    if (count == 0) {
        printf("No fdash services found to save.\n");
        return 0;
    }

    int status = 0;
    printf("\033[38;5;208;1m🔥 fdash\033[0m: Enabling %d services to persist on boot...\n", count);
    for (int i = 0; i < count; i++) {
        printf("  Enabling \033[1m%s\033[0m... ", names[i]);
        if (systemd_enable_unit(names[i], scope) == 0) {
            printf("\033[32mOK\033[0m\n");
        } else {
            printf("\033[31mFAILED\033[0m\n");
            status = 1;
        }
    }
    unit_gen_free_names(names, count);

#if defined(__linux__)
    /* User services only run while the user is logged in unless lingering is on */
    if (scope == SCOPE_USER) {
        printf("  Keeping apps running after logout and at boot... ");
        if (systemd_enable_linger() == 0) {
            printf("\033[32mOK\033[0m\n");
        } else {
            printf("\033[31mFAILED\033[0m\n");
            printf("\nYour apps will stop when you log out and will not start at boot until you run:\n\n");
            printf("  \033[1msudo loginctl enable-linger %s\033[0m\n\n", systemd_current_user());
            status = 1;
        }
    }
#endif

    if (status == 0) {
        printf("✔ All fdash services enabled for auto-start.\n");
    }
    return status;
}

static int cmd_logs(int argc, char **argv, SystemdScope scope) {
    char name[MAX_NAME_LEN] = "";
    bool follow = false;
    int lines = 50;

    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-f") == 0 || strcmp(argv[i], "--follow") == 0) {
            follow = true;
        } else if (strcmp(argv[i], "-n") == 0 || strcmp(argv[i], "--lines") == 0) {
            if (i + 1 < argc) lines = atoi(argv[++i]);
        } else if (argv[i][0] != '-' && name[0] == '\0') {
            strncpy(name, argv[i], sizeof(name) - 1);
        }
    }

    if (name[0] && !require_app(name, scope)) return 1;

    char unit_pattern[128];
    if (name[0]) {
        snprintf(unit_pattern, sizeof(unit_pattern), "%s%s.service", FIRE_UNIT_PREFIX, name);
    } else {
        snprintf(unit_pattern, sizeof(unit_pattern), "%s*.service", FIRE_UNIT_PREFIX);
    }

    char lines_buf[32];
    snprintf(lines_buf, sizeof(lines_buf), "%d", lines);

    char *jargs[16];
    int idx = 0;
    jargs[idx++] = "journalctl";
    if (scope == SCOPE_USER) jargs[idx++] = "--user";
    jargs[idx++] = "-u";
    jargs[idx++] = unit_pattern;
    jargs[idx++] = "-n";
    jargs[idx++] = lines_buf;
    if (follow) {
        jargs[idx++] = "-f";
    } else {
        jargs[idx++] = "--no-pager";
    }
    jargs[idx] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    if (pid == 0) {
        execvp(jargs[0], jargs);
        _exit(127);
    }
    int wait_status = 0;
    waitpid(pid, &wait_status, 0);
    return WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : 1;
}

static int cmd_update(int argc, char **argv) {
    const char *ver = (argc > 0 && argv[0] && argv[0][0]) ? argv[0] : NULL;
    return updater_self_update(ver) == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    SystemdScope scope = SCOPE_USER;

    /* Parse global flags */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--system") == 0) {
            scope = SCOPE_SYSTEM;
        } else if (strcmp(argv[i], "--user") == 0) {
            scope = SCOPE_USER;
        } else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("fdash version %s\n", FIRE_VERSION);
            return 0;
        } else if (strcmp(argv[i], "--update") == 0) {
            return cmd_update(0, NULL);
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
    }

    /* Dynamically allocate filtered_args to prevent stack buffer overflow */
    char **filtered_args = calloc((size_t)argc + 1, sizeof(char *));
    if (!filtered_args) {
        fprintf(stderr, "Out of memory\n");
        return 1;
    }

    int filtered_count = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--system") == 0 || strcmp(argv[i], "--user") == 0) {
            continue;
        }
        filtered_args[filtered_count++] = argv[i];
    }

    /* Default with no subcommands: Launch interactive TUI */
    if (filtered_count == 0 || strcmp(filtered_args[0], "monit") == 0) {
        free(filtered_args);
        if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
            return cmd_list(scope); /* no terminal to draw on, e.g. in a script */
        }
        return tui_run(scope);
    }

    const char *subcmd = filtered_args[0];
    int res = 0;

    if (strcmp(subcmd, "start") == 0) {
        res = cmd_start(filtered_count - 1, &filtered_args[1], scope);
    } else if (strcmp(subcmd, "stop") == 0) {
        const char *target = filtered_count > 1 ? filtered_args[1] : NULL;
        res = cmd_stop(target, scope);
    } else if (strcmp(subcmd, "restart") == 0) {
        const char *target = filtered_count > 1 ? filtered_args[1] : NULL;
        res = cmd_restart(target, scope);
    } else if (strcmp(subcmd, "delete") == 0 || strcmp(subcmd, "del") == 0) {
        const char *target = filtered_count > 1 ? filtered_args[1] : NULL;
        res = cmd_delete(target, scope);
    } else if (strcmp(subcmd, "list") == 0 || strcmp(subcmd, "ls") == 0) {
        res = cmd_list(scope);
    } else if (strcmp(subcmd, "logs") == 0 || strcmp(subcmd, "log") == 0) {
        res = cmd_logs(filtered_count - 1, &filtered_args[1], scope);
    } else if (strcmp(subcmd, "_watch-check") == 0 && filtered_count > 1) {
        res = watch_run_check(filtered_args[1], scope); /* internal: run by fire-<name>-restart.service */
    } else if (strcmp(subcmd, "save") == 0) {
        res = cmd_save(scope);
    } else if (strcmp(subcmd, "update") == 0 || strcmp(subcmd, "upgrade") == 0) {
        res = cmd_update(filtered_count - 1, &filtered_args[1]);
    } else {
        fprintf(stderr, "\033[31;1mUnknown command:\033[0m '%s'\n\n", subcmd);
        print_usage(argv[0]);
        res = 1;
    }

    free(filtered_args);
    return res;
}

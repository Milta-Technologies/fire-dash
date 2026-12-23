#include "unit_gen.h"
#include "updater.h"
#include "watch.h"
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <errno.h>

static int make_dir_p(const char *dir, mode_t mode) {
    char tmp[MAX_PATH_LEN];
    char *p = NULL;
    size_t len;

    snprintf(tmp, sizeof(tmp), "%s", dir);
    len = strlen(tmp);
    if (len == 0) return -1;
    if (tmp[len - 1] == '/') {
        tmp[len - 1] = 0;
    }

    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

bool is_valid_name(const char *name) {
    if (!name || !*name) return false;
    for (const char *p = name; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_' && *p != '.') {
            return false;
        }
    }
    return true;
}

int unit_gen_get_dir(SystemdScope scope, char *out_path, size_t max_len) {
    if (!out_path || max_len == 0) return -1;

    if (scope == SCOPE_SYSTEM) {
        snprintf(out_path, max_len, "/etc/systemd/system");
    } else {
        const char *xdg = getenv("XDG_CONFIG_HOME");
        if (xdg && *xdg) {
            snprintf(out_path, max_len, "%s/systemd/user", xdg);
        } else {
            const char *home = getenv("HOME");
            if (!home || !*home) {
                return -1;
            }
            snprintf(out_path, max_len, "%s/.config/systemd/user", home);
        }
        if (make_dir_p(out_path, 0755) != 0) {
            return -1;
        }
    }
    return 0;
}

int parse_memory_limit(const char *in, char *out, size_t out_len) {
    if (!in || !out || out_len == 0) return -1;
    while (isspace((unsigned char)*in)) in++;
    if (!isdigit((unsigned char)*in)) return -1;

    char *end = NULL;
    double value = strtod(in, &end);
    while (isspace((unsigned char)*end)) end++;

    double mult = 1.0;
    switch (toupper((unsigned char)*end)) {
        case 'K': mult = 1024.0; end++; break;
        case 'M': mult = 1024.0 * 1024; end++; break;
        case 'G': mult = 1024.0 * 1024 * 1024; end++; break;
        case 'T': mult = 1024.0 * 1024 * 1024 * 1024; end++; break;
        default: break;
    }
    if (toupper((unsigned char)*end) == 'B') end++;
    while (isspace((unsigned char)*end)) end++;
    if (*end != '\0') return -1;

    double bytes = value * mult;
    /* Under 1 MB nothing can start: almost certainly a missing unit suffix */
    if (!(bytes >= 1024.0 * 1024) || bytes > 1e15) return -1;

    snprintf(out, out_len, "%llu", (unsigned long long)bytes);
    return 0;
}

int unit_gen_resolve_script(const char *cmd, const char *cwd, char *out, size_t out_len) {
    static const struct { const char *ext; const char *interpreter; } known[] = {
        { ".js", "node" }, { ".mjs", "node" }, { ".cjs", "node" },
        { ".py", "python3" }, { ".sh", "bash" },
    };
    const char *interpreter = NULL;
    size_t word_len = strcspn(cmd, " \t\n");

    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        size_t ext_len = strlen(known[i].ext);
        if (word_len > ext_len && strncmp(cmd + word_len - ext_len, known[i].ext, ext_len) == 0) {
            interpreter = known[i].interpreter;
        }
    }

    if (interpreter) {
        char path[MAX_CMD_LEN + MAX_PATH_LEN + 2];
        struct stat st;
        if (cmd[0] == '/') {
            snprintf(path, sizeof(path), "%.*s", (int)word_len, cmd);
        } else {
            snprintf(path, sizeof(path), "%s/%.*s", cwd, (int)word_len, cmd);
        }
        bool is_file = stat(path, &st) == 0 && S_ISREG(st.st_mode);
        /* An executable given with a path runs through its own shebang */
        bool runs_itself = memchr(cmd, '/', word_len) != NULL && access(path, X_OK) == 0;
        if (!is_file || runs_itself) interpreter = NULL;
    }

    int n = interpreter ? snprintf(out, out_len, "%s %s", interpreter, cmd)
                        : snprintf(out, out_len, "%s", cmd);
    return (n < 0 || (size_t)n >= out_len) ? -1 : 0;
}

bool unit_gen_exists(const char *name, SystemdScope scope) {
    char dir[MAX_PATH_LEN];
    char path[MAX_PATH_LEN + MAX_NAME_LEN + 32];
    if (!is_valid_name(name) || unit_gen_get_dir(scope, dir, sizeof(dir)) != 0) return false;
    snprintf(path, sizeof(path), "%s/%s%s.service", dir, FIRE_UNIT_PREFIX, name);
    return access(path, F_OK) == 0;
}

/* Writes a path, escaping systemd's % specifiers */
static void write_path_value(FILE *fp, const char *path) {
    for (const char *s = path; *s; s++) {
        if (*s == '%') fputc('%', fp);
        fputc(*s, fp);
    }
}

/* Writes ExecStart= so that the command runs exactly as it would in a shell */
static void write_exec_start(FILE *fp, const char *cmd) {
    bool absolute = cmd[0] == '/';
    if (absolute && strpbrk(cmd, ";|&><`$*?~()[]{}#!\\\"'\n") == NULL) {
        fprintf(fp, "ExecStart=");
        write_path_value(fp, cmd);
        fputc('\n', fp);
        return;
    }

    /* Login shell for bare commands so that user PATH setup (nvm etc.) applies */
    fprintf(fp, "ExecStart=/bin/bash %s \"", absolute ? "-c" : "-lc");
    for (const char *s = cmd; *s; s++) {
        switch (*s) {
            case '\\': fputs("\\\\", fp); break;
            case '"':  fputs("\\\"", fp); break;
            case '\n': fputs("\\n", fp); break;
            case '$':  fputs("$$", fp); break;   /* systemd's own variable expansion */
            case '%':  fputs("%%", fp); break;   /* systemd's specifiers */
            default:   fputc(*s, fp); break;
        }
    }
    fputs("\"\n", fp);
}

int unit_gen_resolve_user(const AppService *app, char *out, size_t out_len) {
    const char *sudo_user = getenv("SUDO_USER");
    struct stat st;
    struct passwd *pw = NULL;

    if (app->user[0]) {
        pw = getpwnam(app->user);
        if (!pw) return -1;
    } else if (sudo_user && *sudo_user && strcmp(sudo_user, "root") != 0) {
        pw = getpwnam(sudo_user);
    }
    if (!pw && app->cwd[0] && stat(app->cwd, &st) == 0) pw = getpwuid(st.st_uid);

    snprintf(out, out_len, "%s", pw ? pw->pw_name : "root");
    return 0;
}

int unit_gen_add_ignore(AppService *app, const char *pattern, size_t len) {
    if (len >= 2 && strncmp(pattern, "./", 2) == 0) {
        pattern += 2;
        len -= 2;
    }
    while (len > 0 && pattern[len - 1] == '/') len--;
    size_t used = strlen(app->ignore_watch);
    if (len == 0 || memchr(pattern, '\n', len) || used + len + 2 > sizeof(app->ignore_watch)) return -1;
    memcpy(app->ignore_watch + used, pattern, len);
    app->ignore_watch[used + len] = '\n';
    app->ignore_watch[used + len + 1] = '\0';
    return 0;
}

int unit_gen_create_service(const AppService *app, char *err_buf, size_t err_len) {
    char dir[MAX_PATH_LEN];
    char file_path[MAX_PATH_LEN];
    char env_file_path[MAX_PATH_LEN];
    FILE *fp;

    if (!app || !is_valid_name(app->name)) {
        if (err_buf) snprintf(err_buf, err_len, "Invalid app name: '%s'", app ? app->name : "NULL");
        return -1;
    }

    if (unit_gen_get_dir(app->scope, dir, sizeof(dir)) != 0) {
        if (err_buf) snprintf(err_buf, err_len, "Failed to resolve systemd unit directory");
        return -1;
    }

    /* If app has environment variables, isolate them to a 0600 file */
    if (app->env_count > 0) {
        snprintf(env_file_path, sizeof(env_file_path), "%s/%s%s.env", dir, FIRE_UNIT_PREFIX, app->name);
        FILE *efp = fopen(env_file_path, "w");
        if (!efp) {
            if (err_buf) snprintf(err_buf, err_len, "Cannot open env file '%s': %s", env_file_path, strerror(errno));
            return -1;
        }
        for (int i = 0; i < app->env_count; i++) {
            /* Quoted, so that # \\ " and spaces in passwords survive */
            fprintf(efp, "%s=\"", app->envs[i].key);
            for (const char *s = app->envs[i].value; *s; s++) {
                if (strchr("\\\"$`", *s)) fputc('\\', efp);
                fputc(*s, efp);
            }
            fputs("\"\n", efp);
        }
        fclose(efp);
        chmod(env_file_path, 0600);
    } else {
        /* env was removed from the config: do not leave old secrets on disk */
        snprintf(env_file_path, sizeof(env_file_path), "%s/%s%s.env", dir, FIRE_UNIT_PREFIX, app->name);
        unlink(env_file_path);
    }

    snprintf(file_path, sizeof(file_path), "%s/%s%s.service", dir, FIRE_UNIT_PREFIX, app->name);

    fp = fopen(file_path, "w");
    if (!fp) {
        if (err_buf) snprintf(err_buf, err_len, "Cannot open '%s' for writing: %s", file_path, strerror(errno));
        return -1;
    }

    fprintf(fp, "# Generated by fire-dash v%s\n", FIRE_VERSION);
    fprintf(fp, "[Unit]\n");
    fprintf(fp, "Description=fire-dash service: %s\n", app->name);
    fprintf(fp, "After=network.target\n");

    int restart_sec = app->restart_sec > 0 ? app->restart_sec : DEFAULT_RESTART_SEC;
    if (app->max_restarts < 0) {
        fprintf(fp, "StartLimitIntervalSec=0\n\n");
    } else {
        /* Give up after max_restarts restarts if the app keeps dying within ~30s of starting.
         * The window must be longer than the restart delays or the limit would never be hit. */
        int burst = (app->max_restarts > 0 ? app->max_restarts : DEFAULT_MAX_RESTARTS) + 1;
        int delay = app->restart_max_delay > restart_sec ? app->restart_max_delay : restart_sec;
        fprintf(fp, "StartLimitIntervalSec=%lld\n", (long long)burst * ((long long)delay + 30));
        fprintf(fp, "StartLimitBurst=%d\n\n", burst);
    }

    fprintf(fp, "[Service]\n");
    fprintf(fp, "Type=simple\n");

    if (app->scope == SCOPE_SYSTEM) {
        char svc_user[64];
        if (unit_gen_resolve_user(app, svc_user, sizeof(svc_user)) != 0) {
            snprintf(svc_user, sizeof(svc_user), "%s", app->user); /* systemd reports the unknown user */
        }
        /* Also written for root, because systemd only sets HOME when there is a User= */
        fprintf(fp, "User=%s\n", svc_user);

        /* No ProtectHome: apps commonly live and store data in /home, and file permissions
         * already keep a normal user out of other people's files. */
        fprintf(fp, "NoNewPrivileges=yes\n");
        fprintf(fp, "ProtectSystem=full\n");
        fprintf(fp, "PrivateTmp=yes\n");
    }

    if (app->cwd[0]) {
        fprintf(fp, "WorkingDirectory=");
        write_path_value(fp, app->cwd);
        fputc('\n', fp);
    }

    write_exec_start(fp, app->script);
    fprintf(fp, "Restart=%s\n", app->no_autorestart ? "no" : "always");
    fprintf(fp, "RestartSec=%d\n", restart_sec);
    if (app->restart_max_delay > restart_sec) {
        fprintf(fp, "RestartSteps=5\n");
        fprintf(fp, "RestartMaxDelaySec=%d\n", app->restart_max_delay);
    }
    if (app->max_memory[0]) {
        /* No swap, otherwise a leak would fill the server's swap before being stopped */
        fprintf(fp, "MemoryMax=%s\n", app->max_memory);
        fprintf(fp, "MemorySwapMax=0\n");
    }
    fprintf(fp, "StandardOutput=journal\n");
    fprintf(fp, "StandardError=journal\n");
    fprintf(fp, "CPUAccounting=yes\n");
    fprintf(fp, "MemoryAccounting=yes\n");
    fprintf(fp, "TasksAccounting=yes\n");

    /* Reference isolated environment file if present */
    if (app->env_count > 0) {
        fprintf(fp, "EnvironmentFile=%s\n", env_file_path);
    }

    if (app->scope == SCOPE_SYSTEM) {
        /* Clean standard PATH for system units */
        fprintf(fp, "Environment=\"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin\"\n");
    } else {
        const char *cur_path = getenv("PATH");
        if (cur_path && *cur_path) {
            fprintf(fp, "Environment=\"PATH=%s:/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin\"\n", cur_path);
        } else {
            fprintf(fp, "Environment=\"PATH=/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin\"\n");
        }
        const char *home = getenv("HOME");
        if (home && *home) {
            fprintf(fp, "Environment=\"HOME=%s\"\n", home);
        }
        const char *user = getenv("USER");
        if (user && *user) {
            fprintf(fp, "Environment=\"USER=%s\"\n", user);
        }
    }

    fprintf(fp, "\n[Install]\n");
    if (app->scope == SCOPE_SYSTEM) {
        fprintf(fp, "WantedBy=multi-user.target\n");
    } else {
        fprintf(fp, "WantedBy=default.target\n");
    }

    fclose(fp);
    chmod(file_path, 0644);
    return 0;
}

int unit_gen_create_restart_service(const AppService *app, char *err_buf, size_t err_len) {
    char dir[MAX_PATH_LEN];
    char file_path[MAX_PATH_LEN];
    FILE *fp;

    if (!app || !is_valid_name(app->name)) {
        if (err_buf) snprintf(err_buf, err_len, "Invalid app name: '%s'", app ? app->name : "NULL");
        return -1;
    }

    if (unit_gen_get_dir(app->scope, dir, sizeof(dir)) != 0) {
        if (err_buf) snprintf(err_buf, err_len, "Failed to resolve systemd unit directory");
        return -1;
    }

    snprintf(file_path, sizeof(file_path), "%s/%s%s-restart.service", dir, FIRE_UNIT_PREFIX, app->name);

    fp = fopen(file_path, "w");
    if (!fp) {
        if (err_buf) snprintf(err_buf, err_len, "Cannot open '%s' for writing: %s", file_path, strerror(errno));
        return -1;
    }

    fprintf(fp, "# Generated by fire-dash v%s (watch restart helper)\n", FIRE_VERSION);
    char self_path[MAX_PATH_LEN];
    if (updater_get_self_path(self_path, sizeof(self_path)) != 0) {
        snprintf(self_path, sizeof(self_path), "/usr/local/bin/fdash");
    }

    fprintf(fp, "[Unit]\n");
    fprintf(fp, "Description=Restart fire-dash service: %s on change\n", app->name);
    /* The check limits restarts itself, and must keep running while an app writes ignored files */
    fprintf(fp, "StartLimitIntervalSec=0\n\n");

    fprintf(fp, "[Service]\n");
    fprintf(fp, "Type=oneshot\n");
    /* Without this, systemd would log every single check */
    fprintf(fp, "LogLevelMax=warning\n");
    fprintf(fp, "ExecStart=\"");
    write_path_value(fp, self_path);
    fprintf(fp, "\" %s _watch-check %s\n", app->scope == SCOPE_USER ? "--user" : "--system", app->name);

    fclose(fp);
    chmod(file_path, 0644);
    return 0;
}

/* systemd opens one inotify instance per PathModified= line and Linux allows 128 per user */
#define MAX_WATCH_DIRS 100

static void write_recursive_watch_paths(FILE *fp, const char *dir, size_t root_len,
                                        const char *ignores, int *count, int depth) {
    DIR *d = opendir(dir);
    if (!d) return;

    struct dirent *entry;
    while (*count <= MAX_WATCH_DIRS && depth < 32 && (entry = readdir(d)) != NULL) {
        if (watch_skip_dir(entry->d_name)) continue;

        char subpath[MAX_PATH_LEN];
        int n = snprintf(subpath, sizeof(subpath), "%s/%s", dir, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(subpath)) continue;

        struct stat st;
        if (lstat(subpath, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (watch_is_ignored(ignores, subpath + root_len + 1)) continue;

        if (++*count > MAX_WATCH_DIRS) break;
        fprintf(fp, "PathModified=");
        write_path_value(fp, subpath);
        fputc('\n', fp);
        write_recursive_watch_paths(fp, subpath, root_len, ignores, count, depth + 1);
    }
    closedir(d);
}

int unit_gen_create_path(const AppService *app, char *err_buf, size_t err_len) {
    char dir[MAX_PATH_LEN];
    char file_path[MAX_PATH_LEN];
    FILE *fp;

    if (!app || !app->watch[0]) return 0; /* Nothing to create */

    if (!is_valid_name(app->name)) {
        if (err_buf) snprintf(err_buf, err_len, "Invalid app name: '%s'", app->name);
        return -1;
    }

    if (unit_gen_get_dir(app->scope, dir, sizeof(dir)) != 0) {
        if (err_buf) snprintf(err_buf, err_len, "Failed to resolve systemd unit directory");
        return -1;
    }

    /* Also create the companion restart service */
    if (unit_gen_create_restart_service(app, err_buf, err_len) != 0) {
        return -1;
    }

    snprintf(file_path, sizeof(file_path), "%s/%s%s.path", dir, FIRE_UNIT_PREFIX, app->name);

    fp = fopen(file_path, "w");
    if (!fp) {
        if (err_buf) snprintf(err_buf, err_len, "Cannot open '%s' for writing: %s", file_path, strerror(errno));
        return -1;
    }

    fprintf(fp, "# Generated by fire-dash v%s\n", FIRE_VERSION);
    fprintf(fp, "[Unit]\n");
    fprintf(fp, "Description=fire-dash watch trigger for %s\n\n", app->name);

    fprintf(fp, "[Path]\n");
    for (const char *p = app->ignore_watch; *p; p += strcspn(p, "\n") + 1) {
        fprintf(fp, "# fdash-ignore: %.*s\n", (int)strcspn(p, "\n"), p);
    }
    fprintf(fp, "PathModified=");
    write_path_value(fp, app->watch);
    fputc('\n', fp);

    struct stat st;
    int count = 1;
    if (stat(app->watch, &st) == 0 && S_ISDIR(st.st_mode)) {
        write_recursive_watch_paths(fp, app->watch, strlen(app->watch), app->ignore_watch, &count, 0);
    }

    fprintf(fp, "Unit=%s%s-restart.service\n\n", FIRE_UNIT_PREFIX, app->name);

    fprintf(fp, "[Install]\n");
    if (app->scope == SCOPE_SYSTEM) {
        fprintf(fp, "WantedBy=multi-user.target\n");
    } else {
        fprintf(fp, "WantedBy=default.target\n");
    }

    fclose(fp);
    chmod(file_path, 0644);
    return count > MAX_WATCH_DIRS ? 1 : 0;
}

int unit_gen_delete(const char *name, SystemdScope scope, char *err_buf, size_t err_len) {
    char dir[MAX_PATH_LEN];
    char service_path[MAX_PATH_LEN];
    char path_path[MAX_PATH_LEN];
    char restart_path[MAX_PATH_LEN];
    char env_path[MAX_PATH_LEN];

    if (!name || !is_valid_name(name)) {
        if (err_buf) snprintf(err_buf, err_len, "Invalid name: '%s'", name ? name : "NULL");
        return -1;
    }

    if (unit_gen_get_dir(scope, dir, sizeof(dir)) != 0) {
        if (err_buf) snprintf(err_buf, err_len, "Failed to resolve unit directory");
        return -1;
    }

    snprintf(service_path, sizeof(service_path), "%s/%s%s.service", dir, FIRE_UNIT_PREFIX, name);
    snprintf(path_path, sizeof(path_path), "%s/%s%s.path", dir, FIRE_UNIT_PREFIX, name);
    snprintf(restart_path, sizeof(restart_path), "%s/%s%s-restart.service", dir, FIRE_UNIT_PREFIX, name);
    snprintf(env_path, sizeof(env_path), "%s/%s%s.env", dir, FIRE_UNIT_PREFIX, name);

    unlink(service_path);
    unlink(path_path);
    unlink(restart_path);
    unlink(env_path);
    return 0;
}

int unit_gen_delete_watch(const char *name, SystemdScope scope) {
    char dir[MAX_PATH_LEN];
    char path[MAX_PATH_LEN + MAX_NAME_LEN + 32];

    if (!is_valid_name(name) || unit_gen_get_dir(scope, dir, sizeof(dir)) != 0) return -1;

    snprintf(path, sizeof(path), "%s/%s%s.path", dir, FIRE_UNIT_PREFIX, name);
    unlink(path);
    snprintf(path, sizeof(path), "%s/%s%s-restart.service", dir, FIRE_UNIT_PREFIX, name);
    unlink(path);
    return 0;
}

char *unit_gen_snapshot(const char *name, SystemdScope scope) {
    static const char *const suffixes[] = { ".service", ".env" };
    char dir[MAX_PATH_LEN];
    char path[MAX_PATH_LEN + MAX_NAME_LEN + 32];
    char *buf = NULL;
    size_t len = 0;

    if (!is_valid_name(name) || unit_gen_get_dir(scope, dir, sizeof(dir)) != 0) return NULL;

    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/%s%s%s", dir, FIRE_UNIT_PREFIX, name, suffixes[i]);
        FILE *fp = fopen(path, "r");
        if (!fp) {
            if (i == 0) return NULL;
            break;
        }
        char chunk[4096];
        size_t n;
        while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
            char *grown = realloc(buf, len + n + 1);
            if (!grown) {
                free(buf);
                fclose(fp);
                return NULL;
            }
            buf = grown;
            memcpy(buf + len, chunk, n);
            len += n;
            buf[len] = '\0';
        }
        fclose(fp);
    }
    return buf;
}

int unit_gen_list_names(SystemdScope scope, char ***out_names, int *out_count) {
    char dir_path[MAX_PATH_LEN];
    DIR *dir;
    struct dirent *entry;
    char **names = NULL;
    int count = 0;
    size_t prefix_len = strlen(FIRE_UNIT_PREFIX);

    if (!out_names || !out_count) return -1;
    *out_names = NULL;
    *out_count = 0;

    if (unit_gen_get_dir(scope, dir_path, sizeof(dir_path)) != 0) {
        return -1;
    }

    dir = opendir(dir_path);
    if (!dir) {
        return 0; /* Empty or non-existent yet */
    }

    while ((entry = readdir(dir)) != NULL) {
        size_t len = strlen(entry->d_name);
        if (len > prefix_len + 8 &&
            strncmp(entry->d_name, FIRE_UNIT_PREFIX, prefix_len) == 0 &&
            strcmp(entry->d_name + len - 8, ".service") == 0) {

            /* Ignore companion restart units created for watch triggers: fire-<name>-restart.service
             * next to fire-<name>.path. Without that .path it is an app that is really called that. */
            if (len > prefix_len + 16 && strcmp(entry->d_name + len - 16, "-restart.service") == 0) {
                char watch_file[MAX_PATH_LEN + 300];
                snprintf(watch_file, sizeof(watch_file), "%s/%.*s.path", dir_path, (int)(len - 16), entry->d_name);
                if (access(watch_file, F_OK) == 0) continue;
            }

            size_t name_len = len - prefix_len - 8;
            char name_buf[MAX_NAME_LEN];
            if (name_len >= sizeof(name_buf)) continue;

            memcpy(name_buf, entry->d_name + prefix_len, name_len);
            name_buf[name_len] = '\0';

            char **new_names = realloc(names, sizeof(char *) * (size_t)(count + 1));
            if (!new_names) {
                closedir(dir);
                unit_gen_free_names(names, count);
                return -1;
            }
            names = new_names;
            names[count] = strdup(name_buf);
            count++;
        }
    }

    closedir(dir);
    *out_names = names;
    *out_count = count;
    return 0;
}

void unit_gen_free_names(char **names, int count) {
    if (!names) return;
    for (int i = 0; i < count; i++) {
        free(names[i]);
    }
    free(names);
}

bool unit_gen_has_watch(const char *name, SystemdScope scope, char *out_watch_path, size_t max_len) {
    char dir[MAX_PATH_LEN];
    char file_path[MAX_PATH_LEN];
    FILE *fp;
    char line[MAX_PATH_LEN * 2];

    if (out_watch_path && max_len > 0) out_watch_path[0] = '\0';
    if (!name || unit_gen_get_dir(scope, dir, sizeof(dir)) != 0) return false;

    snprintf(file_path, sizeof(file_path), "%s/%s%s.path", dir, FIRE_UNIT_PREFIX, name);
    fp = fopen(file_path, "r");
    if (!fp) return false;

    bool found = false;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "PathModified=", 13) == 0) {
            char *val = line + 13;
            size_t l = strlen(val);
            while (l > 0 && (val[l - 1] == '\r' || val[l - 1] == '\n' || val[l - 1] == ' ')) {
                val[--l] = '\0';
            }
            if (out_watch_path && max_len > 0) {
                size_t o = 0;
                for (const char *c = val; *c && o + 1 < max_len; c++) {
                    if (c[0] == '%' && c[1] == '%') c++;
                    out_watch_path[o++] = *c;
                }
                out_watch_path[o] = '\0';
            }
            found = true;
            break;
        }
    }
    fclose(fp);
    return found;
}

void unit_gen_read_ignores(const char *name, SystemdScope scope, char *out, size_t out_len) {
    static const char prefix[] = "# fdash-ignore: ";
    char dir[MAX_PATH_LEN];
    char path[MAX_PATH_LEN + MAX_NAME_LEN + 32];
    char line[MAX_IGNORE_LEN + 32];
    size_t used = 0;

    out[0] = '\0';
    if (!is_valid_name(name) || unit_gen_get_dir(scope, dir, sizeof(dir)) != 0) return;
    snprintf(path, sizeof(path), "%s/%s%s.path", dir, FIRE_UNIT_PREFIX, name);
    FILE *fp = fopen(path, "r");
    if (!fp) return;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, prefix, sizeof(prefix) - 1) != 0) continue;
        int n = snprintf(out + used, out_len - used, "%s", line + sizeof(prefix) - 1);
        if (n < 0 || (size_t)n >= out_len - used) break;
        used += (size_t)n;
    }
    fclose(fp);
}

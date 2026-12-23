#include "updater.h"
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <sys/wait.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

bool updater_is_newer(const char *remote, const char *local) {
    if (!remote || !local) return false;

    while (*remote == 'v' || *remote == 'V' || isspace((unsigned char)*remote)) remote++;
    while (*local == 'v' || *local == 'V' || isspace((unsigned char)*local)) local++;

    int r_maj = 0, r_min = 0, r_pat = 0;
    int l_maj = 0, l_min = 0, l_pat = 0;

    sscanf(remote, "%d.%d.%d", &r_maj, &r_min, &r_pat);
    sscanf(local, "%d.%d.%d", &l_maj, &l_min, &l_pat);

    if (r_maj > l_maj) return true;
    if (r_maj < l_maj) return false;

    if (r_min > l_min) return true;
    if (r_min < l_min) return false;

    return r_pat > l_pat;
}

void updater_get_platform(char *out_os, size_t os_len, char *out_arch, size_t arch_len) {
#if defined(__APPLE__)
    snprintf(out_os, os_len, "darwin");
#elif defined(__linux__)
    snprintf(out_os, os_len, "linux");
#else
    snprintf(out_os, os_len, "unknown");
#endif

    struct utsname un;
    if (uname(&un) == 0) {
        if (strcmp(un.machine, "x86_64") == 0 || strcmp(un.machine, "amd64") == 0) {
            snprintf(out_arch, arch_len, "amd64");
        } else if (strcmp(un.machine, "aarch64") == 0 || strcmp(un.machine, "arm64") == 0) {
            snprintf(out_arch, arch_len, "arm64");
        } else {
            snprintf(out_arch, arch_len, "%s", un.machine);
        }
    } else {
        snprintf(out_arch, arch_len, "amd64");
    }
}

int updater_get_self_path(char *out_path, size_t max_len) {
    if (!out_path || max_len == 0) return -1;

#if defined(__linux__)
    ssize_t len = readlink("/proc/self/exe", out_path, max_len - 1);
    if (len > 0) {
        out_path[len] = '\0';
        return 0;
    }
#elif defined(__APPLE__)
    uint32_t bufsize = (uint32_t)max_len;
    char raw_path[max_len];
    if (_NSGetExecutablePath(raw_path, &bufsize) == 0) {
        char resolved[max_len];
        if (realpath(raw_path, resolved)) {
            snprintf(out_path, max_len, "%s", resolved);
        } else {
            snprintf(out_path, max_len, "%s", raw_path);
        }
        return 0;
    }
#endif

    return -1;
}

static void get_cache_path(char *out, size_t max_len) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && *xdg) {
        snprintf(out, max_len, "%s/fdash", xdg);
    } else {
        const char *home = getenv("HOME");
        if (home && *home) {
            snprintf(out, max_len, "%s/.cache", home);
            mkdir(out, 0755);
            snprintf(out, max_len, "%s/.cache/fdash", home);
        } else {
            snprintf(out, max_len, "/tmp/fdash_cache_%d", (int)getuid());
        }
    }
    mkdir(out, 0755);
    size_t len = strlen(out);
    snprintf(out + len, max_len - len, "/version_cache");
}

bool updater_read_cache(char *out_ver, size_t max_len, bool *out_has_update) {
    char cache_file[MAX_PATH_LEN];
    get_cache_path(cache_file, sizeof(cache_file));
    *out_has_update = false;
    out_ver[0] = '\0';

    FILE *cfp = fopen(cache_file, "r");
    if (!cfp) return false;
    long cached_time = 0;
    char cached_ver[64] = {0};
    int fields = fscanf(cfp, "%ld %63s", &cached_time, cached_ver);
    fclose(cfp);
    if (fields != 2) return false;

    snprintf(out_ver, max_len, "%s", cached_ver);
    *out_has_update = updater_is_newer(cached_ver, FIRE_VERSION);
    long now = (long)time(NULL);
    return now >= cached_time && now - cached_time < 6 * 3600;
}

pid_t updater_refresh_in_background(void) {
    pid_t pid = fork();
    if (pid != 0) return pid;

    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
    }
    char ver[64];
    bool has_update;
    updater_check_version(ver, sizeof(ver), &has_update, true);
    _exit(0);
}

/* Runs a command without a shell. If out is given, captures stdout into it. Returns the exit code. */
static int run_command(char *const argv[], char *out, size_t out_len) {
    int fds[2] = {-1, -1};
    if (out && pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        if (out) {
            close(fds[0]);
            close(fds[1]);
        }
        return -1;
    }
    if (pid == 0) {
        if (out) {
            dup2(fds[1], STDOUT_FILENO);
            close(fds[0]);
            close(fds[1]);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (out) {
        close(fds[1]);
        size_t len = 0;
        char chunk[512];
        ssize_t n;
        while ((n = read(fds[0], chunk, sizeof(chunk))) > 0) {
            size_t room = out_len - 1 - len;
            size_t take = (size_t)n < room ? (size_t)n : room;
            memcpy(out + len, chunk, take);
            len += take;
        }
        out[len] = '\0';
        close(fds[0]);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static bool is_sha256(const char *s) {
    return strspn(s, "0123456789abcdefABCDEF") == 64;
}

int updater_verify_sha256(const char *path, const char *checksum_text) {
    char actual[512] = "";
    char *linux_argv[] = {"sha256sum", "--", (char *)path, NULL};
    char *mac_argv[] = {"shasum", "-a", "256", "--", (char *)path, NULL};
    if (!is_sha256(checksum_text)) return -1;
    if (run_command(linux_argv, actual, sizeof(actual)) != 0 &&
        run_command(mac_argv, actual, sizeof(actual)) != 0) return -1;
    const char *hash = actual[0] == '\\' ? actual + 1 : actual; /* sha256sum marks odd file names */
    return is_sha256(hash) && strncasecmp(hash, checksum_text, 64) == 0 ? 0 : -1;
}

int updater_check_version(char *out_ver, size_t max_len, bool *out_has_update, bool force) {
    if (!out_ver || max_len == 0 || !out_has_update) return -1;
    if (!force && updater_read_cache(out_ver, max_len, out_has_update)) return 0;
    *out_has_update = false;
    out_ver[0] = '\0';

    char cache_file[MAX_PATH_LEN];
    get_cache_path(cache_file, sizeof(cache_file));
    time_t now = time(NULL);

    /* Fast check: fetch raw VERSION file from main branch (uses no GitHub API quota) */
    char cmd[512];
    snprintf(cmd, sizeof(cmd),
             "curl -fsSL --connect-timeout 2 --max-time 3 "
             "https://raw.githubusercontent.com/%s/%s/main/VERSION 2>/dev/null",
             FIRE_REPO_OWNER, FIRE_REPO_NAME);

    FILE *pipe = popen(cmd, "r");
    char fetched_ver[64] = {0};
    if (pipe) {
        if (fgets(fetched_ver, sizeof(fetched_ver), pipe)) {
            size_t flen = strlen(fetched_ver);
            while (flen > 0 && (fetched_ver[flen - 1] == '\r' || fetched_ver[flen - 1] == '\n' || isspace((unsigned char)fetched_ver[flen - 1]))) {
                fetched_ver[--flen] = '\0';
            }
        }
        pclose(pipe);
    }

    /* Fallback: query GitHub Releases API if raw VERSION was empty */
    if (fetched_ver[0] == '\0') {
        snprintf(cmd, sizeof(cmd),
                 "curl -fsSL -H \"User-Agent: fdash\" --connect-timeout 2 --max-time 3 "
                 "https://api.github.com/repos/%s/%s/releases/latest 2>/dev/null",
                 FIRE_REPO_OWNER, FIRE_REPO_NAME);

        pipe = popen(cmd, "r");
        if (pipe) {
            char line[512];
            while (fgets(line, sizeof(line), pipe)) {
                char *tag = strstr(line, "\"tag_name\":");
                if (tag) {
                    char *quote1 = strchr(tag + 11, '"');
                    if (quote1) {
                        char *quote2 = strchr(quote1 + 1, '"');
                        if (quote2) {
                            size_t tag_len = (size_t)(quote2 - quote1 - 1);
                            if (tag_len < sizeof(fetched_ver)) {
                                strncpy(fetched_ver, quote1 + 1, tag_len);
                                fetched_ver[tag_len] = '\0';
                            }
                        }
                    }
                    break;
                }
            }
            pclose(pipe);
        }
    }

    if (fetched_ver[0] == '\0') {
        return -1;
    }

    /* Strip leading 'v' */
    const char *clean_ver = fetched_ver;
    if (*clean_ver == 'v' || *clean_ver == 'V') clean_ver++;

    snprintf(out_ver, max_len, "%s", clean_ver);

    /* Update cache file */
    FILE *cfp = fopen(cache_file, "w");
    if (cfp) {
        fprintf(cfp, "%ld %s\n", (long)now, clean_ver);
        fclose(cfp);
    }

    *out_has_update = updater_is_newer(clean_ver, FIRE_VERSION);
    return 0;
}

int updater_self_update(const char *target_version) {
    char self_path[MAX_PATH_LEN];
    if (updater_get_self_path(self_path, sizeof(self_path)) != 0) {
        fprintf(stderr, "\033[31;1mError:\033[0m Could not determine executable path of fdash.\n");
        return -1;
    }

    char os[32], arch[32];
    updater_get_platform(os, sizeof(os), arch, sizeof(arch));

    char check_ver[64];
    bool has_update = false;

    if (!target_version || !*target_version) {
        printf("🔍 Checking for updates at \033[1m%s/%s\033[0m...\n", FIRE_REPO_OWNER, FIRE_REPO_NAME);
        if (updater_check_version(check_ver, sizeof(check_ver), &has_update, true) != 0) {
            fprintf(stderr, "\033[33;1mNotice:\033[0m Could not retrieve remote version from %s/%s.\n"
                            "        Ensure release tags exist on GitHub, or check your network connection.\n",
                    FIRE_REPO_OWNER, FIRE_REPO_NAME);
            return -1;
        }

        if (!has_update) {
            printf("\033[32;1m✔ fdash is already up-to-date\033[0m (v%s)\n", FIRE_VERSION);
            return 0;
        }
        target_version = check_ver;
    }

    if (*target_version == 'v' || *target_version == 'V') target_version++;
    size_t ver_len = strlen(target_version);
    if (ver_len == 0 || ver_len > 40 ||
        strspn(target_version, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") != ver_len) {
        fprintf(stderr, "\033[31;1mError:\033[0m '%s' is not a version number.\n", target_version);
        return -1;
    }

    char self_dir[MAX_PATH_LEN];
    snprintf(self_dir, sizeof(self_dir), "%s", self_path);
    char *slash = strrchr(self_dir, '/');
    if (slash) slash[slash == self_dir ? 1 : 0] = '\0';
    if (access(self_dir, W_OK) != 0) {
        fprintf(stderr, "\033[31;1mPermission Denied:\033[0m Cannot write to '%s'. Run:\n\n", self_dir);
        fprintf(stderr, "  \033[1msudo fdash update\033[0m\n\n");
        return -1;
    }

    printf("📦 Installing version: \033[38;5;214;1mv%s\033[0m (current: v%s)\n", target_version, FIRE_VERSION);
    printf("   Platform: \033[38;5;51m%s-%s\033[0m\n", os, arch);
    printf("   Target:   \033[38;5;244m%s\033[0m\n\n", self_path);

    /* Form download URL */
    char download_url[512];
    snprintf(download_url, sizeof(download_url),
             "https://github.com/%s/%s/releases/download/v%s/fdash-%s-%s",
             FIRE_REPO_OWNER, FIRE_REPO_NAME, target_version, os, arch);

    char tmp_path[MAX_PATH_LEN + 32];
    snprintf(tmp_path, sizeof(tmp_path), "%s.new.%d", self_path, (int)getpid());

    printf("⬇ Downloading update from GitHub Releases...\n");
    fflush(stdout);
    char *dl_argv[] = {"curl", "-fSL", "--connect-timeout", "10", "--speed-limit", "1000", "--speed-time", "15",
                       "--retry", "2", "--progress-bar", "-o", tmp_path, download_url, NULL};
    if (run_command(dl_argv, NULL, 0) != 0) {
        unlink(tmp_path);
        fprintf(stderr, "\n\033[31;1mError:\033[0m Failed to download:\n  %s\n", download_url);
        fprintf(stderr, "Check your connection. If v%s was only just released, try again in a few minutes.\n", target_version);
        return -1;
    }

    char sum_url[600];
    char checksum[512] = "";
    snprintf(sum_url, sizeof(sum_url), "%s.sha256", download_url);
    char *sum_argv[] = {"curl", "-fsSL", "--max-time", "20", sum_url, NULL};
    if (run_command(sum_argv, checksum, sizeof(checksum)) != 0 || updater_verify_sha256(tmp_path, checksum) != 0) {
        unlink(tmp_path);
        fprintf(stderr, "\n\033[31;1mError:\033[0m The download does not match its published checksum. Nothing was changed.\n");
        return -1;
    }
    printf("🔒 Checksum verified\n");

    chmod(tmp_path, 0755);
    char version_out[128];
    char *smoke_argv[] = {tmp_path, "--version", NULL};
    if (run_command(smoke_argv, version_out, sizeof(version_out)) != 0) {
        unlink(tmp_path);
        fprintf(stderr, "\n\033[31;1mError:\033[0m The new version does not run on this system. Nothing was changed.\n");
        return -1;
    }

    /* Atomically replace current binary */
    if (rename(tmp_path, self_path) != 0) {
        if (errno == EACCES || errno == EPERM) {
            unlink(tmp_path);
            fprintf(stderr, "\n\033[31;1mPermission Denied:\033[0m Cannot write to '%s'.\n", self_path);
            fprintf(stderr, "Please re-run the update with elevated permissions:\n\n");
            fprintf(stderr, "  \033[1msudo fdash update\033[0m\n\n");
            return -1;
        } else {
            unlink(tmp_path);
            fprintf(stderr, "\n\033[31;1mError:\033[0m rename failed: %s\n", strerror(errno));
            return -1;
        }
    }

    /* Refresh version cache */
    char cache_file[MAX_PATH_LEN];
    get_cache_path(cache_file, sizeof(cache_file));
    FILE *cfp = fopen(cache_file, "w");
    if (cfp) {
        fprintf(cfp, "%ld %s\n", (long)time(NULL), target_version);
        fclose(cfp);
    }

    printf("\n\033[38;5;48;1m✔ Successfully updated fdash to v%s!\033[0m\n", target_version);
    printf("Run \033[1mfdash --version\033[0m or launch \033[1mfdash\033[0m to use the new version.\n\n");
    return 0;
}

#ifndef FIRE_DASH_WATCH_H
#define FIRE_DASH_WATCH_H

#include "app.h"

/* True if a file or folder below the watched folder must not trigger restarts.
 * patterns is a newline separated list, matched against the name and the relative path. */
bool watch_is_ignored(const char *patterns, const char *rel_path);

/* True for folders that are never watched (.git, node_modules, ...) */
bool watch_skip_dir(const char *name);

/* Finds a file below root changed after since_ns (epoch nanoseconds). Copies its path to out. */
bool watch_find_change(const char *root, const char *patterns, int64_t since_ns, char *out, size_t out_len);

/* Forgets earlier changes and restarts, called whenever the user (re)starts an app */
void watch_reset(const char *name, SystemdScope scope);

/* Body of fire-<name>-restart.service: restarts the app if a relevant file changed */
int watch_run_check(const char *name, SystemdScope scope);

#endif /* FIRE_DASH_WATCH_H */

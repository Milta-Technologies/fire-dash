#ifndef FIRE_DASH_UNIT_GEN_H
#define FIRE_DASH_UNIT_GEN_H

#include "app.h"

/* Resolves unit directory path for user or system scope */
int unit_gen_get_dir(SystemdScope scope, char *out_path, size_t max_len);

/* Parses a memory limit such as "300M", "1.5G", "512mb" or plain bytes into a value
 * accepted by MemoryMax=. Returns -1 if it is malformed or below 1 MB. */
int parse_memory_limit(const char *in, char *out, size_t out_len);

/* Turns "app.js --port 1" into "node app.js --port 1" when app.js is a file in cwd (or an
 * absolute path). Also handles .mjs/.cjs, .py and .sh. Other commands are copied as is.
 * Returns -1 if the result does not fit. */
int unit_gen_resolve_script(const char *cmd, const char *cwd, char *out, size_t out_len);

/* True if the app is registered in this scope */
bool unit_gen_exists(const char *name, SystemdScope scope);

/* Writes fire-<name>.service file. app->script is the command exactly as typed. */
int unit_gen_create_service(const AppService *app, char *err_buf, size_t err_len);

/* Decides which user a --system app runs as: the configured user, else the sudo user, else the
 * owner of the working directory, else root. Returns -1 if the user does not exist. */
int unit_gen_resolve_user(const AppService *app, char *out, size_t out_len);

/* Adds an ignore_watch pattern ("./logs/" becomes "logs"). Returns -1 if it is invalid or the list is full. */
int unit_gen_add_ignore(AppService *app, const char *pattern, size_t len);

/* Reads back the ignore_watch patterns of a registered app */
void unit_gen_read_ignores(const char *name, SystemdScope scope, char *out, size_t out_len);

/* Writes fire-<name>.path file if watch path is defined. Returns 1 if the folder has more
 * subfolders than can be watched. */
int unit_gen_create_path(const AppService *app, char *err_buf, size_t err_len);

/* Writes companion fire-<name>-restart.service oneshot unit for watch mode */
int unit_gen_create_restart_service(const AppService *app, char *err_buf, size_t err_len);

/* Deletes .service, .path, -restart.service, and .env files for a given app */
int unit_gen_delete(const char *name, SystemdScope scope, char *err_buf, size_t err_len);

/* Deletes only the watch units (.path and -restart.service) for a given app */
int unit_gen_delete_watch(const char *name, SystemdScope scope);

/* Returns the app's .service and .env contents (malloc'd, NULL if there is no service file).
 * Used to detect whether re-registering an app changed anything. */
char *unit_gen_snapshot(const char *name, SystemdScope scope);

/* Scans unit directory and returns list of fire-<name> service names */
int unit_gen_list_names(SystemdScope scope, char ***out_names, int *out_count);

/* Frees name list allocated by unit_gen_list_names */
void unit_gen_free_names(char **names, int count);

/* Checks if a watch unit exists for the given service */
bool unit_gen_has_watch(const char *name, SystemdScope scope, char *out_watch_path, size_t max_len);

#endif /* FIRE_DASH_UNIT_GEN_H */

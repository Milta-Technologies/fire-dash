#ifndef FIRE_DASH_DBUS_SYSTEMD_H
#define FIRE_DASH_DBUS_SYSTEMD_H

#include "app.h"

/* Initializes systemd / dbus connection */
int systemd_init(SystemdScope scope);

/* Closes connection and cleans up */
void systemd_cleanup(void);

/* Triggers systemd daemon-reload */
int systemd_daemon_reload(SystemdScope scope);

/* Unit lifecycle operations */
int systemd_start_unit(const char *name, SystemdScope scope);
int systemd_stop_unit(const char *name, SystemdScope scope);
int systemd_restart_unit(const char *name, SystemdScope scope);
int systemd_enable_unit(const char *name, SystemdScope scope);
int systemd_disable_unit(const char *name, SystemdScope scope);
int systemd_reset_failed(const char *name, SystemdScope scope);

/* (Re)starts the app's .path unit so it picks up changed watch paths. No-op without a watch. */
int systemd_restart_watch(const char *name, SystemdScope scope);

/* Stops the app's .path unit until the app is started again */
int systemd_stop_watch(const char *name, SystemdScope scope);

/* Restart triggered by a file change: leaves the watch unit alone */
int systemd_restart_service_only(const char *name, SystemdScope scope);

/* When the app's current process started, in microseconds of CLOCK_MONOTONIC. 0 if unknown. */
uint64_t systemd_main_start_monotonic(const char *name, SystemdScope scope);

/* Stops and disables the app's .path unit */
int systemd_remove_watch(const char *name, SystemdScope scope);

/* True if user services survive logout and start at boot for the current user */
bool systemd_linger_enabled(void);

/* Tries to turn lingering on without prompting. Returns 0 if it is on afterwards. */
int systemd_enable_linger(void);

/* Name of the current user, or "" if unknown */
const char *systemd_current_user(void);

/* Fetches live process status, PID, CPU and Memory for a single app */
int systemd_get_unit_status(const char *name, SystemdScope scope, ProcessInfo *info);

/* Lists all fire-dash managed units with their live statistics */
int systemd_list_all(SystemdScope scope, ProcessInfo **out_list, int *out_count);

/* Frees ProcessInfo list allocated by systemd_list_all */
void systemd_free_list(ProcessInfo *list, int count);

#endif /* FIRE_DASH_DBUS_SYSTEMD_H */

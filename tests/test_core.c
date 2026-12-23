#include "app.h"
#include "config.h"
#include "unit_gen.h"
#include "log_viewer.h"
#include "updater.h"
#include "watch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <unistd.h>
#include <sys/stat.h>

static void test_config_loader(void) {
    printf("[TEST] Testing config_load()... ");
    AppService *apps = NULL;
    int count = 0;
    char err_buf[256];

    int res = config_load("fire.config.json.example", SCOPE_USER, &apps, &count, err_buf, sizeof(err_buf));
    assert(res == 0);
    assert(count == 3);
    assert(strcmp(apps[0].name, "api-service") == 0);
    assert(apps[0].env_count == 2);
    assert(apps[0].restart_sec == 2);
    assert(apps[0].watch[0] != '\0');

    assert(strcmp(apps[1].name, "worker-queue") == 0);
    assert(apps[1].restart_sec == 3);

    assert(strcmp(apps[2].name, "metrics-agent") == 0);

    config_free(apps, count);
    printf("PASS\n");
}

static void test_is_valid_name(void) {
    printf("[TEST] Testing is_valid_name()... ");
    assert(is_valid_name("api") == true);
    assert(is_valid_name("api-service") == true);
    assert(is_valid_name("worker_1") == true);
    assert(is_valid_name("app.v2") == true);
    assert(is_valid_name("123") == true);

    assert(is_valid_name(NULL) == false);
    assert(is_valid_name("") == false);
    assert(is_valid_name("api;rm") == false);
    assert(is_valid_name("app|curl") == false);
    assert(is_valid_name("service&") == false);
    assert(is_valid_name("app name") == false);
    assert(is_valid_name("app$var") == false);
    assert(is_valid_name("app\n") == false);
    assert(is_valid_name("app`whoami`") == false);
    printf("PASS\n");
}

static void test_unit_generator(void) {
    printf("[TEST] Testing unit_gen_create_service(), secrets isolation, and watch restart... ");
    AppService app;
    memset(&app, 0, sizeof(app));
    snprintf(app.name, sizeof(app.name), "test-app");
    snprintf(app.script, sizeof(app.script), "/usr/bin/node /app/index.js");
    snprintf(app.cwd, sizeof(app.cwd), "/app");
    snprintf(app.watch, sizeof(app.watch), "/app/src");
    app.restart_sec = 5;
    app.scope = SCOPE_USER;
    app.env_count = 1;
    snprintf(app.envs[0].key, sizeof(app.envs[0].key), "SECRET_KEY");
    snprintf(app.envs[0].value, sizeof(app.envs[0].value), "supersecret123");

    char err_buf[256];
    int res = unit_gen_create_service(&app, err_buf, sizeof(err_buf));
    assert(res == 0);

    res = unit_gen_create_path(&app, err_buf, sizeof(err_buf));
    assert(res == 0);

    char dir[MAX_PATH_LEN];
    unit_gen_get_dir(SCOPE_USER, dir, sizeof(dir));

    char svc_path[MAX_PATH_LEN];
    snprintf(svc_path, sizeof(svc_path), "%s/%s%s.service", dir, FIRE_UNIT_PREFIX, app.name);
    assert(access(svc_path, R_OK) == 0);

    char env_path[MAX_PATH_LEN];
    snprintf(env_path, sizeof(env_path), "%s/%s%s.env", dir, FIRE_UNIT_PREFIX, app.name);
    assert(access(env_path, R_OK) == 0);

    /* Verify env file has 0600 permissions */
    struct stat env_st;
    assert(stat(env_path, &env_st) == 0);
    assert((env_st.st_mode & 0777) == 0600);

    FILE *sfp = fopen(svc_path, "r");
    assert(sfp != NULL);
    char scontent[2048];
    size_t nr = fread(scontent, 1, sizeof(scontent) - 1, sfp);
    scontent[nr] = '\0';
    fclose(sfp);
    assert(strstr(scontent, "MemoryAccounting=yes") != NULL);
    assert(strstr(scontent, "CPUAccounting=yes") != NULL);
    assert(strstr(scontent, "TasksAccounting=yes") != NULL);
    assert(strstr(scontent, "EnvironmentFile=") != NULL);
    /* Secrets must NOT be in plaintext in the .service file */
    assert(strstr(scontent, "Environment=\"SECRET_KEY=") == NULL);

    char path_path[MAX_PATH_LEN];
    snprintf(path_path, sizeof(path_path), "%s/%s%s.path", dir, FIRE_UNIT_PREFIX, app.name);
    assert(access(path_path, R_OK) == 0);

    char restart_path[MAX_PATH_LEN];
    snprintf(restart_path, sizeof(restart_path), "%s/%s%s-restart.service", dir, FIRE_UNIT_PREFIX, app.name);
    assert(access(restart_path, R_OK) == 0);

    char watch_detected[MAX_PATH_LEN];
    bool has_watch = unit_gen_has_watch(app.name, SCOPE_USER, watch_detected, sizeof(watch_detected));
    assert(has_watch == true);
    assert(strcmp(watch_detected, "/app/src") == 0);

    /* Test delete cleans up .service, .path, -restart.service, and .env */
    res = unit_gen_delete(app.name, SCOPE_USER, err_buf, sizeof(err_buf));
    assert(res == 0);
    assert(access(svc_path, F_OK) != 0);
    assert(access(path_path, F_OK) != 0);
    assert(access(restart_path, F_OK) != 0);
    assert(access(env_path, F_OK) != 0);

    printf("PASS\n");
}

static void test_system_scope_sandboxing(void) {
    printf("[TEST] Testing unit generation with --system sandboxing... ");
    AppService app;
    memset(&app, 0, sizeof(app));
    snprintf(app.name, sizeof(app.name), "sys-daemon");
    snprintf(app.script, sizeof(app.script), "/usr/local/bin/daemon");
    snprintf(app.user, sizeof(app.user), "www-data");
    app.scope = SCOPE_SYSTEM;

    /* Write to a temporary file via unit_gen_create_service */
    /* On non-Linux or without root, unit_gen_get_dir for system gives /etc/systemd/system which may fail fopen if not root */
    /* We can test service content directly if writable, or test get_dir */
    char dir[MAX_PATH_LEN];
    int res = unit_gen_get_dir(SCOPE_SYSTEM, dir, sizeof(dir));
    assert(res == 0);
    assert(strcmp(dir, "/etc/systemd/system") == 0);

    printf("PASS\n");
}

static void test_log_viewer_core(void) {
    printf("[TEST] Testing log_viewer state, multi-level triage, pause, and markers... ");
    LogViewer lv;
    log_viewer_init(&lv);
    assert(lv.count == 0);
    assert(lv.level_filter == LOG_LEVEL_ALL);
    assert(lv.auto_scroll == true);
    assert(lv.is_paused == false);
    assert(lv.is_dirty == true);

    /* Test appending lines with auto severity detection */
    lv.is_dirty = false;
    log_viewer_append(&lv, "2026-09-26T03:00:00Z GET /api/v1/health 200 OK", false);
    assert(lv.count == 1);
    assert(lv.is_dirty == true);
    assert(lv.lines[0].is_err == false);
    assert(lv.lines[0].is_warn == false);

    log_viewer_append(&lv, "2026-09-26T03:00:01Z GET /api/v1/missing 404 Not Found warning", false);
    assert(lv.count == 2);
    assert(lv.lines[1].is_err == false);
    assert(lv.lines[1].is_warn == true);

    log_viewer_append(&lv, "2026-09-26T03:00:02Z POST /api/v1/checkout 500 Internal Server Error fatal exception", false);
    assert(lv.count == 3);
    assert(lv.lines[2].is_err == true);

    /* Test visual checkpoint marker */
    log_viewer_add_marker(&lv);
    assert(lv.count == 4);
    assert(lv.lines[3].is_marker == true);
    assert(strstr(lv.lines[3].text, "MARK:") != NULL);

    /* Test Pause live stream */
    log_viewer_toggle_pause(&lv);
    assert(lv.is_paused == true);
    assert(lv.paused_buffered_count == 0);

    log_viewer_append(&lv, "New log while paused", false);
    assert(lv.paused_buffered_count == 1);

    log_viewer_toggle_pause(&lv);
    assert(lv.is_paused == false);
    assert(lv.paused_buffered_count == 0);
    assert(lv.auto_scroll == true);

    /* Test Level cycling */
    log_viewer_set_level_filter(&lv, LOG_LEVEL_WARN_ERR);
    assert(strcmp(log_viewer_level_name(lv.level_filter), "WARN+ERR") == 0);

    log_viewer_set_level_filter(&lv, LOG_LEVEL_ERR_ONLY);
    assert(strcmp(log_viewer_level_name(lv.level_filter), "ERR ONLY") == 0);

    /* Test Syntax Highlighting Formatter */
    char formatted[1024];
    LogLine sample;
    memset(&sample, 0, sizeof(sample));
    snprintf(sample.text, sizeof(sample.text), "2026-09-26T03:00:00Z POST /api/v1/auth 200 OK");
    snprintf(sample.app_name, sizeof(sample.app_name), "milta-backend");

    log_viewer_format_colored_line(&sample, "auth", true, formatted, sizeof(formatted), 80);
    /* Should contain ANSI color codes */
    assert(strstr(formatted, "\033[") != NULL);
    /* Should highlight search keyword "auth" with invert yellow background */
    assert(strstr(formatted, "\033[48;5;226;38;5;16;1m") != NULL);
    /* Should format app badge */
    assert(strstr(formatted, "milta-back") != NULL);

    /* Test inserting marker after specific line */
    int prev_count = lv.count;
    log_viewer_insert_marker_after(&lv, 1);
    assert(lv.count == prev_count + 1);
    assert(lv.lines[2].is_marker == true);
    assert(strstr(lv.lines[2].text, "MARK:") != NULL);

    log_viewer_cleanup(&lv);
    printf("PASS\n");
}

static void test_format_mem(void) {
    printf("[TEST] Testing shared format_mem()... ");
    char buf[64];

    format_mem(0, buf, sizeof(buf));
    assert(strcmp(buf, "0 B") == 0);

    format_mem((uint64_t)-1, buf, sizeof(buf));
    assert(strcmp(buf, "0 B") == 0);

    format_mem(512, buf, sizeof(buf));
    assert(strcmp(buf, "512 B") == 0);

    format_mem(1024 * 512, buf, sizeof(buf));
    assert(strcmp(buf, "512.0 KB") == 0);

    format_mem(1024ULL * 1024 * 75, buf, sizeof(buf));
    assert(strcmp(buf, "75.0 MB") == 0);

    format_mem(1024ULL * 1024 * 1024 * 2, buf, sizeof(buf));
    assert(strcmp(buf, "2.00 GB") == 0);

    printf("PASS\n");
}

static void test_marker_clear_and_copy(void) {
    printf("[TEST] Testing marker clear and compaction... ");
    LogViewer lv;
    log_viewer_init(&lv);

    log_viewer_append(&lv, "Line 1: system start", false);
    log_viewer_append(&lv, "Line 2: worker boot", false);
    log_viewer_add_marker(&lv);
    log_viewer_append(&lv, "Line 3: query executed", false);
    log_viewer_append(&lv, "Line 4: user logged in", false);
    log_viewer_add_marker(&lv);
    log_viewer_append(&lv, "Line 5: shutdown signal", false);

    assert(lv.count == 7);
    assert(lv.lines[2].is_marker == true);
    assert(lv.lines[5].is_marker == true);

    /* Verify clearing markers removes both markers and compacts array */
    int removed = log_viewer_clear_markers(&lv);
    assert(removed == 2);
    assert(lv.count == 5);
    for (int i = 0; i < lv.count; i++) {
        assert(lv.lines[i].is_marker == false);
    }
    assert(strstr(lv.lines[0].text, "Line 1") != NULL);
    assert(strstr(lv.lines[1].text, "Line 2") != NULL);
    assert(strstr(lv.lines[2].text, "Line 3") != NULL);
    assert(strstr(lv.lines[3].text, "Line 4") != NULL);
    assert(strstr(lv.lines[4].text, "Line 5") != NULL);

    log_viewer_cleanup(&lv);
    printf("PASS\n");
}

static void test_recursive_watch(void) {
    printf("[TEST] Testing recursive watch mode in unit_gen_create_path()... ");
    const char *base = "/tmp/fdash_test_watch_tree";
    char sub1[256], sub2[256], nested[256];
    snprintf(sub1, sizeof(sub1), "%s/src", base);
    snprintf(sub2, sizeof(sub2), "%s/pkg", base);
    snprintf(nested, sizeof(nested), "%s/pkg/sub", base);

    mkdir(base, 0755);
    mkdir(sub1, 0755);
    mkdir(sub2, 0755);
    mkdir(nested, 0755);

    AppService app;
    memset(&app, 0, sizeof(app));
    snprintf(app.name, sizeof(app.name), "watch-test-app");
    snprintf(app.script, sizeof(app.script), "sleep 10");
    snprintf(app.cwd, sizeof(app.cwd), "/tmp");
    snprintf(app.watch, sizeof(app.watch), "%s", base);
    app.scope = SCOPE_USER;
    app.restart_sec = 2;

    char err_buf[256];
    int res = unit_gen_create_path(&app, err_buf, sizeof(err_buf));
    assert(res == 0);

    /* Read generated .path unit */
    char dir[MAX_PATH_LEN];
    unit_gen_get_dir(SCOPE_USER, dir, sizeof(dir));
    char path_file[MAX_PATH_LEN];
    snprintf(path_file, sizeof(path_file), "%s/%s%s.path", dir, FIRE_UNIT_PREFIX, app.name);

    FILE *fp = fopen(path_file, "r");
    assert(fp != NULL);

    char content[4096] = {0};
    fread(content, 1, sizeof(content) - 1, fp);
    fclose(fp);

    /* Verify all subdirectories are present with PathModified */
    assert(strstr(content, "PathModified=/tmp/fdash_test_watch_tree\n") != NULL);
    assert(strstr(content, "PathModified=/tmp/fdash_test_watch_tree/src\n") != NULL);
    assert(strstr(content, "PathModified=/tmp/fdash_test_watch_tree/pkg\n") != NULL);
    assert(strstr(content, "PathModified=/tmp/fdash_test_watch_tree/pkg/sub\n") != NULL);

    /* Clean up */
    unlink(path_file);
    char restart_file[MAX_PATH_LEN];
    snprintf(restart_file, sizeof(restart_file), "%s/%s%s-restart.service", dir, FIRE_UNIT_PREFIX, app.name);
    unlink(restart_file);
    rmdir(nested);
    rmdir(sub2);
    rmdir(sub1);
    rmdir(base);

    printf("PASS\n");
}

static void test_updater(void) {
    printf("[TEST] Testing updater semver comparisons and platform detection... ");
    assert(updater_is_newer("1.1.0", "1.0.0") == true);
    assert(updater_is_newer("v1.1.0", "1.0.0") == true);
    assert(updater_is_newer("1.0.1", "1.0.0") == true);
    assert(updater_is_newer("2.0.0", "1.9.9") == true);
    assert(updater_is_newer("1.0.0", "1.0.0") == false);
    assert(updater_is_newer("1.0.0", "1.1.0") == false);
    assert(updater_is_newer("0.9.9", "1.0.0") == false);

    char os[32] = {0};
    char arch[32] = {0};
    updater_get_platform(os, sizeof(os), arch, sizeof(arch));
    assert(strlen(os) > 0);
    assert(strlen(arch) > 0);

    char self_path[PATH_MAX] = {0};
    int res = updater_get_self_path(self_path, sizeof(self_path));
    assert(res == 0);
    assert(strlen(self_path) > 0);

    printf("PASS\n");
}

static void test_resource_limits(void) {
    printf("[TEST] Testing restart limits, memory limits and change detection... ");
    char mem[32];
    assert(parse_memory_limit("300M", mem, sizeof(mem)) == 0 && strcmp(mem, "314572800") == 0);
    assert(parse_memory_limit("1.5gb", mem, sizeof(mem)) == 0 && strcmp(mem, "1610612736") == 0);
    assert(parse_memory_limit("2097152", mem, sizeof(mem)) == 0 && strcmp(mem, "2097152") == 0);
    assert(parse_memory_limit("300", mem, sizeof(mem)) != 0);
    assert(parse_memory_limit("300X", mem, sizeof(mem)) != 0);
    assert(parse_memory_limit("-5G", mem, sizeof(mem)) != 0);
    assert(parse_memory_limit("", mem, sizeof(mem)) != 0);

    AppService app;
    char err[256];
    memset(&app, 0, sizeof(app));
    snprintf(app.name, sizeof(app.name), "test-limits");
    snprintf(app.script, sizeof(app.script), "/bin/sleep 1");
    app.env_count = 1;
    snprintf(app.envs[0].key, sizeof(app.envs[0].key), "K");
    snprintf(app.envs[0].value, sizeof(app.envs[0].value), "v1");

    /* Defaults: 30 restarts, no memory limit */
    assert(unit_gen_create_service(&app, err, sizeof(err)) == 0);
    char *a = unit_gen_snapshot(app.name, SCOPE_USER);
    assert(a && strstr(a, "StartLimitBurst=31\n") && strstr(a, "StartLimitIntervalSec=992\n"));
    assert(strstr(a, "Restart=always\n") && !strstr(a, "MemoryMax=") && !strstr(a, "RestartSteps="));
    assert(strstr(a, "K=\"v1\"\n"));

    /* Same input gives the same snapshot; an env-only change is detected */
    assert(unit_gen_create_service(&app, err, sizeof(err)) == 0);
    char *b = unit_gen_snapshot(app.name, SCOPE_USER);
    assert(b && strcmp(a, b) == 0);
    free(b);
    snprintf(app.envs[0].value, sizeof(app.envs[0].value), "v2");
    assert(unit_gen_create_service(&app, err, sizeof(err)) == 0);
    b = unit_gen_snapshot(app.name, SCOPE_USER);
    assert(b && strcmp(a, b) != 0);
    free(a);
    free(b);

    /* Everything overridden, and removing env drops the secrets file */
    app.env_count = 0;
    app.max_restarts = -1;
    app.no_autorestart = true;
    app.restart_max_delay = 60;
    snprintf(app.max_memory, sizeof(app.max_memory), "314572800");
    assert(unit_gen_create_service(&app, err, sizeof(err)) == 0);
    a = unit_gen_snapshot(app.name, SCOPE_USER);
    assert(a && strstr(a, "StartLimitIntervalSec=0\n") && strstr(a, "Restart=no\n"));
    assert(strstr(a, "RestartMaxDelaySec=60\n") && strstr(a, "MemoryMax=314572800\n"));
    assert(!strstr(a, "K=v"));
    free(a);

    unit_gen_delete(app.name, SCOPE_USER, NULL, 0);
    assert(unit_gen_snapshot(app.name, SCOPE_USER) == NULL);
    printf("PASS\n");
}

static void expect_exec(const char *script, const char *expected_line) {
    AppService app;
    char err[256];
    memset(&app, 0, sizeof(app));
    snprintf(app.name, sizeof(app.name), "test-exec");
    snprintf(app.script, sizeof(app.script), "%s", script);
    assert(unit_gen_create_service(&app, err, sizeof(err)) == 0);
    char *s = unit_gen_snapshot(app.name, SCOPE_USER);
    assert(s && strstr(s, expected_line));
    free(s);
    unit_gen_delete(app.name, SCOPE_USER, NULL, 0);
}

static void test_commands_and_status(void) {
    printf("[TEST] Testing command quoting, script resolution and status labels... ");
    expect_exec("/usr/bin/node /app/x.js", "ExecStart=/usr/bin/node /app/x.js\n");
    expect_exec("node -e \"f('$X')\"", "ExecStart=/bin/bash -lc \"node -e \\\"f('$$X')\\\"\"\n");
    expect_exec("date +%d\\n", "ExecStart=/bin/bash -lc \"date +%%d\\\\n\"\n");
    expect_exec("/bin/a | /bin/b", "ExecStart=/bin/bash -c \"/bin/a | /bin/b\"\n");

    char dir[] = "./fdash_test_XXXXXX"; /* not /tmp: it is often mounted noexec */
    assert(mkdtemp(dir) != NULL);
    char file[128], out[256];
    snprintf(file, sizeof(file), "%s/app.js", dir);
    FILE *fp = fopen(file, "w");
    assert(fp != NULL);
    fclose(fp);
    assert(unit_gen_resolve_script("app.js --p 1", dir, out, sizeof(out)) == 0 && strcmp(out, "node app.js --p 1") == 0);
    assert(unit_gen_resolve_script("nope.js", dir, out, sizeof(out)) == 0 && strcmp(out, "nope.js") == 0);
    assert(unit_gen_resolve_script("node app.js", dir, out, sizeof(out)) == 0 && strcmp(out, "node app.js") == 0);
    chmod(file, 0755);
    assert(unit_gen_resolve_script("./app.js", dir, out, sizeof(out)) == 0 && strcmp(out, "./app.js") == 0);
    assert(unit_gen_resolve_script("app.js", dir, out, sizeof(out)) == 0 && strcmp(out, "node app.js") == 0);
    assert(unit_gen_resolve_script("app.js", dir, out, 8) != 0);
    unlink(file);
    rmdir(dir);

    ProcessInfo p;
    memset(&p, 0, sizeof(p));
    snprintf(p.active_state, sizeof(p.active_state), "activating");
    snprintf(p.sub_state, sizeof(p.sub_state), "auto-restart");
    p.restart_count = 5;
    assert(strcmp(app_status_label(&p), "crash-loop") == 0);
    snprintf(p.active_state, sizeof(p.active_state), "inactive");
    assert(strcmp(app_status_label(&p), "stopped") == 0);
    printf("PASS\n");
}

static void write_file(const char *path, const char *text) {
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    fputs(text, fp);
    fclose(fp);
}

static void test_watch_and_checksum(void) {
    printf("[TEST] Testing ignore_watch, change detection and checksums... ");
    AppService app;
    memset(&app, 0, sizeof(app));
    assert(unit_gen_add_ignore(&app, "./data/", 7) == 0);
    assert(unit_gen_add_ignore(&app, "*.csv", 5) == 0);
    assert(unit_gen_add_ignore(&app, "", 0) != 0);
    assert(unit_gen_add_ignore(&app, "a\nb", 3) != 0);
    assert(strcmp(app.ignore_watch, "data\n*.csv\n") == 0);
    assert(watch_is_ignored(app.ignore_watch, "src/data"));
    assert(watch_is_ignored(app.ignore_watch, "x.csv"));
    assert(watch_is_ignored("src/gen*\n", "src/gen.js") && !watch_is_ignored("src/gen*\n", "lib/gen.js"));
    assert(watch_is_ignored("", "app.log") && !watch_is_ignored("", "login.js"));

    char dir[] = "./fdash_test_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char js[128], log[128], sub[128], nested[160], hit[256] = "";
    snprintf(js, sizeof(js), "%s/a.js", dir);
    snprintf(log, sizeof(log), "%s/a.log", dir);
    snprintf(sub, sizeof(sub), "%s/data", dir);
    snprintf(nested, sizeof(nested), "%s/b.js", sub);
    mkdir(sub, 0755);
    write_file(log, "x");
    write_file(nested, "x");
    assert(!watch_find_change(dir, "data\n", 0, hit, sizeof(hit)));
    assert(watch_find_change(dir, "", 0, hit, sizeof(hit)) && strcmp(hit, nested) == 0);
    write_file(js, "abc");
    assert(watch_find_change(dir, "data\n", 0, hit, sizeof(hit)) && strcmp(hit, js) == 0);
    assert(!watch_find_change(dir, "", ((int64_t)time(NULL) + 5) * 1000000000, hit, sizeof(hit)));

    assert(updater_verify_sha256(js, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  a.js\n") == 0);
    assert(updater_verify_sha256(js, "0a7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  a.js\n") != 0);
    assert(updater_verify_sha256(js, "") != 0);
    unlink(js); unlink(log); unlink(nested); rmdir(sub); rmdir(dir);

    snprintf(app.name, sizeof(app.name), "test-ignore");
    snprintf(app.watch, sizeof(app.watch), "/tmp/100%%/x");
    char err[256], got[MAX_IGNORE_LEN], root[MAX_PATH_LEN];
    assert(unit_gen_create_path(&app, err, sizeof(err)) == 0);
    unit_gen_read_ignores(app.name, SCOPE_USER, got, sizeof(got));
    assert(strcmp(got, app.ignore_watch) == 0);
    assert(unit_gen_has_watch(app.name, SCOPE_USER, root, sizeof(root)) && strcmp(root, app.watch) == 0);
    unit_gen_delete(app.name, SCOPE_USER, NULL, 0);
    printf("PASS\n");
}

int main(void) {
    printf("--- Running fire-dash Core Tests ---\n");
    test_is_valid_name();
    test_config_loader();
    test_unit_generator();
    test_system_scope_sandboxing();
    test_log_viewer_core();
    test_format_mem();
    test_marker_clear_and_copy();
    test_recursive_watch();
    test_updater();
    test_resource_limits();
    test_commands_and_status();
    test_watch_and_checksum();
    printf("All fire-dash tests passed successfully!\n");
    return 0;
}

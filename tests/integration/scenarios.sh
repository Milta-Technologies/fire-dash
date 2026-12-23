#!/usr/bin/env bash
# Runs inside the container started by run.sh. Each scenario gets its own user and so its own systemd
# instance: a daemon-reload in one cannot influence another.
USER_SCENARIOS="crash_limit default_limit manual_retry run_once memory apply script_names crash_report quoting env_values cwd names
watch_restart watch_ignored_files watch_loop watch_new_folder watch_many_folders stop_restart_watch tui tui_offline no_terminal update_ok update_bad"
ROOT_SCENARIOS="linger system_home system_owner"

fail() { echo "FAILED: $*"; exit 1; }
prop() { systemctl --user show "fire-$1.service" -p "$2" --value; }
expect() { local got; got="$(prop "$1" "$2")"; [ "$got" = "$3" ] || fail "$1: $2 is '$got', expected '$3'"; }
output_of() { journalctl --user -u "fire-$1.service" -o cat --no-pager; }
has() { grep -qF -- "$1" || fail "output lacks: $1"; }
plain() { sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g'; }
fake_curl() { # serves a fake release; $1 = checksum to publish
    mkdir -p bin
    cat > bin/curl <<C
#!/bin/bash
for a; do [ "\$p" = -o ] && out="\$a"; p="\$a"; url="\$a"; done
case "\$url" in
*.sha256) echo "$1  fdash" ;;
*/releases/download/*) printf '#!/bin/bash\necho NEW-VERSION\n' > "\$out" ;;
*) sleep 8; exit 1 ;;
esac
C
    chmod +x bin/curl
    cp /usr/local/bin/fdash bin/fdash
    export PATH="$PWD/bin:$PATH"
}

crash_limit() {
    fdash start "exit 1" --name x --restart-sec 1 --max-restarts 3 && fail "start reported success"
    sleep 9; expect x SubState failed; expect x NRestarts 4
}
default_limit() { fdash start "exit 1" --name x; sleep 74; expect x SubState failed; }
manual_retry() {
    fdash start "exit 1" --name x --restart-sec 1 --max-restarts 2; sleep 6; expect x SubState failed
    fdash start "exit 1" --name x --restart-sec 1 --max-restarts 2 | plain | has "crashed right after"
}
run_once() { fdash start "echo hi" --name x --no-autorestart | plain | has "ran and finished"; sleep 3; expect x NRestarts 0; }
memory() {
    printf 'import time\nb=[]\nwhile 1:\n  b.append(bytearray(b"x"*5000000)); time.sleep(.1)\n' > leak.py
    fdash start leak.py --name x --max-memory 60M; sleep 8
    [ "$(prop x NRestarts)" -ge 1 ] || fail "leaking app was not restarted"
    output_of x | has OOM
}
apply() {
    mkdir w
    echo '{"apps":[{"name":"x","script":"sleep 1111","watch":"./w","env":{"S":"x"}}]}' > c.json
    fdash start c.json; local pid; pid="$(prop x MainPID)"
    fdash start c.json | plain | has "already running"
    expect x MainPID "$pid"
    echo '{"apps":[{"name":"x","script":"sleep 2222"}]}' > c.json
    fdash start c.json || fail "second start"
    tr '\0' ' ' < "/proc/$(prop x MainPID)/cmdline" | has "sleep 2222"
    [ "$(ls ~/.config/systemd/user | grep -c fire-x)" = 1 ] || fail "old watch or env files left behind"
}
script_names() {
    echo 'console.log("got", process.argv[2]); setInterval(()=>{},1e3)' > app.js
    fdash start "app.js five" --name x || fail start
    output_of x | has "got five"
}
crash_report() {
    fdash start "echo boom >&2; exit 3" --name x > out && fail "start reported success"
    plain < out | has "exit code 3"
    sleep 6; fdash list | plain | has "crash-loop"
}
quoting() {
    cat > c.json <<'J'
{"apps":[{"name":"x","script":"X=5; echo \"a  b\" val=$X pct=50%d 'q\\n' $(echo sub); node -e \"console.log('js', 100%7)\"; sleep 500"}]}
J
    fdash start c.json || fail start
    output_of x | has 'a  b val=5 pct=50%d q\n sub'
    fdash start 'X=6; echo cli=$X; sleep 500' --name y; output_of y | has "cli=6"
}
env_values() {
    cat > c.json <<'J'
{"apps":[{"name":"x","script":"sleep 500","env":{"PW":"a#b \"c\" \\d $e `f` 'g'"}}]}
J
    fdash start c.json; tr '\0' '\n' < "/proc/$(prop x MainPID)/environ" | has 'PW=a#b "c" \d $e `f` '"'g'"
}
cwd() {
    mkdir "s b%d"; fdash start "sleep 500" --name x --cwd "s b%d" || fail start
    [ "$(readlink "/proc/$(prop x MainPID)/cwd")" = "$PWD/s b%d" ] || fail "wrong directory"
    fdash start "sleep 1" --name y --cwd nope && fail "missing directory accepted"; true
}
names() {
    local c; for c in stop restart delete logs; do fdash $c typo && fail "$c accepted an unknown name"; done
    fdash start "sleep 1" --name a-restart && fail "reserved name accepted"; true
}
watch_restart() {
    mkdir -p src/deep; echo 1 > src/deep/a.js; fdash start "sleep 500" --name x --watch src
    local pid; pid="$(prop x MainPID)"; echo 2 > src/deep/a.js; sleep 4
    [ "$(prop x MainPID)" != "$pid" ] || fail "no restart after an edit"
    pid="$(prop x MainPID)"; sleep 4; expect x MainPID "$pid"
    # rsync -t and cp -p keep old timestamps
    echo 3 > /var/tmp/x.$$; touch -d '2020-01-01' /var/tmp/x.$$; cp -p /var/tmp/x.$$ src/deep/a.js; sleep 4
    [ "$(prop x MainPID)" != "$pid" ] || fail "no restart after a copy with an old timestamp"
}
watch_ignored_files() {
    mkdir data; fdash start "while :; do date >> app.log; date > data/x; date > state.csv; sleep .2; done" --name x --watch . --ignore-watch "./data/,*.csv"
    local pid; pid="$(prop x MainPID)"; sleep 15; expect x MainPID "$pid"
    fdash list | plain | has "✓ active"
    local lines; lines="$(journalctl --user --no-pager | grep -c 'x-restart')"; [ "$lines" -lt 5 ] || fail "$lines journal lines from ignored writes"
    echo 1 > real.js; sleep 4; [ "$(prop x MainPID)" != "$pid" ] || fail "real edits no longer restart"
}
watch_loop() {
    fdash start "while :; do date > state.txt; sleep .2; done" --name x --watch .; sleep 45
    [ "$(systemctl --user is-active fire-x.path)" = inactive ] || fail "watcher still running"
    expect x ActiveState active
    journalctl --user --no-pager | has "Add it to ignore_watch"
}
watch_new_folder() {
    mkdir src; fdash start "sleep 500" --name x --watch src; local pid; pid="$(prop x MainPID)"
    mkdir src/new; echo 1 > src/new/a.js; sleep 4; [ "$(prop x MainPID)" != "$pid" ] || fail "file in a new folder ignored"
}
watch_many_folders() {
    mkdir -p src/d{1..200}; fdash start "sleep 500" --name x --watch src | plain | has "too many folders"
    fdash list | plain | has "✓ active"
    local pid; pid="$(prop x MainPID)"; echo 1 > src/a.js; sleep 4; [ "$(prop x MainPID)" != "$pid" ] || fail "no restart"
}
stop_restart_watch() {
    mkdir src; fdash start "sleep 500" --name x --watch src; fdash stop x; echo 1 > src/a.js; fdash restart x
    [ "$(systemctl --user is-active fire-x.path)" = active ] || fail "watch not active again"
    local pid; pid="$(prop x MainPID)"; echo 1 > src/ignored.log; sleep 4; expect x MainPID "$pid"
}
tui() {
    fdash start "exit 1" --name loop; fdash start "sleep 500" --name fine; sleep 5
    (sleep 3; printf q) | TERM=xterm script -qc 'stty rows 40 cols 130; fdash' /dev/null | plain > out
    has "crash-loop" < out; has "fine" < out
}
tui_offline() { # the update check hangs for 8s per request
    fake_curl none
    (sleep 2; printf q) | TERM=xterm timeout 5 script -qc 'stty rows 40 cols 130; fdash' /dev/null | plain | has "ALL APPS"
}
no_terminal() {
    timeout 3 fdash < /dev/null > out || fail "hangs without a terminal"
    plain < out | has "Scope: USER"
    # Terminal disappears while the dashboard is open
    python3 - <<'P' || fail "keeps running after its terminal closed"
import os, pty, signal, sys, time
pid, fd = pty.fork()
if pid == 0:
    signal.signal(signal.SIGHUP, signal.SIG_IGN)
    os.execvp("bash", ["bash", "-c", "trap '' HUP; exec fdash"])
time.sleep(2); os.close(fd); time.sleep(2)
done, _ = os.waitpid(pid, os.WNOHANG)
if not done: os.kill(pid, 9)
sys.exit(0 if done else 1)
P
}
update_ok() {
    fake_curl "$(printf '#!/bin/bash\necho NEW-VERSION\n' | sha256sum | cut -d' ' -f1)"
    bin/fdash update 9.9.9 || fail update; [ "$(bin/fdash)" = NEW-VERSION ] || fail "binary not replaced"
}
update_bad() {
    fake_curl "$(printf 'something else' | sha256sum | cut -d' ' -f1)"
    bin/fdash update 9.9.9 && fail "accepted a bad checksum"
    bin/fdash --version | has "fdash version"; [ -z "$(ls bin | grep new)" ] || fail "download left behind"
    bin/fdash update '1;touch pwned' && fail "accepted a bad version"; [ ! -e pwned ] || fail "command injection"
}

linger() {
    useradd -m lin; loginctl enable-linger lin; sleep 2; systemctl start "user@$(id -u lin)"; rm -f /var/lib/systemd/linger/lin
    as_user lin 'fdash start "sleep 500" --name x' | plain | has "will stop when you log out"
    as_user lin 'fdash save' > out && fail "save succeeded without lingering"
    has "sudo loginctl enable-linger lin" < out
    loginctl enable-linger lin; as_user lin 'fdash save' || fail "save"
}
system_home() {
    useradd -m hom; mkdir -p /home/hom/app; chown hom /home/hom/app; cd /home/hom/app || exit 1
    SUDO_USER=hom fdash start "touch ../upload && id -un; sleep 500" --name home --system || fail start
    [ "$(stat -c %U /home/hom/upload)" = hom ] || fail "cannot write in /home"
}
system_owner() {
    useradd -m own; mkdir -p /srv/own /srv/root; chown own /srv/own
    cd /srv/own || exit 1; env -u SUDO_USER fdash start "sleep 500" --name owned --system | plain | has "Runs as user own"
    [ "$(ps -o user= -p "$(systemctl show fire-owned -p MainPID --value)")" = own ] || fail "not running as the owner"
    cd /srv/root || exit 1; env -u SUDO_USER fdash start "sleep 500" --name rooted --system | plain | has "Warning: as root"
    fdash start "sleep 500" --name rooted --system --run-as own | plain | has "Runs as user own"
    fdash start "sleep 500" --name bad --system --run-as nobodyhere && fail "unknown user accepted"; true
}

as_user() {
    local uid; uid="$(id -u "$1")"
    su "$1" -c "cd; export XDG_RUNTIME_DIR=/run/user/$uid DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$uid/bus; $2"
}

case "${1:-}" in
--list) echo ${SCENARIOS:-$USER_SCENARIOS $ROOT_SCENARIOS} ;;
--inner) mkdir -p ~/work && cd ~/work || exit 1; "$2" || fail "$2 returned $?"; exit 0 ;;
*)
    [ -f /.dockerenv ] || { echo "Only run this through run.sh"; exit 1; }
    if [[ " $ROOT_SCENARIOS " == *" $1 "* ]]; then
        cd "$(mktemp -d)" || exit 1; "$1" || fail "$1 returned $?"; exit 0
    fi
    user="t-${1//_/-}"
    useradd -m -s /bin/bash "$user" && loginctl enable-linger "$user" || exit 1
    for _ in $(seq 40); do [ -S "/run/user/$(id -u "$user")/bus" ] && break; sleep 0.25; done
    as_user "$user" "bash /opt/fdash/tests/integration/scenarios.sh --inner $1"
    ;;
esac

# 🔥 fdash (fire-dash)

> **The ultra-lightweight terminal process dashboard & manager on top of `systemd`.**  
> Written in pure C (ANSI C99) with zero external TUI dependencies. Binary size: **~115 KB** (stripped).  
> Primary command: **`fdash`** (alias: `fire-dash`).

---

## ⚡ Why fdash?

`pm2` is friendly, but it brings along a massive Node.js runtime, high idle memory consumption (50–100 MB+), and custom daemon failure modes. `systemd` is the rock-solid, kernel-level standard on modern Linux, but raw `systemctl` lacks an interactive terminal dashboard, quick developer commands, ecosystem JSON configs, and unified live log streaming.

**`fdash` gives you the best of both worlds:**
1. **Rock-Solid Foundation:** Every process is a true native `systemd` service (`fire-<name>.service`).
2. **Ultra-Lightweight C Binary:** Consumes virtually **0 MB** RAM at idle and builds into a single self-contained ~115 KB executable.
3. **PM2-like Developer Ergonomics:** Simple commands like `fdash start`, `stop`, `restart`, `delete`, `logs`, `save`.
4. **Live Split-Pane TUI Dashboard:** Running `fdash` with no arguments opens an interactive terminal UI with live memory metrics, process list, and real-time journal log tailing with search.
5. **Native Watch Mode via Systemd `.path` Units:** File watch triggers auto-restart natively through systemd without keeping extra Node.js/Python watcher daemons alive in memory!
6. **Multi-App Config:** Define all your services in a `fire.config.json` (or `ecosystem.config.json`) and start them in one command.

---

## 🖥️ Interactive TUI Dashboard

Running `fdash` without arguments (or typing `fdash monit`) opens the split-pane dashboard:

```text
🔥 fdash v1.1.0  │  Scope: USER (~/.config)  │  Online: 3/3  │  RAM: 142.4 MB          00:15:32
───────────────────────────────────────────────────────────────────────────────────────────────────
  ID   NAME               STATUS       PID      MEMORY     RESTARTS WATCH       
  ──── ────────────────── ──────────── ──────── ────────── ──────── ────────────
► 0    api-service        ● active     14208    48.2 MB    0        ✓ active    
  1    worker-queue       ● active     14219    68.5 MB    1        -           
  2    metrics-agent      ● active     14234    25.7 MB    0        ✓ active    
───────────────────────────────────────────────────────────────────────────────────────────────────
 [↑/↓/j/k] Select  [s] Start  [x] Stop  [r] Restart  [d] Delete  [/] Search  [U] Upgrade  [q] Quit
╭─ Logs: api-service (100 lines) [Filter: ""] [auto-scroll: ON] ───────────────────────────────────╮
  2026-09-25T00:14:22+0000 server [14208]: [INFO] Database connection established
  2026-09-25T00:14:23+0000 server [14208]: [INFO] HTTP server listening on port 3000
  2026-09-25T00:14:25+0000 server [14208]: [GET] /healthcheck 200 OK (1.2ms)
╰──────────────────────────────────────────────────────────────────────────────────────────────────╯
```

### Dashboard Keyboard Shortcuts:
- `↑` / `↓` or `k` / `j`: Navigate applications in table (or navigate/select log lines when in log mode)
- `←` / `→`: Switch focus between Process Table and Live Logs
- `Tab`: Toggle focus between Process Table and Live Logs
- `Enter` or `o`: Open **Log Detail Inspector** for selected log line (or toggle Fullscreen if no log is selected)
- `m`: Insert a visual checkpoint marker (`─── [MARK: HH:MM:SS] ───`) below selected log line (or at bottom if none selected)
- `M`: Clear all checkpoint markers
- `c`: Copy to clipboard (`pbcopy` / `wl-copy` / `xclip` / OSC 52 terminal clipboard):
  - **1 marker placed**: copies all logs below the marker to bottom (clean text for AI)
  - **2 markers placed**: copies all logs between the two markers
  - **0 markers placed**: copies the selected log line / inspected payload
- `a`: Quick-toggle between active single-app logs and unified `[ALL APPS]` stream
- `f`: Toggle **Fullscreen Log View** (expands logs to full terminal height)
- `l`: Cycle log triage filter level: `ALL` ➔ `WARN+ERR` ➔ `ERR ONLY`
- `/`: Interactive log search with instant keyword highlighting (`Esc` to cancel, `Enter` to commit)
- `Space`: **Pause / Resume** live auto-scroll (buffers incoming logs in background)
- `PageUp` / `PageDown` or `u` / `d`: Scroll through logs (10 / 5 lines) when log view is active
- `Home` or `g`: Jump to oldest log line in buffer
- `End` or `b` or `G`: Jump to bottom / resume auto-scroll
- `s`: Start selected application (or all applications if `[ALL APPS]` is selected)
- `x`: Stop selected application (or all applications if `[ALL APPS]` is selected)
- `r`: Restart selected application (or all applications if `[ALL APPS]` is selected)
- `d`: Delete service unit with interactive safety confirmation prompt `[y/n/Esc]` (when process table is focused)
- `U`: **Self-Update / Upgrade** to latest release with interactive confirmation `[y/n/Esc]`
- `Esc`: Unselect log line, close Inspector, exit fullscreen, or clear search filter
- `q` or `Ctrl+C`: Exit dashboard cleanly (kills & reaps streaming background processes)

---

## 🚀 Installation

### 1. One-Line Install (Recommended)
Automatically detects your OS (Linux/macOS) and architecture (`amd64`/`arm64`), downloads the latest release, installs `fdash` to `/usr/local/bin`, and creates the `fire-dash` alias:
```bash
curl -fsSL https://raw.githubusercontent.com/Milta-Technologies/fire-dash/main/install.sh | bash
```

### 2. Build from Source
```bash
git clone https://github.com/Milta-Technologies/fire-dash.git
cd fire-dash
make
sudo make install
```
Requirements: Standard C compiler (`gcc` or `clang`), `make`, and `systemd`. Optional: `libsystemd-dev` for native D-Bus integration (auto-detected; falls back cleanly to direct systemctl interface if absent).

---

## 🛠️ CLI Commands & Usage

### 1. Starting an App
```bash
# Start a script with auto-derived name (.js, .py and .sh files get node, python3 and bash)
fdash start app.js

# Custom name and working directory
fdash start "node server.js" --name api --cwd /var/www/api

# Enable watch mode (creates fire-api.path watching the folder)
fdash start "python3 bot.py" --name discord-bot --watch ./src

# Target system scope (/etc/systemd/system) instead of user scope
# Runs as you (the sudo user), or as the folder's owner from a root login. Override with --run-as
sudo fdash start "node prod.js" --name prod-api --system
```

Commands run exactly as they would in your shell, including quotes, `$VARS` and pipes. After starting, `fdash` watches the app for two seconds. If it dies, you get its exit code and last output, and `fdash` exits with status 1. `fdash restart` does the same.

### 2. Multi-App Config (`fire.config.json`)
Create a `fire.config.json` in your project root:
```json
{
  "apps": [
    {
      "name": "api-service",
      "script": "npm start",
      "cwd": "./server",
      "env": {
        "NODE_ENV": "production",
        "PORT": "3000"
      },
      "watch": "./server/src",
      "restart_sec": 2,
      "max_memory": "500M"
    },
    {
      "name": "worker-queue",
      "script": "python3 -m worker.main",
      "cwd": "./worker",
      "restart_sec": 3
    }
  ]
}
```

Build before starting (`npm run build && fdash start`), not inside `script`: anything in `script` runs again on every restart.

#### Protecting your server
| Config key | CLI flag | Default | What it does |
|---|---|---|---|
| `max_memory` (or `max_memory_restart`) | `--max-memory 500M` | no limit | Hard limit including child processes. The app is killed and restarted above it. Needs cgroup v2. |
| `max_restarts` | `--max-restarts 30` | `30` | Give up and show `failed` if the app keeps dying within about 30 seconds of starting. `0` = never give up. |
| `autorestart` | `--no-autorestart` | `true` | Set to `false` for scripts that should run once. |
| `ignore_watch` | `--ignore-watch "data,*.csv"` | logs, databases, pid files | Files and folders in the watched folder that must not cause a restart. In the config: `["data", "*.csv"]`. |
| `restart_max_delay` | `--restart-max-delay 60` | off | Grow the delay between restarts up to this many seconds. Needs systemd 254+, ignored on older versions. |

Watch mode restarts the app about a second after a file changes. If an app keeps changing its own watched files, fdash stops watching after 12 restarts in a minute; the log names the file to add to `ignore_watch`. Up to 100 subfolders are watched per app. Deleting a file does not trigger a restart.

`fdash start` or `fdash restart` gives an app that was stopped by `max_restarts` a fresh set of attempts.

Start all apps at once:
```bash
fdash start
# or specify file:
fdash start fire.config.json
```
Run it again after editing the config: running apps whose settings changed are restarted, the others are left alone.

### 3. Process Control
```bash
# Stop a service or all services
fdash stop api-service
fdash stop all

# Restart a service or all services
fdash restart api-service
fdash restart all

# Delete / unregister services
fdash delete api-service
fdash delete all
```

### 4. Viewing Status & Logs
```bash
# Non-interactive CLI table (ideal for scripts and CI)
fdash list
fdash ls

# Status: active, starting, restarting (just died, trying again), crash-loop (keeps dying),
#         failed (gave up), stopping, stopped
# Watch:  active, failed (stopped by systemd), off (app stopped, or it kept changing its
#         own watched files)

# Stream logs in terminal
fdash logs api-service -f
fdash logs -n 100
```

### 5. Persist Across Reboots
```bash
fdash save
```
Enables all currently registered `fire-*` units with systemd so they boot automatically on system restart.

In user scope, systemd stops your apps when you log out unless *lingering* is on. `fdash save` turns it on, or prints the `sudo loginctl enable-linger <user>` command to run if it isn't allowed to.

### 6. In-App Updates & Upgrades
```bash
# Check for updates and self-update the binary in-place
fdash update
fdash upgrade

# Pin or install an explicit version
fdash update 1.1.0
```
Every update is checked against its published SHA-256 checksum before it is installed.

When running the interactive TUI dashboard, `fdash` automatically checks for new releases in the background (cached for 6 hours with zero startup delay). If a newer version is published, a golden `✨ vX.X.X AVAILABLE [U]` badge appears in the header. Pressing `U` brings up an interactive confirmation prompt `[y/n/Esc]` to upgrade and restart immediately!

---

## 📐 Architecture

- **`src/tui.c`**: ANSI escape sequences with raw termios. Double-buffered single-write frame pipeline. Zero dependencies on ncurses.
- **`src/unit_gen.c`**: Generates standard INI `fire-<name>.service`, `fire-<name>.path`, and restart companion units in `~/.config/systemd/user/` or `/etc/systemd/system/`. Isolates environment variables in `0600` `.env` files and applies process sandboxing for `--system`.
- **`src/dbus_systemd.c`**: Direct D-Bus (`sd-bus`) communication and safe argument-vector `systemctl` interface (zero shell invocation), querying unit active states, restart counters, and `/proc/<pid>/` memory metrics.
- **`src/log_viewer.c`**: Ring-buffered journal log streamer with non-blocking pipes, search indexing, and auto-scroll handling.
- **`src/watch.c`**: The check run by each `.path` trigger: skips ignored files and restarts the app only for real changes.
- **`src/config.c` & `src/cJSON.c`**: Embedded lightweight JSON parser for config files.

### Tests
```bash
make test          # unit tests
make integration   # full scenarios against real systemd in throwaway Docker containers
```

---

## ⚖️ License
MIT License. Free and open source.

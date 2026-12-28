# Lerp Shell CLI Reference (`lerp-shell-ctl`, `lerp-config-ctl` & `lerp`)

`lerp-shell-ctl` (`1.0.0`) is the native command-line interface and Unix-socket IPC client for `lerp-shell`. It provides live shell inspection, desktop configuration across all 14 schema sections, overlay and action triggers, native plugin lifecycle/developer tools, and shell completions.

---

## 1. Connection, Global Flags & Output Modes

`lerp-shell-ctl` connects to the `lerp-shell` Unix domain socket:

- **Default socket:** `$XDG_RUNTIME_DIR/lerp-shell.sock` (fallback `/tmp/lerp-shell.sock`)
- **Environment override:** `LERP_SHELL_SOCKET=/path/to/lerp-shell.sock`
- **Flag override:** `--socket <path>` (or `-s <path>`)

### Global Flags

Place global flags before the command:

| Flag | Short | Default | Description |
| :--- | :--- | :--- | :--- |
| `--json` | — | Auto when piped | Emit structured compact JSON (`jq`-friendly; preferred for scripts and AI agents). |
| `--pretty` | — | Off | Emit pretty-printed indented JSON. |
| `--raw` | — | Off | Emit the raw, unformatted IPC response line without wrapping or reformatting. |
| `--socket <path>` | `-s` | `$XDG_RUNTIME_DIR/lerp-shell.sock` | Override the `lerp-shell` IPC socket path. |
| `--timeout <ms>` | — | `2000` | Socket connect/read timeout in milliseconds. |
| `--help` | `-h` | — | Print top-level or subcommand usage help. |
| `--version` | `-v` | — | Print `lerp-shell-ctl 1.0.0`. |

### TTY vs. Piped JSON Behavior

| stdout | Default format | Override |
| :--- | :--- | :--- |
| Interactive terminal (TTY) | Human-readable text / tables | Pass `--json` or `--pretty` for JSON, `--raw` for unformatted payload. |
| Pipe / subshell / redirect (non-TTY) | Structured JSON automatically | Pass `--raw` for plain scalar strings (e.g. inside `$(...)`), or `--pretty` for indented JSON. |

### Exit Codes

| Code | Meaning |
| :--- | :--- |
| `0` | Success |
| `1` | IPC / runtime command error returned by `lerp-shell` |
| `2` | Usage error, invalid flags, or failed socket connection (`lerp-shell` not running) |

---

## 2. Inspection & Lifecycle

```sh
# Health check (returns "pong")
lerp-shell-ctl ping

# Comprehensive shell status (PID, socket, screens, active theme, plugins, metrics)
lerp-shell-ctl status
lerp-shell-ctl --json status

# List all registered IPC targets (built-in + plugin-registered)
lerp-shell-ctl targets

# Built-in topic help
lerp-shell-ctl help
lerp-shell-ctl help config
lerp-shell-ctl help plugins

# Live window, QQuickItem, and memory metrics (VmRSS / RssAnon / RssFile)
lerp-shell-ctl metrics

# Cleanly restart lerp-shell (lerp-shell.service when systemd-managed)
lerp-shell-ctl restart

# View or follow lerp-shell logs
lerp-shell-ctl logs
lerp-shell-ctl logs -n 100
lerp-shell-ctl logs -f

# Close all currently open overlays and popovers
lerp-shell-ctl close

# Request lerp-shell to exit cleanly
lerp-shell-ctl quit
```

---

## 3. Full Desktop Configuration (`config`)

`lerp-shell` reads and writes `~/.config/lerp/config.json` through `lerp-settingsd` / `TypedSettings` with full schema validation and type coercion. Dotted `<section.key>` and space-separated `<section> <key>` syntax are both supported.

### Subcommands

| Command | Description |
| :--- | :--- |
| `config sections` | List all 14 configuration sections. |
| `config schema [section]` | Print field names, types, ranges, enums, and global-only keys for all sections or one section. |
| `config get <sec> <key>` | Read a single live value (`config get bar barHeight` or `config get bar.barHeight`). |
| `config getSection <sec>` | Dump all current key/value pairs in `<sec>` as JSON. |
| `config set <sec.key> <val>` | Set a live typed value (`config set bar.barHeight 32` or `config set bar barHeight 32`). |
| `config patch <sec> '<json>'` | Atomically patch multiple keys in a single section. |
| `config diff [sec]` | Show only keys whose current values differ from embedded defaults. |
| `config defaults <sec>` | Show embedded schema defaults for `<sec>`. |
| `config reset <sec> [key]` | Reset one key or an entire section back to its defaults. |
| `config flush` | Reload/flush live shell configuration state. |

### Workflow Examples

```sh
# Discover sections and schema constraints
lerp-shell-ctl config sections
lerp-shell-ctl --json config schema dock

# Read values (both space-separated and dotted forms)
lerp-shell-ctl config get bar barHeight
lerp-shell-ctl config get bar.barHeight

# Write single values
lerp-shell-ctl config set appearance.accent '#0A84FF'
lerp-shell-ctl config set dock.iconSize 48

# Atomically patch multiple keys in a section
lerp-shell-ctl config patch glass '{"blurEnabled":true,"blur":12,"opacity":0.82,"rim":0.5}'

# Inspect overrides vs. defaults, then reset if needed
lerp-shell-ctl config diff
lerp-shell-ctl config diff bar
lerp-shell-ctl config defaults dock
lerp-shell-ctl config reset dock iconSize
lerp-shell-ctl config reset dock
lerp-shell-ctl config flush
```

### Real Examples Across All 14 Sections

| # | Section | Example Commands |
| :--- | :--- | :--- |
| 1 | `appearance` | `lerp-shell-ctl config set appearance.appearanceMode dark`<br>`lerp-shell-ctl config set appearance.accent '#0A84FF'`<br>`lerp-shell-ctl config set appearance.reduceMotion false` |
| 2 | `glass` | `lerp-shell-ctl config set glass.enabled true`<br>`lerp-shell-ctl config patch glass '{"blurEnabled":true,"blur":10,"opacity":0.80,"reduceTransparency":false}'` |
| 3 | `bar` | `lerp-shell-ctl config set bar.barHeight 30`<br>`lerp-shell-ctl config set bar.profile full`<br>`lerp-shell-ctl config set bar.use24h true` |
| 4 | `dock` | `lerp-shell-ctl config set dock.iconSize 48`<br>`lerp-shell-ctl config set dock.magnificationEnabled true`<br>`lerp-shell-ctl config set dock.hideMode smart` |
| 5 | `widgets` | `lerp-shell-ctl config set widgets.tempUnit C`<br>`lerp-shell-ctl config set widgets.cityName "San Francisco"`<br>`lerp-shell-ctl config set widgets.widgetScale 1.0` |
| 6 | `tokens` | `lerp-shell-ctl config getSection tokens`<br>`lerp-shell-ctl config schema tokens` *(design token overrides: `motion`, `radius`, `space`, `type`)* |
| 7 | `plugins` | `lerp-shell-ctl config get plugins.theme`<br>`lerp-shell-ctl config get plugins.enabled`<br>`lerp-shell-ctl config get plugins.placements` |
| 8 | `titlebars` | `lerp-shell-ctl config get titlebars.forced`<br>`lerp-shell-ctl config get titlebars.hidden` |
| 9 | `input` | `lerp-shell-ctl config set input.kbRepeatDelay 250`<br>`lerp-shell-ctl config set input.kbRepeatRate 35`<br>`lerp-shell-ctl config set input.tpNatural true` |
| 10 | `power` | `lerp-shell-ctl config set power.idleBlankMinutes 10`<br>`lerp-shell-ctl config set power.idleLockMinutes 15`<br>`lerp-shell-ctl config set power.keepAwake false` |
| 11 | `notifications` | `lerp-shell-ctl config set notifications.notificationsEnabled true`<br>`lerp-shell-ctl config set notifications.notifDnd false` |
| 12 | `spotlight` | `lerp-shell-ctl config set spotlight.spotlightEnabled true`<br>`lerp-shell-ctl config set spotlight.clipHistory true`<br>`lerp-shell-ctl config set spotlight.spotlightCalc true` |
| 13 | `system` | `lerp-shell-ctl config set system.gamingAuto true`<br>`lerp-shell-ctl config set system.nightOn true`<br>`lerp-shell-ctl config set system.recordAudio true` |
| 14 | `accessibility` | `lerp-shell-ctl config set accessibility.monoAudio false`<br>`lerp-shell-ctl config set accessibility.showBorders false`<br>`lerp-shell-ctl config set accessibility.zoomScroll true` |

---

## 3.5 Direct Headless Config CLI (`lerp-config-ctl`)

`lerp-config-ctl` (`1.0.0`, pure C++23 `Qt6::Core + Qt6::DBus`) talks directly to `lerp-settingsd` over D-Bus without requiring a running `lerp-shell`:

- **Reads:** session D-Bus (`org.lerp.Settings`)
- **Writes:** authenticated admin peer bus (`$XDG_RUNTIME_DIR/lerp-admin/bus`)

`lerp config` and `lerp-config` delegate directly to `lerp-config-ctl` for all store operations (`lerp-settingsd` persists atomically and notifies live subscribers automatically). Use `lerp-shell-ctl config` when inspecting or modifying config through the live shell IPC socket, and `lerp-config-ctl` for headless scripts, dotfiles, and pre-session setup.

### Global Options (before command)

| Flag | Description |
| :--- | :--- |
| `-h`, `--help` | Show categorized help and exit `0`. |
| `-v`, `--version` | Show `lerp-config-ctl 1.0.0 (Qt <version>)` and exit `0`. |
| `--json` | Emit compact JSON output. |
| `--pretty` | Emit indented JSON output. |
| `--raw` | Emit raw scalar output. |

### Commands

| Command | Description |
| :--- | :--- |
| `sections` | List all 14 configuration sections (JSON array when piped or `--json`). |
| `schema [section]` | Roster `{section: [keys...]}` with no arg, or rich `{key: {type, default, value, modified, globalOnly, min?, max?, enum?}}` JSON for one section (falls back to defaults if daemon offline). |
| `defaults <section>` | Print canonical defaults JSON for `<section>`. |
| `list [section]` | Print embedded defaults for all sections or one section. |
| `diff [section]` | Show only keys differing from defaults (aligned `SECTION.KEY  DEFAULT -> VALUE` on TTY, JSON when piped or `--json`). |
| `export [file]` | Atomically dump live settings merged over all defaults to stdout or `[file]`. |
| `get <sec> [key]` / `get <sec.key>` | Read a section JSON or single live value. |
| `set <sec> <key> <val>` / `set <sec.key> <val>` | Write a typed value. |
| `patch <sec> '<json>'` | Atomically patch multiple keys in one section. |
| `patch-batch '<json>'` | Atomically patch multiple sections. |
| `reset <sec> [key]` / `reset <sec.key>` | Reset a section or single key to defaults. |
| `sync-greeter` | Sync greeter configuration. |
| `ping` | Ping `lerp-settingsd` over the admin peer bus. |

```sh
# Headless discovery and inspection (works even when lerp-shell is stopped)
lerp-config-ctl sections
lerp-config-ctl --json schema bar
lerp-config-ctl defaults dock
lerp-config-ctl diff bar

# Dotted key shorthand for get / set / reset
lerp-config-ctl get bar.barHeight
lerp-config-ctl set bar.barHeight 36
lerp-config-ctl reset bar.barHeight

# Full export / import via lerp-config
lerp-config-ctl export ~/.config/lerp/backup.json
lerp-config import ~/.config/lerp/backup.json --dry-run
lerp config apply ~/.config/lerp/backup.json
```

---

## 4. Appearance, Overlays & Actions

### Appearance & Wallpaper

```sh
# Read or switch appearance mode (dark | light | auto)
lerp-shell-ctl appearance get
lerp-shell-ctl appearance set dark
lerp-shell-ctl appearance set light
lerp-shell-ctl appearance set auto

# Wallpaper picker and live wallpaper control
lerp-shell-ctl wallpaper toggle                      # open | close | toggle
lerp-shell-ctl wallpaper set ~/Pictures/wall.png
lerp-shell-ctl wallpaper setPair ~/Pictures/day.png ~/Pictures/night.png
lerp-shell-ctl wallpaper appearance auto             # auto | light | dark | dynamic
lerp-shell-ctl wallpaper refresh
```

### Overlays & Popovers

```sh
# Control Center (`controlcenter` or `cc`)
lerp-shell-ctl cc toggle                             # open | close | toggle
lerp-shell-ctl controlcenter edit on                 # edit [on|off|toggle]

# Notification Center (`notifications` or `notif`)
lerp-shell-ctl notif toggle                          # open | close | toggle
lerp-shell-ctl notifications clear
lerp-shell-ctl notifications dnd toggle              # on | off | toggle

# Spotlight launcher
lerp-shell-ctl spotlight toggle                      # open | close | toggle
lerp-shell-ctl spotlight apps                        # applications grid
lerp-shell-ctl spotlight clipboard                   # clipboard history
lerp-shell-ctl spotlight emoji                       # emoji picker

# Top-bar popovers (shorthands: menu, calendar, volume, wifi, bluetooth)
lerp-shell-ctl popover menu
lerp-shell-ctl popover calendar
lerp-shell-ctl popover volume
lerp-shell-ctl popover wifi
lerp-shell-ctl popover bluetooth
lerp-shell-ctl popover close

# Window Switcher & Mission Control Overview
lerp-shell-ctl switcher next                         # next | prev | commit | close
lerp-shell-ctl overview toggle                       # open | close | toggle

# Close any open overlay
lerp-shell-ctl close
```

### OSD, Capture, Recording, Tray, Privacy, Gaming & Settings

```sh
# Trigger on-screen display (volume | brightness | mic | keyboard | capslock)
lerp-shell-ctl osd volume 0.75 false
lerp-shell-ctl osd volume 0.0 true
lerp-shell-ctl osd brightness 0.60

# Screenshot & capture modes (delegates to lerp-capture)
lerp-shell-ctl screenshot region                     # region | screen | window | color | ocr | qr
lerp-shell-ctl screenshot ocr

# Screen recording
lerp-shell-ctl record status                         # idle | recording
lerp-shell-ctl record toggle                         # toggle | start | stop | status

# System tray & privacy indicators
lerp-shell-ctl --json tray list
lerp-shell-ctl --json privacy                        # {"mic":[],"cam":[],"share":[],"recording":false}

# Gaming mode (suppresses idle/occlusion overhead)
lerp-shell-ctl gaming get                            # on | off
lerp-shell-ctl gaming toggle                         # get | on | off | toggle

# Open standalone Settings app (optional page id)
lerp-shell-ctl settings open
lerp-shell-ctl settings open appearance
```

---

## 5. Plugin Management & Developer Tools

`lerp-shell` loads built-in and native C++23 `.so` plugins from `~/.config/lerp/plugins/<id>/`. See [`PLUGINS.md`](PLUGINS.md) for the full plugin SDK and ABI specification.

### Runtime Plugin Commands

```sh
# List all discovered plugins (built-in and external)
lerp-shell-ctl plugins list
lerp-shell-ctl --json plugins list

# Inspect a plugin's state, manifest summary, revision, and errors
lerp-shell-ctl plugins info com.example.pomodoro
lerp-shell-ctl plugins errors com.example.pomodoro

# Enable, disable, or hot-reload plugins
lerp-shell-ctl plugins enable com.example.pomodoro
lerp-shell-ctl plugins disable com.example.pomodoro
lerp-shell-ctl plugins reload                        # reload all plugins
lerp-shell-ctl plugins reload com.example.pomodoro   # reload a single plugin

# Invoke a plugin's surfaceCall(method, arg) handler
lerp-shell-ctl plugins call com.example.pomodoro toggle
lerp-shell-ctl plugins call com.example.pomodoro setMinutes 25

# Read plugin schemas/values or update a plugin setting
lerp-shell-ctl --json plugins settings
lerp-shell-ctl plugins settings set com.example.pomodoro workMinutes 30

# View or change bar-widget placement
# Sections: left | centerBegin | center | centerEnd | rightBegin | right
lerp-shell-ctl plugins placements
lerp-shell-ctl plugins place com.example.pomodoro rightBegin 0

# List, activate, or clear theme plugins
lerp-shell-ctl plugins themes
lerp-shell-ctl plugins theme com.example.nord
lerp-shell-ctl plugins themeoff
```

Additional plugin runtime actions are available for surfaces and extensions: `widgets`, `panels`, `menus`, `openpanel`/`closepanel`, `openoverlay`/`closeoverlay`, `openmenu`/`closemenu`, `commands`, `run <pluginId> <commandId>`, `search <query>`, `controlTiles`, and `services`.

### Offline Developer Tools

These commands run locally without requiring a running `lerp-shell`:

```sh
# Inspect a compiled .so plugin's ELF .note.lerp.abi header and exported C ABI symbols
# (verifies ABI/Qt compatibility before dlopen)
lerp-shell-ctl plugins inspect ./build/libpomodoro.so
lerp-shell-ctl --json plugins inspect ./build/libpomodoro.so

# Scaffold a new pure C++23 LerpKit plugin project (manifest.json, CMakeLists.txt, C++ source)
lerp-shell-ctl plugins new com.example.pomodoro
lerp-shell-ctl plugins new com.example.pomodoro ~/src/lerp-pomodoro
```

---

## 6. Shell Completions

Generate and install tab completions for Bash, Zsh, or Fish:

```sh
# Bash
mkdir -p ~/.local/share/bash-completion/completions
lerp-shell-ctl completions bash > ~/.local/share/bash-completion/completions/lerp-shell-ctl

# Zsh (ensure ~/.local/share/zsh/site-functions is in $fpath)
mkdir -p ~/.local/share/zsh/site-functions
lerp-shell-ctl completions zsh > ~/.local/share/zsh/site-functions/_lerp-shell-ctl

# Fish
mkdir -p ~/.config/fish/completions
lerp-shell-ctl completions fish > ~/.config/fish/completions/lerp-shell-ctl.fish
```

---

## 7. Top-Level `lerp` CLI Quick Map

`lerp` is the unified desktop entrypoint that wraps `lerp-shell-ctl` alongside Hyprland, theme-pack, and session utilities:

| Command | Behavior |
| :--- | :--- |
| `lerp shell status \| ping \| restart \| start \| stop \| logs \| targets \| metrics \| ctl [...]` | Control and inspect `lerp-shell` (`start`/`stop` manage `lerp-shell.service`; all other subcommands route directly to `lerp-shell-ctl`). |
| `lerp config sections \| schema \| defaults \| diff \| get \| set \| patch \| patch-batch \| reset \| list \| export \| apply \| import \| ping \| open` | Declarative desktop configuration routed directly to `lerp-config-ctl` (`lerp-settingsd`). |
| `lerp theme dark \| light \| auto \| accent <#RRGGBB> \| pack ... \| list \| apply` | Switch appearance mode, accent color, color schemes, or drop-in theme packs. |
| `lerp wallpaper set \| pair \| appearance \| list \| refresh \| toggle` | Manage still, video, and light/dark wallpaper pairs via `lerp-shell-ctl wallpaper`. |
| `lerp plugins <args...>` (or `lerp plugin <args...>`) | Direct pass-through to `lerp-shell-ctl plugins "$@"`. |
| `lerp bar order \| reset-order \| tray \| tray-order \| tray-hide \| tray-show` | Inspect or reorder top-bar slots and system tray icons. |
| `lerp profile full \| lite` | Switch `bar.profile` via `lerp-shell-ctl config set` + `flush` and restart `lerp-shell`. |
| `lerp record [toggle \| start \| stop \| status]` | Control screen recording via `lerp-shell-ctl record`. |
| `lerp screenshot [region \| window \| screen]` / `lerp capture` | Run screenshot, OCR, pixel color picker, or QR scanner via `lerp-capture`. |
| `lerp settings [page \| --toggle]` | Open or toggle the standalone Lerp Settings app. |
| `lerp reload [--dry-run] [--full]` | Reload Hyprland (`hyprctl reload`), refresh titlebars, and cleanly restart `lerp-shell`. |
| `lerp doctor` | Read-only session health check (`lerp-shell-ctl status`, `lerp-shell.service`, `lerpkit-pool.service`, `hyprctl`, portals, and plugin error counts). |

---

## 8. AI Agent Quick-Start Recipes

When automating or debugging `lerp-shell` from an agent or script, always pass `--json` (or rely on automatic JSON when piped) and inspect schemas before mutating config:

```sh
# 1. Verify shell health and inspect active state
lerp-shell-ctl --json status

# 2. Check for plugin load errors or unhealthy plugins
lerp-shell-ctl --json plugins list | jq '[.[] | select(.unhealthy == true or (.error // "") != "")]'

# 3. Inspect valid keys and constraints before writing a setting
lerp-shell-ctl --json config schema bar
lerp-shell-ctl --json config diff bar

# 4. Apply a validated setting change and verify
lerp-shell-ctl --json config set bar.barHeight 32
lerp-shell-ctl --raw config get bar.barHeight

# 5. Inspect recent logs after a change or restart
lerp-shell-ctl logs -n 50
```

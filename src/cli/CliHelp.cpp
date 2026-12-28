#include "cli/CliCommon.hpp"

#include <QString>
#include <QStringList>

#include <cstdio>
#include <optional>

namespace lerp::shell::cli {

using namespace Qt::StringLiterals;

// Help text & topic reference

void printMainHelp() {
    const QString text = uR"(lerp-shell-ctl — Control and inspect lerp-shell from the terminal or scripts

USAGE
  lerp-shell-ctl [GLOBAL OPTIONS] <command> [args...]

GLOBAL OPTIONS
  -h, --help            Show this help message and exit
  -v, --version         Print version, Qt runtime, and Plugin ABI version
  -s, --socket <path>   Custom IPC socket path (default: $LERP_SHELL_SOCKET or
                        $XDG_RUNTIME_DIR/lerp-shell.sock)
  -t, --timeout <ms>    IPC connect/read timeout in ms (default: 3000, range: 100..60000)
      --json            Always emit compact JSON to stdout (agent/jq-friendly)
      --pretty          Pretty-print JSON responses with 2-space indentation
      --raw             Emit exact raw IPC payload with no formatting
      --                Stop parsing global options

INSPECTION & LIFECYCLE
  ping                  Verify lerp-shell IPC responsiveness (returns "pong")
  status                Show shell PID, uptime, memory, theme, screens, and plugins
  targets               List all registered IPC targets and descriptions
  metrics               Show render loop window/item counts and memory stats
  privacy               Inspect active microphone, camera, and screen-share state
  tray [list]           List active StatusNotifier tray items
  restart               Restart lerp-shell.service and wait until IPC is ready
  logs [-n N] [-f]      Show systemd journal logs for lerp-shell.service
  close                 Close all open overlays and popovers
  quit                  Gracefully exit lerp-shell

DESKTOP CONFIGURATION
  config sections       List all 14 desktop configuration sections
  config schema [sec]   Inspect keys, types, current values, defaults, and overrides
  config diff           Show only settings that differ from defaults
  config get <sec> <k>  Read a single configuration value
  config getSection <s> Read an entire section as JSON
  config set <s> <k> <v> Set a configuration value
  config patch <s> <js> Merge a JSON object into a section
  config reset <s> [k]  Reset a section or key back to defaults
  config flush          Reload/sync settings state
  settings [open] [pg]  Open Lerp Settings (optionally to a specific page)

APPEARANCE & MEDIA
  appearance [get|set]  Get or set color scheme (dark | light | auto)
  wallpaper [cmd]       Toggle wallpaper picker or set/refresh wallpaper
  preset list           List available desktop layout presets
  preset apply <id>     Apply a desktop layout preset live
  preset export <id>    Save the current live layout as a user preset
  layout get|set|reset  Inspect, replace, or reset ~/.config/lerp/shell-layout.json
  panel list|add|remove|set  Inspect or edit individual shell panels live
  screenshot [mode]     Launch capture (region | screen | window | color | ocr | qr)
  record [cmd]          Control screen recording (toggle | start | stop | status)
  gaming [mode]         Get or set gaming mode (get | on | off | toggle)
  osd <kind> <val> [m]  Trigger an on-screen display indicator

OVERLAYS & POPOVERS
  controlcenter | cc    Toggle/open/close Control Center or enter edit mode
  notifications | notif Toggle/open/close Notification Center, clear, or toggle DND
  spotlight [mode]      Toggle/open/close Spotlight (apps | clipboard | emoji)
  popover <kind|close>  Toggle bar popover (menu | calendar | volume | wifi | bluetooth)
  overview [cmd]        Toggle/open/close workspace overview
  switcher [cmd]        Step/commit/close window switcher (next | prev | commit | close)
  forcequit             Open Force Quit dialog
  confirm <action>      Open session confirmation (restart | shutdown | logout)

PLUGINS & DEV TOOLS
  plugins list          List all discovered plugins, states, kinds, and errors
  plugins status <id>   Inspect detailed state, revision, and errors of a plugin
  plugins enable <id>   Enable a plugin
  plugins disable <id>  Disable a plugin
  plugins reload        Rescan and hot-reload plugins
  plugins add <src>     Install from GitHub, URL, archive, or dir (prebuilt -> source)
  plugins update [id]   Update installed plugin(s) from their recorded source
  plugins remove <id>   Disable and uninstall a user plugin
  plugins inspect <so>  Offline ELF64 .note.lerp.abi compatibility validator
  plugins install <dir> Validate ABI and atomically install a built plugin
  plugins new <id> [d]  Scaffold a new C++23 LerpKit plugin + release workflow

SHELL COMPLETIONS & HELP
  completions <shell>   Print shell completion script (bash | zsh | fish)
  help [topic]          Show detailed help & examples for a command

EXAMPLES
  lerp-shell-ctl status
  lerp-shell-ctl --json plugins list | jq '.[] | select(.enabled) | .id'
  lerp-shell-ctl config diff
  lerp-shell-ctl config set bar darkMode true
  lerp-shell-ctl appearance set dark
  lerp-shell-ctl plugins new acme.clock
  lerp-shell-ctl plugins inspect ./acme.clock/build/libacme_clock.so
  lerp-shell-ctl restart
  lerp-shell-ctl logs -n 100 -f
  lerp-shell-ctl completions bash > ~/.local/share/bash-completion/completions/lerp-shell-ctl
)"_s;
    writeOut(stdout, text);
}

std::optional<QString> helpForTopic(const QString& rawTopic) {
    const QString t = rawTopic.trimmed().toLower();
    if (t == u"config") {
        return uR"(lerp-shell-ctl config — Inspect and modify Lerp desktop configuration

USAGE
  lerp-shell-ctl config sections
  lerp-shell-ctl config schema [section]
  lerp-shell-ctl config diff
  lerp-shell-ctl config get <section> <key>
  lerp-shell-ctl config getSection <section>
  lerp-shell-ctl config set <section> <key> <value>
  lerp-shell-ctl config patch <section> <json-object>
  lerp-shell-ctl config reset <section> [key]
  lerp-shell-ctl config flush

SECTIONS (14)
  appearance, glass, bar, dock, widgets, tokens, plugins, titlebars,
  input, power, notifications, spotlight, system, accessibility

EXAMPLES
  lerp-shell-ctl config sections
  lerp-shell-ctl config schema bar
  lerp-shell-ctl config diff
  lerp-shell-ctl config get appearance accent
  lerp-shell-ctl config set bar showSeconds true
  lerp-shell-ctl config patch dock '{"desktopIconSize":64,"magnificationEnabled":true}'
  lerp-shell-ctl --json config schema | jq 'keys'
)"_s;
    }
    if (t == u"plugins" || t == u"plugin") {
        return uR"(lerp-shell-ctl plugins — Manage native C++23 plugins and dev workflows

USAGE
  lerp-shell-ctl plugins list
  lerp-shell-ctl plugins status <id>
  lerp-shell-ctl plugins errors <id>
  lerp-shell-ctl plugins enable <id>
  lerp-shell-ctl plugins disable <id>
  lerp-shell-ctl plugins reload
  lerp-shell-ctl plugins reloadPlugin <id>
  lerp-shell-ctl plugins set <id> <key> <value>
  lerp-shell-ctl plugins placements
  lerp-shell-ctl plugins place <id> <section> [index]
  lerp-shell-ctl plugins widgets | panels | menus | commands | services | themes
  lerp-shell-ctl plugins openpanel|closepanel|openoverlay|closeoverlay|openmenu|closemenu <id> [payload]
  lerp-shell-ctl plugins run <pluginId> <commandId>
  lerp-shell-ctl plugins search <query>
  lerp-shell-ctl plugins controlTiles | toggleControlTile <id> | setControlTileValue <id> <val>
  lerp-shell-ctl plugins theme <id> | themeoff
  lerp-shell-ctl plugins call <id> <method> [arg]

LOCAL DEV & PACKAGE TOOLS (work offline even when lerp-shell is stopped)
  lerp-shell-ctl plugins add <src> [--from-source] [--ref <r>]
                                                 Install from GitHub (owner/repo), URL, archive, or dir
                                                 (tries prebuilt release .so first, falls back to CMake build)
  lerp-shell-ctl plugins update [id] [--from-source]
                                                 Re-fetch or rebuild tracked plugin(s)
  lerp-shell-ctl plugins remove <id>             Disable and remove an installed user plugin
  lerp-shell-ctl plugins inspect <path.so>       Validate ELF64 .note.lerp.abi compatibility
  lerp-shell-ctl plugins install <dir>           Validate ABI, atomically install, and reload
  lerp-shell-ctl plugins new <plugin-id> [dir]   Generate manifest, CMake, SDK plugin, and release CI

EXAMPLES
  lerp-shell-ctl plugins list
  lerp-shell-ctl plugins add owner/my-lerp-plugin
  lerp-shell-ctl plugins add ./my-plugin.tar.zst
  lerp-shell-ctl plugins update
  lerp-shell-ctl plugins new acme.clock
  lerp-shell-ctl plugins inspect ./acme.clock/build/libacme_clock.so
  lerp-shell-ctl plugins place acme.clock rightBegin 5
)"_s;
    }
    if (t == u"appearance") {
        return uR"(lerp-shell-ctl appearance — Query or change the desktop color scheme

USAGE
  lerp-shell-ctl appearance [get]
  lerp-shell-ctl appearance set <dark|light|auto>

EXAMPLES
  lerp-shell-ctl appearance
  lerp-shell-ctl appearance set dark
  lerp-shell-ctl appearance set light
  lerp-shell-ctl appearance set auto
)"_s;
    }
    if (t == u"status") {
        return uR"(lerp-shell-ctl status — Display live lerp-shell health and environment summary

USAGE
  lerp-shell-ctl status
  lerp-shell-ctl --json status

DESCRIPTION
  Reports shell PID, uptime, RSS/anonymous memory, appearance mode, accent color,
  attached screens, and loaded/enabled/unhealthy plugin counts.

EXAMPLES
  lerp-shell-ctl status
  lerp-shell-ctl --json status | jq '.plugins'
)"_s;
    }
    if (t == u"targets") {
        return uR"(lerp-shell-ctl targets — List all registered IPC targets

USAGE
  lerp-shell-ctl targets
  lerp-shell-ctl --json targets

EXAMPLES
  lerp-shell-ctl targets
  lerp-shell-ctl --json targets | jq '.'
)"_s;
    }
    if (t == u"controlcenter" || t == u"cc") {
        return uR"(lerp-shell-ctl controlcenter (alias: cc) — Control the Control Center overlay

USAGE
  lerp-shell-ctl cc [toggle|open|close]
  lerp-shell-ctl cc edit [on|off|toggle]

EXAMPLES
  lerp-shell-ctl cc
  lerp-shell-ctl cc open
  lerp-shell-ctl cc edit toggle
)"_s;
    }
    if (t == u"notifications" || t == u"notif") {
        return uR"(lerp-shell-ctl notifications (alias: notif) — Notification Center & Do Not Disturb

USAGE
  lerp-shell-ctl notif [toggle|open|close]
  lerp-shell-ctl notif clear
  lerp-shell-ctl notif dnd [on|off|toggle]

EXAMPLES
  lerp-shell-ctl notif toggle
  lerp-shell-ctl notif clear
  lerp-shell-ctl notif dnd on
)"_s;
    }
    if (t == u"spotlight") {
        return uR"(lerp-shell-ctl spotlight — Control Spotlight launcher & modes

USAGE
  lerp-shell-ctl spotlight [toggle|open|close|apps|clipboard|emoji]

EXAMPLES
  lerp-shell-ctl spotlight
  lerp-shell-ctl spotlight apps
  lerp-shell-ctl spotlight clipboard
  lerp-shell-ctl spotlight emoji
)"_s;
    }
    if (t == u"wallpaper") {
        return uR"(lerp-shell-ctl wallpaper — Control wallpaper picker and active wallpaper

USAGE
  lerp-shell-ctl wallpaper [toggle|open|close]
  lerp-shell-ctl wallpaper set <path>
  lerp-shell-ctl wallpaper setpair <light-path> <dark-path>
  lerp-shell-ctl wallpaper appearance <mode>
  lerp-shell-ctl wallpaper refresh

EXAMPLES
  lerp-shell-ctl wallpaper open
  lerp-shell-ctl wallpaper set ~/Pictures/wall.jpg
  lerp-shell-ctl wallpaper setpair ~/Pictures/day.jpg ~/Pictures/night.jpg
)"_s;
    }
    if (t == u"screenshot") {
        return uR"(lerp-shell-ctl screenshot — Capture screen regions, windows, colors, OCR, or QR

USAGE
  lerp-shell-ctl screenshot [region|screen|window|color|ocr|qr]

EXAMPLES
  lerp-shell-ctl screenshot region
  lerp-shell-ctl screenshot screen
  lerp-shell-ctl screenshot color
  lerp-shell-ctl screenshot ocr
)"_s;
    }
    if (t == u"record") {
        return uR"(lerp-shell-ctl record — Control screen recording

USAGE
  lerp-shell-ctl record [toggle|start|stop|status]

EXAMPLES
  lerp-shell-ctl record status
  lerp-shell-ctl record start
  lerp-shell-ctl record stop
)"_s;
    }
    if (t == u"osd") {
        return uR"(lerp-shell-ctl osd — Show an on-screen display indicator

USAGE
  lerp-shell-ctl osd <kind> <value> [muted]

ARGUMENTS
  kind    volume | mic | brightness | keyboard | capslock
  value   Normalized 0.0..1.0 level
  muted   Optional 0/1 or true/false

EXAMPLES
  lerp-shell-ctl osd volume 0.75 false
  lerp-shell-ctl osd brightness 0.5
  lerp-shell-ctl osd volume 0.0 true
)"_s;
    }
    if (t == u"popover") {
        return uR"(lerp-shell-ctl popover — Open or close top-bar popovers

USAGE
  lerp-shell-ctl popover <menu|calendar|volume|wifi|bluetooth|close>

SHORTCUTS
  lerp-shell-ctl menu | calendar | volume | wifi | bluetooth [close]

EXAMPLES
  lerp-shell-ctl popover wifi
  lerp-shell-ctl calendar
  lerp-shell-ctl popover close
)"_s;
    }
    if (t == u"restart") {
        return uR"(lerp-shell-ctl restart — Restart lerp-shell.service and wait for IPC ready

USAGE
  lerp-shell-ctl restart
  lerp-shell-ctl --json restart

DESCRIPTION
  Runs `systemctl --user restart lerp-shell.service` and polls the IPC socket
  with `ping` for up to 3 seconds (50 ms intervals) until `pong` arrives.
  Works locally even if lerp-shell is currently stopped.

EXAMPLES
  lerp-shell-ctl restart
  lerp-shell-ctl --json restart
)"_s;
    }
    if (t == u"logs") {
        return uR"(lerp-shell-ctl logs — View systemd journal logs for lerp-shell.service

USAGE
  lerp-shell-ctl logs [-n N | --lines N] [-f | --follow]

OPTIONS
  -n, --lines <N>   Number of recent lines to display (default: 40)
  -f, --follow      Stream live logs interactively

EXAMPLES
  lerp-shell-ctl logs
  lerp-shell-ctl logs -n 100
  lerp-shell-ctl logs -n 50 -f
)"_s;
    }
    if (t == u"preset" || t == u"layout" || t == u"panel") {
        return uR"(lerp-shell-ctl preset|layout|panel: Manage modular desktop layouts and panels live

USAGE
  lerp-shell-ctl preset list
  lerp-shell-ctl preset apply <id>
  lerp-shell-ctl preset export <id> [name]
  lerp-shell-ctl layout get | set <json> | reset
  lerp-shell-ctl panel list | add <json> | remove <id> | set <id> <key> <value> | set <id> <json>

EXAMPLES
  lerp-shell-ctl preset list
  lerp-shell-ctl panel set top-bar edge bottom
  lerp-shell-ctl panel set top-bar '{"floating":true,"thicknessPx":42}'
  lerp-shell-ctl preset export my-setup "My Setup"
  lerp-shell-ctl layout reset
)"_s;
    }
    if (t == u"completions") {
        return uR"(lerp-shell-ctl completions — Generate shell completion scripts

USAGE
  lerp-shell-ctl completions <bash|zsh|fish>

EXAMPLES
  lerp-shell-ctl completions bash > ~/.local/share/bash-completion/completions/lerp-shell-ctl
  lerp-shell-ctl completions zsh  > ~/.local/share/zsh/site-functions/_lerp-shell-ctl
  lerp-shell-ctl completions fish > ~/.config/fish/completions/lerp-shell-ctl.fish
)"_s;
    }
    return std::nullopt;
}

int handleHelp(const CliOptions& opts, const QStringList& args) {
    if (args.size() < 2) {
        printMainHelp();
        return 0;
    }
    if (const auto text = helpForTopic(args[1])) {
        writeOut(stdout, *text);
        return 0;
    }
    emitError(opts.outputMode,
              u"unknown help topic '%1'. Available topics: config, plugins, appearance, preset, layout, panel, status, targets, controlcenter, cc, notifications, notif, spotlight, wallpaper, screenshot, record, osd, popover, restart, logs, completions"_s
                  .arg(args[1]),
              true);
    return 2;
}

} // namespace lerp::shell::cli

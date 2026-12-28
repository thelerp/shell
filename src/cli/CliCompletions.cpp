#include "cli/CliCommon.hpp"

#include <QString>
#include <QStringList>

#include <cstdio>

namespace lerp::shell::cli {

using namespace Qt::StringLiterals;

// Shell completions (`completions <bash|zsh|fish>`)

namespace {

QString configSectionsSpaceSeparated() {
    QStringList list;
    list.reserve(static_cast<qsizetype>(kConfigSections.size()));
    for (const auto sec : kConfigSections) {
        list << QString(sec);
    }
    return list.join(u' ');
}

} // namespace

QString generateBashCompletions() {
    const QString sections = configSectionsSpaceSeparated();
    return uR"(# bash completion for lerp-shell-ctl
_lerp_shell_ctl() {
    local cur prev words cword
    COMPREPLY=()
    cur="${COMP_WORDS[COMP_CWORD]}"
    prev="${COMP_WORDS[COMP_CWORD-1]}"

    local global_flags="-h --help -v --version -s --socket -t --timeout --json --pretty --raw"
    local commands="ping status targets metrics privacy tray restart logs close quit config settings appearance wallpaper preset layout panel screenshot record gaming osd controlcenter cc notifications notif spotlight popover overview switcher menu calendar volume wifi bluetooth forcequit appchooser screenshare confirm plugins plugin completions help"
    local config_subs="sections schema diff get getSection set patch reset flush"
    local config_sections="%1"
    local plugin_subs="list settingsList status errors enable disable reload reloadPlugin set placements place widgets panels menus openpanel closepanel openoverlay closeoverlay openmenu closemenu call commands run searchProviders search activateSearch controlTiles toggleControlTile setControlTileValue services themes theme themeoff inspect install add update remove new"
    local help_topics="config plugins appearance preset layout panel status targets controlcenter cc notifications notif spotlight wallpaper screenshot record osd popover restart logs completions"

    if [[ "$prev" == "-s" || "$prev" == "--socket" ]]; then
        COMPREPLY=( $(compgen -f -- "$cur") )
        return 0
    fi
    if [[ "$prev" == "-t" || "$prev" == "--timeout" ]]; then
        COMPREPLY=( $(compgen -W "500 1000 3000 5000 10000" -- "$cur") )
        return 0
    fi

    # Find first positional command after global flags
    local cmd="" cmd_idx=0 i=1
    while (( i < COMP_CWORD )); do
        case "${COMP_WORDS[i]}" in
            -s|--socket|-t|--timeout) (( i += 2 )); continue ;;
            -h|--help|-v|--version|--json|--pretty|--raw) (( i += 1 )); continue ;;
            --) (( i += 1 )); break ;;
            -*) (( i += 1 )); continue ;;
            *) cmd="${COMP_WORDS[i]}"; cmd_idx=$i; break ;;
        esac
    done

    if [[ -z "$cmd" ]]; then
        if [[ "$cur" == -* ]]; then
            COMPREPLY=( $(compgen -W "$global_flags" -- "$cur") )
        else
            COMPREPLY=( $(compgen -W "$commands" -- "$cur") )
        fi
        return 0
    fi

    local sub_pos=$(( COMP_CWORD - cmd_idx ))
    local sub1="${COMP_WORDS[cmd_idx+1]:-}"

    case "$cmd" in
        config)
            if (( sub_pos == 1 )); then
                COMPREPLY=( $(compgen -W "$config_subs" -- "$cur") )
            elif (( sub_pos == 2 )); then
                case "$sub1" in
                    get|getSection|set|patch|reset|schema)
                        COMPREPLY=( $(compgen -W "$config_sections" -- "$cur") )
                        ;;
                esac
            fi
            ;;
        plugins|plugin)
            if (( sub_pos == 1 )); then
                COMPREPLY=( $(compgen -W "$plugin_subs" -- "$cur") )
            elif (( sub_pos == 2 )) && [[ "$sub1" == "inspect" ]]; then
                COMPREPLY=( $(compgen -f -X '!*.so' -- "$cur") )
            fi
            ;;
        appearance)
            if (( sub_pos == 1 )); then
                COMPREPLY=( $(compgen -W "get set" -- "$cur") )
            elif (( sub_pos == 2 )) && [[ "$sub1" == "set" ]]; then
                COMPREPLY=( $(compgen -W "dark light auto" -- "$cur") )
            fi
            ;;
        preset)
            if (( sub_pos == 1 )); then
                COMPREPLY=( $(compgen -W "list apply export" -- "$cur") )
            elif (( sub_pos == 2 )) && [[ "$sub1" == "apply" ]]; then
                COMPREPLY=( $(compgen -W "lerp" -- "$cur") )
            fi
            ;;
        layout)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "get set reset" -- "$cur") )
            ;;
        panel)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "list add remove set" -- "$cur") )
            ;;
        record)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "toggle start stop status" -- "$cur") )
            ;;
        screenshot)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "region screen window color ocr qr" -- "$cur") )
            ;;
        controlcenter|cc)
            if (( sub_pos == 1 )); then
                COMPREPLY=( $(compgen -W "toggle open close edit" -- "$cur") )
            elif (( sub_pos == 2 )) && [[ "$sub1" == "edit" ]]; then
                COMPREPLY=( $(compgen -W "on off toggle" -- "$cur") )
            fi
            ;;
        notifications|notif)
            if (( sub_pos == 1 )); then
                COMPREPLY=( $(compgen -W "toggle open close clear dnd" -- "$cur") )
            elif (( sub_pos == 2 )) && [[ "$sub1" == "dnd" ]]; then
                COMPREPLY=( $(compgen -W "on off toggle" -- "$cur") )
            fi
            ;;
        spotlight)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "toggle open close apps clipboard emoji" -- "$cur") )
            ;;
        wallpaper)
            if (( sub_pos == 1 )); then
                COMPREPLY=( $(compgen -W "toggle open close set setpair appearance refresh" -- "$cur") )
            elif (( sub_pos == 2 )) && [[ "$sub1" == "set" || "$sub1" == "setpair" ]]; then
                COMPREPLY=( $(compgen -f -- "$cur") )
            fi
            ;;
        popover)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "menu calendar volume wifi bluetooth close" -- "$cur") )
            ;;
        gaming)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "get on off toggle" -- "$cur") )
            ;;
        switcher)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "next prev commit close" -- "$cur") )
            ;;
        overview)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "toggle open close" -- "$cur") )
            ;;
        confirm)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "restart shutdown logout" -- "$cur") )
            ;;
        logs)
            COMPREPLY=( $(compgen -W "-n --lines -f --follow" -- "$cur") )
            ;;
        completions)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "bash zsh fish" -- "$cur") )
            ;;
        help)
            (( sub_pos == 1 )) && COMPREPLY=( $(compgen -W "$help_topics" -- "$cur") )
            ;;
    esac
}
complete -F _lerp_shell_ctl lerp-shell-ctl
)"_s.arg(sections);
}

QString generateZshCompletions() {
    const QString sections = configSectionsSpaceSeparated();
    return uR"(#compdef lerp-shell-ctl

_lerp_shell_ctl() {
    local -a global_opts commands config_subs config_sections plugin_subs help_topics
    global_opts=(
        '(-h --help)'{-h,--help}'[Show CLI help]'
        '(-v --version)'{-v,--version}'[Show version information]'
        '(-s --socket)'{-s,--socket}'[Custom IPC socket path]:socket path:_files'
        '(-t --timeout)'{-t,--timeout}'[Connect/read timeout in ms]:ms:(500 1000 3000 5000 10000)'
        '--json[Compact JSON output]'
        '--pretty[Pretty-printed 2-space JSON output]'
        '--raw[Raw unformatted IPC payload]'
    )

    commands=(
        'ping:Check if lerp-shell IPC is responsive'
        'status:Show shell status, memory, theme, screens, and plugins'
        'targets:List all registered IPC targets'
        'metrics:Show render loop and memory metrics'
        'privacy:Show active mic/cam/screen-share indicators'
        'tray:List StatusNotifier tray items'
        'restart:Restart lerp-shell.service and wait for IPC ready'
        'logs:Show lerp-shell systemd journal logs'
        'close:Close all open overlays and popovers'
        'quit:Gracefully quit lerp-shell'
        'config:Read, inspect, diff, and mutate desktop configuration'
        'settings:Open Lerp Settings app'
        'appearance:Get or set dark/light/auto color scheme'
        'preset:List, apply, or export desktop layout presets'
        'layout:Inspect, replace, or reset active shell layout'
        'panel:List, add, remove, or edit shell panels'
        'wallpaper:Control wallpaper picker or set wallpaper'
        'screenshot:Launch screenshot or capture tool'
        'record:Control screen recording'
        'gaming:Get or toggle gaming mode'
        'osd:Trigger an on-screen display indicator'
        'controlcenter:Control the Control Center overlay'
        'cc:Alias for controlcenter'
        'notifications:Control Notification Center and DND'
        'notif:Alias for notifications'
        'spotlight:Control Spotlight launcher'
        'popover:Open or close bar popovers'
        'overview:Toggle workspace overview'
        'switcher:Step or commit Alt-Tab window switcher'
        'menu:Toggle system menu popover'
        'calendar:Toggle calendar popover'
        'volume:Toggle volume popover'
        'wifi:Toggle Wi-Fi popover'
        'bluetooth:Toggle Bluetooth popover'
        'forcequit:Open Force Quit dialog'
        'appchooser:Open application chooser dialog'
        'screenshare:Open screen share dialog'
        'confirm:Open session confirmation dialog'
        'plugins:Manage native C++23 shell plugins and dev tools'
        'plugin:Alias for plugins'
        'completions:Print shell completion script (bash, zsh, fish)'
        'help:Show detailed help for a command'
    )

    config_subs=(sections schema diff get getSection set patch reset flush)
    config_sections=(%1)
    plugin_subs=(
        list settingsList status errors enable disable reload reloadPlugin set
        placements place widgets panels menus openpanel closepanel openoverlay
        closeoverlay openmenu closemenu call commands run searchProviders search
        activateSearch controlTiles toggleControlTile setControlTileValue
        services themes theme themeoff inspect install add update remove new
    )
    help_topics=(
        config plugins appearance preset layout panel status targets controlcenter cc notifications
        notif spotlight wallpaper screenshot record osd popover restart logs completions
    )

    _arguments -C \
        $global_opts \
        '1:command:->cmd' \
        '*::arg:->args'

    case "$state" in
        cmd)
            _describe -t commands 'lerp-shell-ctl command' commands
            ;;
        args)
            case "$words[1]" in
                config)
                    if (( CURRENT == 2 )); then
                        compadd -- $config_subs
                    elif (( CURRENT == 3 )); then
                        case "$words[2]" in
                            get|getSection|set|patch|reset|schema) compadd -- $config_sections ;;
                        esac
                    fi
                    ;;
                plugins|plugin)
                    if (( CURRENT == 2 )); then
                        compadd -- $plugin_subs
                    elif (( CURRENT == 3 )) && [[ "$words[2]" == "inspect" ]]; then
                        _files -g '*.so'
                    fi
                    ;;
                appearance)
                    if (( CURRENT == 2 )); then
                        compadd -- get set
                    elif (( CURRENT == 3 )) && [[ "$words[2]" == "set" ]]; then
                        compadd -- dark light auto
                    fi
                    ;;
                preset)
                    if (( CURRENT == 2 )); then
                        compadd -- list apply export
                    elif (( CURRENT == 3 )) && [[ "$words[2]" == "apply" ]]; then
                        compadd -- lerp
                    fi
                    ;;
                layout)
                    (( CURRENT == 2 )) && compadd -- get set reset
                    ;;
                panel)
                    (( CURRENT == 2 )) && compadd -- list add remove set
                    ;;
                record)
                    (( CURRENT == 2 )) && compadd -- toggle start stop status
                    ;;
                screenshot)
                    (( CURRENT == 2 )) && compadd -- region screen window color ocr qr
                    ;;
                controlcenter|cc)
                    if (( CURRENT == 2 )); then
                        compadd -- toggle open close edit
                    elif (( CURRENT == 3 )) && [[ "$words[2]" == "edit" ]]; then
                        compadd -- on off toggle
                    fi
                    ;;
                notifications|notif)
                    if (( CURRENT == 2 )); then
                        compadd -- toggle open close clear dnd
                    elif (( CURRENT == 3 )) && [[ "$words[2]" == "dnd" ]]; then
                        compadd -- on off toggle
                    fi
                    ;;
                spotlight)
                    (( CURRENT == 2 )) && compadd -- toggle open close apps clipboard emoji
                    ;;
                wallpaper)
                    if (( CURRENT == 2 )); then
                        compadd -- toggle open close set setpair appearance refresh
                    elif (( CURRENT == 3 )) && [[ "$words[2]" == (set|setpair) ]]; then
                        _files
                    fi
                    ;;
                popover)
                    (( CURRENT == 2 )) && compadd -- menu calendar volume wifi bluetooth close
                    ;;
                gaming)
                    (( CURRENT == 2 )) && compadd -- get on off toggle
                    ;;
                switcher)
                    (( CURRENT == 2 )) && compadd -- next prev commit close
                    ;;
                overview)
                    (( CURRENT == 2 )) && compadd -- toggle open close
                    ;;
                confirm)
                    (( CURRENT == 2 )) && compadd -- restart shutdown logout
                    ;;
                logs)
                    _arguments '-n+[Number of lines]:lines:(20 40 100 200)' '--lines=[Number of lines]:lines:(20 40 100 200)' '(-f --follow)'{-f,--follow}'[Follow live logs]'
                    ;;
                completions)
                    (( CURRENT == 2 )) && compadd -- bash zsh fish
                    ;;
                help)
                    (( CURRENT == 2 )) && compadd -- $help_topics
                    ;;
            esac
            ;;
    esac
}

compdef _lerp_shell_ctl lerp-shell-ctl
)"_s.arg(sections);
}

QString generateFishCompletions() {
    const QString sections = configSectionsSpaceSeparated();
    return uR"(# fish completion for lerp-shell-ctl
complete -c lerp-shell-ctl -f

set -l __lerp_cmds ping status targets metrics privacy tray restart logs close quit config settings appearance preset layout panel wallpaper screenshot record gaming osd controlcenter cc notifications notif spotlight popover overview switcher menu calendar volume wifi bluetooth forcequit appchooser screenshare confirm plugins plugin completions help
set -l __lerp_sections %1
set -l __lerp_help_topics config plugins appearance preset layout panel status targets controlcenter cc notifications notif spotlight wallpaper screenshot record osd popover restart logs completions

# Global flags
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -s h -l help -d "Show CLI help"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -s v -l version -d "Show version"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -s s -l socket -r -F -d "Custom IPC socket path"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -s t -l timeout -r -a "500 1000 3000 5000 10000" -d "Timeout in ms"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -l json -d "Compact JSON output"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -l pretty -d "Pretty 2-space JSON output"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -l raw -d "Raw IPC payload"

# Top-level commands
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a ping -d "Ping lerp-shell IPC"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a status -d "Show shell status summary"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a targets -d "List IPC targets"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a metrics -d "Render loop and memory metrics"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a privacy -d "Privacy indicators"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a tray -d "List tray items"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a restart -d "Restart lerp-shell.service"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a logs -d "Show journald logs"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a close -d "Close all overlays"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a quit -d "Quit lerp-shell"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a config -d "Inspect and edit config"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a settings -d "Open Lerp Settings"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a appearance -d "Get or set appearance"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a preset -d "Manage desktop layout presets"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a layout -d "Inspect or edit shell layout"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a panel -d "Configure shell panels live"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a wallpaper -d "Control wallpaper"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a screenshot -d "Launch screenshot capture"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a record -d "Control screen recording"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a gaming -d "Control gaming mode"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a osd -d "Show OSD indicator"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a "controlcenter cc" -d "Control Center overlay"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a "notifications notif" -d "Notification Center & DND"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a spotlight -d "Spotlight launcher"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a popover -d "Bar popovers"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a overview -d "Workspace overview"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a switcher -d "Window switcher"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a "menu calendar volume wifi bluetooth" -d "Toggle bar popover"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a "forcequit appchooser screenshare confirm" -d "System dialogs"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a "plugins plugin" -d "Manage plugins & dev tools"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a completions -d "Print shell completions"
complete -c lerp-shell-ctl -n "not __fish_seen_subcommand_from $__lerp_cmds" -a help -d "Detailed command help"

# config
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from config; and not __fish_seen_subcommand_from sections schema diff get getSection set patch reset flush" -a "sections schema diff get getSection set patch reset flush"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from config; and __fish_seen_subcommand_from get getSection set patch reset schema" -a "$__lerp_sections"

# plugins
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from plugins plugin; and not __fish_seen_subcommand_from list settingsList status errors enable disable reload reloadPlugin set placements place widgets panels menus openpanel closepanel openoverlay closeoverlay openmenu closemenu call commands run searchProviders search activateSearch controlTiles toggleControlTile setControlTileValue services themes theme themeoff inspect install add update remove new" -a "list settingsList status errors enable disable reload reloadPlugin set placements place widgets panels menus openpanel closepanel openoverlay closeoverlay openmenu closemenu call commands run searchProviders search activateSearch controlTiles toggleControlTile setControlTileValue services themes theme themeoff inspect install add update remove new"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from plugins plugin; and __fish_seen_subcommand_from inspect" -F

# appearance / media / overlays / local
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from appearance; and not __fish_seen_subcommand_from get set" -a "get set"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from appearance; and __fish_seen_subcommand_from set" -a "dark light auto"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from preset; and not __fish_seen_subcommand_from list apply export" -a "list apply export"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from preset; and __fish_seen_subcommand_from apply" -a "lerp"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from layout; and not __fish_seen_subcommand_from get set reset" -a "get set reset"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from panel; and not __fish_seen_subcommand_from list add remove set" -a "list add remove set"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from record" -a "toggle start stop status"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from screenshot" -a "region screen window color ocr qr"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from controlcenter cc; and not __fish_seen_subcommand_from toggle open close edit" -a "toggle open close edit"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from controlcenter cc; and __fish_seen_subcommand_from edit" -a "on off toggle"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from notifications notif; and not __fish_seen_subcommand_from toggle open close clear dnd" -a "toggle open close clear dnd"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from notifications notif; and __fish_seen_subcommand_from dnd" -a "on off toggle"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from spotlight" -a "toggle open close apps clipboard emoji"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from wallpaper; and not __fish_seen_subcommand_from toggle open close set setpair appearance refresh" -a "toggle open close set setpair appearance refresh"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from wallpaper; and __fish_seen_subcommand_from set setpair" -F
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from popover" -a "menu calendar volume wifi bluetooth close"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from gaming" -a "get on off toggle"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from switcher" -a "next prev commit close"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from overview" -a "toggle open close"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from confirm" -a "restart shutdown logout"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from logs" -s n -l lines -r -d "Number of lines"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from logs" -s f -l follow -d "Follow live logs"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from completions" -a "bash zsh fish"
complete -c lerp-shell-ctl -n "__fish_seen_subcommand_from help" -a "$__lerp_help_topics"
)"_s.arg(sections);
}

int handleCompletions(const CliOptions& opts, const QStringList& args) {
    if (args.size() < 2) {
        emitError(opts.outputMode, u"usage: lerp-shell-ctl completions <bash|zsh|fish>"_s, true);
        return 2;
    }
    const QString shell = args[1].trimmed().toLower();
    if (shell == u"bash") {
        writeOut(stdout, generateBashCompletions());
        return 0;
    }
    if (shell == u"zsh") {
        writeOut(stdout, generateZshCompletions());
        return 0;
    }
    if (shell == u"fish") {
        writeOut(stdout, generateFishCompletions());
        return 0;
    }
    emitError(opts.outputMode, u"unsupported shell '%1' (expected bash, zsh, or fish)"_s.arg(shell), true);
    return 2;
}

} // namespace lerp::shell::cli

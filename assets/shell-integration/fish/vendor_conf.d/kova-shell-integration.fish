# kova-shell-integration v1 (fish)
# Auto-loaded via XDG_DATA_DIRS vendor_conf.d without modifying user ~/.config/fish/config.fish.

if not status is-interactive
    exit 0
end

if test "$KOVA_SHELL_INTEGRATION" = "0"
    exit 0
end

if set -q __kova_shell_integration_loaded
    exit 0
end
set -g __kova_shell_integration_loaded 1
set -g __kova_cmd_running 0

function __kova_fish_urlencode --argument-names s
    if type -q string
        string escape --style=url -- "$s" | string replace -a '%2F' '/'
    else
        printf '%s' "$s"
    end
end

function __kova_fish_preexec --on-event fish_preexec
    set -g __kova_cmd_running 1
    set -l cmd (string replace -a \n ' ' -- "$argv[1]")
    printf '\033]633;E;%s\007\033]133;C\007' "$cmd"
end

function __kova_fish_postexec --on-event fish_postexec
    set -l ec $status
    if test "$__kova_cmd_running" = "1"
        printf '\033]133;D;%d\007' "$ec"
        set -g __kova_cmd_running 0
    end
end

function __kova_fish_prompt --on-event fish_prompt
    set -l host (hostname)
    set -l enc_pwd (__kova_fish_urlencode "$PWD")
    printf '\033]7;file://%s%s\007\033]133;A\007' "$host" "$enc_pwd"
end

if functions -q fish_prompt; and not functions -q __kova_orig_fish_prompt
    functions -c fish_prompt __kova_orig_fish_prompt
    function fish_prompt
        __kova_orig_fish_prompt
        printf '\033]133;B\007'
    end
end

# kova-shell-integration v1 (bash)
# Zero-config Bash shell integration preserving user ~/.bashrc, PROMPT_COMMAND & PS1.
# Emits OSC 7 (CWD), OSC 133;A/B/C/D;<exit> (command boundaries) & OSC 633;E;<cmd>.

if [[ "${KOVA_SHELL_INTEGRATION:-1}" == "0" ]]; then
    if [[ -f /etc/bash.bashrc ]]; then source /etc/bash.bashrc; fi
    if [[ -f "${HOME}/.bashrc" ]]; then source "${HOME}/.bashrc"; fi
    return 0 2>/dev/null || exit 0
fi

# Source standard user rc files first when launched via --rcfile.
if [[ -z "${__KOVA_BASH_RC_SOURCED:-}" ]]; then
    __KOVA_BASH_RC_SOURCED=1
    if [[ -f /etc/bash.bashrc ]]; then source /etc/bash.bashrc; fi
    if [[ -f "${HOME}/.bashrc" ]]; then source "${HOME}/.bashrc"; fi
fi

if [[ -n "${__KOVA_SHELL_INTEGRATION_LOADED:-}" ]]; then
    return 0 2>/dev/null || exit 0
fi
__KOVA_SHELL_INTEGRATION_LOADED=1
__KOVA_CMD_RUNNING=0
__KOVA_IN_PROMPT=1

__kova_urlencode() {
    local s="$1" out="" i ch hex
    local LC_ALL=C
    for (( i = 0; i < ${#s}; i++ )); do
        ch="${s:i:1}"
        case "$ch" in
            [a-zA-Z0-9.~/_:-]) out+="$ch" ;;
            *) printf -v hex '%%%02X' "'$ch"; out+="$hex" ;;
        esac
    done
    printf '%s' "$out"
}

__kova_preexec() {
    if [[ "${__KOVA_IN_PROMPT}" == "1" ]]; then
        return
    fi
    if [[ "${__KOVA_CMD_RUNNING}" == "1" ]]; then
        return
    fi
    local cmd="${BASH_COMMAND:-}"
    case "$cmd" in
        __kova_precmd*|"") return ;;
    esac
    __KOVA_CMD_RUNNING=1
    local clean="${cmd//$'\n'/ }"
    printf '\033]633;E;%s\007\033]133;C\007' "$clean"
}

__kova_precmd() {
    local ec="$?"
    __KOVA_IN_PROMPT=1
    if [[ "${__KOVA_CMD_RUNNING}" == "1" ]]; then
        printf '\033]133;D;%d\007' "$ec"
        __KOVA_CMD_RUNNING=0
    fi
    local host="${HOSTNAME:-localhost}"
    local enc_pwd
    enc_pwd="$(__kova_urlencode "${PWD:-/}")"
    printf '\033]7;file://%s%s\007\033]133;A\007' "$host" "$enc_pwd"
    if [[ "${PS1:-}" != *$'\033]133;B\007'* ]]; then
        PS1="${PS1}\[\033]133;B\007\]"
    fi
    __KOVA_IN_PROMPT=0
}

if [[ -n "${PROMPT_COMMAND:-}" ]]; then
    if [[ "${PROMPT_COMMAND}" != *"__kova_precmd"* ]]; then
        PROMPT_COMMAND="__kova_precmd;${PROMPT_COMMAND}"
    fi
else
    PROMPT_COMMAND="__kova_precmd"
fi

trap '__kova_preexec' DEBUG

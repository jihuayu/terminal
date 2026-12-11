# kova-shell-integration v1 (zsh .zshrc proxy)
# Restores user ZDOTDIR cleanly, sources user's .zshrc, then installs precmd/preexec OSC 7/133 hooks.

if [[ -n "${KOVA_ORIGINAL_ZDOTDIR:-}" ]]; then
    _kova_user_zdotdir="${KOVA_ORIGINAL_ZDOTDIR}"
    export ZDOTDIR="${KOVA_ORIGINAL_ZDOTDIR}"
else
    _kova_user_zdotdir="${HOME}"
    unset ZDOTDIR
fi
unset KOVA_ORIGINAL_ZDOTDIR

if [[ -r "${_kova_user_zdotdir}/.zshrc" ]]; then
    source "${_kova_user_zdotdir}/.zshrc"
fi
unset _kova_user_zdotdir

if [[ "${KOVA_SHELL_INTEGRATION:-1}" == "0" ]]; then
    return 0
fi

if [[ -n "${__KOVA_SHELL_INTEGRATION_LOADED:-}" ]]; then
    return 0
fi
typeset -g __KOVA_SHELL_INTEGRATION_LOADED=1
typeset -g __KOVA_CMD_RUNNING=0

autoload -Uz add-zsh-hook 2>/dev/null || true

__kova_zsh_urlencode() {
    emulate -L zsh
    setopt extendedglob
    local s="$1" out="" i ch
    for (( i = 1; i <= ${#s}; i++ )); do
        ch="${s[i]}"
        if [[ "$ch" == [a-zA-Z0-9.~/_:-] ]]; then
            out+="$ch"
        else
            out+="%${(l:2::0:)$(([##16]#ch))}"
        fi
    done
    print -rn -- "$out"
}

__kova_zsh_precmd() {
    local ec="$?"
    if (( __KOVA_CMD_RUNNING )); then
        print -Pn "\e]133;D;${ec}\a"
        __KOVA_CMD_RUNNING=0
    fi
    local enc_pwd
    enc_pwd="$(__kova_zsh_urlencode "${PWD:-/}")"
    print -rn -- $'\e]7;file://'"${HOST:-localhost}${enc_pwd}"$'\a\e]133;A\a'
    if [[ "${PROMPT:-}" != *$'\e]133;B\a'* ]]; then
        PROMPT="${PROMPT}%{"$'\e]133;B\a'"%}"
    fi
}

__kova_zsh_preexec() {
    __KOVA_CMD_RUNNING=1
    local cmd="${1//$'\n'/ }"
    print -rn -- $'\e]633;E;'"${cmd}"$'\a\e]133;C\a'
}

if typeset -f add-zsh-hook >/dev/null 2>&1; then
    add-zsh-hook precmd __kova_zsh_precmd
    add-zsh-hook preexec __kova_zsh_preexec
else
    precmd_functions+=(__kova_zsh_precmd)
    preexec_functions+=(__kova_zsh_preexec)
fi

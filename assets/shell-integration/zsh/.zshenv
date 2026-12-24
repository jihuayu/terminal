# kova-shell-integration v1 (zsh .zshenv proxy)
# Transparently sources the user's real .zshenv while keeping ZDOTDIR active until .zshrc loads.

if [[ -n "${KOVA_ORIGINAL_ZDOTDIR:-}" ]]; then
    _kova_user_zdotdir="${KOVA_ORIGINAL_ZDOTDIR}"
else
    _kova_user_zdotdir="${HOME}"
fi

# Never allow zsh to default HISTFILE into the shell-integration asset directory.
if [[ -z "${HISTFILE:-}" ]]; then
    HISTFILE="${_kova_user_zdotdir}/.zsh_history"
fi

if [[ -r "${_kova_user_zdotdir}/.zshenv" ]]; then
    source "${_kova_user_zdotdir}/.zshenv"
fi

# kova-shell-integration v1 (zsh .zshenv proxy)
# Transparently sources the user's real .zshenv while keeping ZDOTDIR active until .zshrc loads.

if [[ -n "${KOVA_ORIGINAL_ZDOTDIR:-}" ]]; then
    _kova_user_zdotdir="${KOVA_ORIGINAL_ZDOTDIR}"
else
    _kova_user_zdotdir="${HOME}"
fi

if [[ -r "${_kova_user_zdotdir}/.zshenv" ]]; then
    source "${_kova_user_zdotdir}/.zshenv"
fi

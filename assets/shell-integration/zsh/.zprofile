# kova-shell-integration v1 (zsh .zprofile proxy)
if [[ -n "${KOVA_ORIGINAL_ZDOTDIR:-}" ]]; then
    _kova_user_zdotdir="${KOVA_ORIGINAL_ZDOTDIR}"
else
    _kova_user_zdotdir="${HOME}"
fi

if [[ -r "${_kova_user_zdotdir}/.zprofile" ]]; then
    source "${_kova_user_zdotdir}/.zprofile"
fi

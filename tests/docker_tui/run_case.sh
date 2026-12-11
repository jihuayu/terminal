#!/usr/bin/env bash
set -euo pipefail

# Manual-Only Linux TUI Visual Showcase entrypoint inside kova-tui-lab:latest.
# Each case renders a clean full-screen frame and holds long enough for
# `kova-terminal --headless --screenshot` to capture it reliably.

LAB_DIR="/opt/kova-tui-lab"
CASE_NAME="${1:-markdown_glow}"
PRIMARY_HOLD_SECS="${KOVA_TUI_PRIMARY_HOLD_SECS:-1.2}"
ALT_HOLD_SECS="${KOVA_TUI_ALT_HOLD_SECS:-3.0}"

ALL_CASES=(
    "markdown_glow"
    "code_bat"
    "image_chafa_kitty"
    "dashboard_btop"
    "multipane_tmux"
    "editor_neovim"
    "process_htop"
)

if [[ "${CASE_NAME}" == "--list" ]]; then
    printf '%s\n' "${ALL_CASES[@]}"
    exit 0
fi

# Run a full-screen alternate-screen TUI as a child process (never PID 1), let it
# paint cleanly for ALT_HOLD_SECS, then SIGKILL it so it does NOT emit rmcup
# (\x1b[?1049l) on teardown — preserving the rendered TUI frame for final capture.
run_alt_screen_capture() {
    local hold="$1"
    shift
    "$@" &
    local child_pid=$!
    (
        sleep "${hold}"
        kill -9 "${child_pid}" 2>/dev/null || true
    ) &
    local killer_pid=$!
    wait "${child_pid}" 2>/dev/null || true
    kill "${killer_pid}" 2>/dev/null || true
    wait "${killer_pid}" 2>/dev/null || true
}

print_banner() {
    local title="$1"
    local subtitle="$2"
    printf '\033[2J\033[H'
    printf '\033[1;38;2;97;175;239m╭──────────────────────────────────────────────────────────────────────────────╮\033[0m\n'
    printf '\033[1;38;2;97;175;239m│\033[0m \033[1;38;2;229;192;123m%-36s\033[0m \033[38;2;152;195;121m%-39s\033[0m \033[1;38;2;97;175;239m│\033[0m\n' "${title}" "${subtitle}"
    printf '\033[1;38;2;97;175;239m╰──────────────────────────────────────────────────────────────────────────────╯\033[0m\n\n'
}

case "${CASE_NAME}" in
    markdown_glow)
        cols="$(tput cols 2>/dev/null || echo 100)"
        if [[ "${cols}" -gt 108 ]]; then
            cols=108
        fi
        printf '\033[2J\033[H'
        if command -v glow >/dev/null 2>&1; then
            CLICOLOR_FORCE=1 glow --style dark --width "${cols}" "${LAB_DIR}/sample.md"
        else
            print_banner "Markdown Fallback (bat)" "glow unavailable on arch; using bat"
            bat --color=always --paging=never --style=plain --language=markdown "${LAB_DIR}/sample.md"
        fi
        sleep "${PRIMARY_HOLD_SECS}"
        ;;

    code_bat)
        print_banner "Syntax Highlighting (bat)" "Pure-Kova source + TrueColor + line numbers"
        bat --color=always --paging=never --style=full --theme=TwoDark --language=rust "${LAB_DIR}/sample.kova"
        sleep "${PRIMARY_HOLD_SECS}"
        ;;

    image_chafa_kitty)
        print_banner "Inline Image Showcase (chafa)" "TrueColor Symbols + Kitty Graphics Protocol"
        printf '\033[1;38;2;198;120;221m[1] TrueColor Unicode Symbols (portable across POSIX PTY & Windows ConPTY):\033[0m\n'
        chafa --format=symbols --symbols=block+half+quad --color-space=din99d --colors=full \
            --size=34x14 "${LAB_DIR}/kova-terminal-256.png"
        printf '\n\033[1;38;2;152;195;121m[2] Kitty Graphics Protocol (APC G, rendered natively on POSIX PTY / OpenConsole):\033[0m\n'
        chafa --format=kitty --animate=off --size=30x12 "${LAB_DIR}/kova-terminal-256.png" || true
        printf '\n\033[38;2;171;178;191mImage: %s (256x256 RGBA PNG)  |  TERM=%s  COLORTERM=%s\033[0m\n' \
            "${LAB_DIR}/kova-terminal-256.png" "${TERM:-unknown}" "${COLORTERM:-unknown}"
        sleep "${PRIMARY_HOLD_SECS}"
        ;;

    dashboard_btop)
        run_alt_screen_capture "${ALT_HOLD_SECS}" btop --utf-force
        ;;

    multipane_tmux)
        TMUX_SOCK="kova-lab-$$"
        tmux -L "${TMUX_SOCK}" new-session -d -s lab -n showcase \
            "bat --color=always --paging=never --style=numbers,header --language=rust ${LAB_DIR}/sample.kova; echo; echo '--- Active Pane: Pure-Kova Source ---'; sleep 20"
        tmux -L "${TMUX_SOCK}" split-window -h -t lab:0 \
            "htop"
        tmux -L "${TMUX_SOCK}" split-window -v -t lab:0.0 \
            "printf '\033[1;38;2;97;175;239mKova Terminal + tmux Multi-Pane Lab\033[0m\n'; uname -srm; echo \"TERM=\${TERM} COLORTERM=\${COLORTERM}\"; printf '\033[4:3;58;2;255;85;85mUndercurl Error\033[0m  \033[4:3;58;2;241;250;140mUndercurl Warn\033[0m  中文 · 🚀 ✨ 👨‍👩‍👧‍👦\n'; sleep 20"
        tmux -L "${TMUX_SOCK}" select-pane -t lab:0.0
        run_alt_screen_capture "${ALT_HOLD_SECS}" tmux -L "${TMUX_SOCK}" attach-session -t lab
        tmux -L "${TMUX_SOCK}" kill-server 2>/dev/null || true
        ;;

    editor_neovim)
        run_alt_screen_capture "${ALT_HOLD_SECS}" nvim -u /root/.config/nvim/init.lua +"normal! 19G" "${LAB_DIR}/sample.kova"
        ;;

    process_htop)
        run_alt_screen_capture "${ALT_HOLD_SECS}" htop
        ;;

    *)
        echo "ERROR: unknown docker TUI case '${CASE_NAME}'" >&2
        echo "Available cases: ${ALL_CASES[*]}" >&2
        exit 2
        ;;
esac

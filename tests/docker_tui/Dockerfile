# Manual-Only Linux TUI Visual Showcase Lab for Kova Terminal
# Build from the repository root:
#   docker build -t kova-tui-lab:latest -f tests/docker_tui/Dockerfile .

FROM debian:bookworm-slim

ARG GLOW_VERSION=2.1.0

ENV DEBIAN_FRONTEND=noninteractive \
    LANG=en_US.UTF-8 \
    LC_ALL=en_US.UTF-8 \
    TERM=xterm-256color \
    COLORTERM=truecolor

RUN apt-get update && apt-get install -y --no-install-recommends \
        bat \
        btop \
        ca-certificates \
        chafa \
        curl \
        file \
        git \
        htop \
        less \
        locales \
        ncurses-bin \
        neovim \
        procps \
        tmux \
    && sed -i '/en_US.UTF-8/s/^# //g' /etc/locale.gen \
    && locale-gen \
    && if [ -x /usr/bin/batcat ] && [ ! -e /usr/local/bin/bat ]; then \
           ln -s /usr/bin/batcat /usr/local/bin/bat; \
       fi \
    && rm -rf /var/lib/apt/lists/*

# Best-effort install of Charmbracelet `glow` for rich ANSI Markdown rendering.
# If the binary is unavailable for the target arch or offline, run_case.sh falls
# back gracefully to `bat --language=markdown`.
RUN set -eux; \
    arch="$(dpkg --print-architecture)"; \
    case "${arch}" in \
        amd64) glow_arch="x86_64" ;; \
        arm64) glow_arch="arm64" ;; \
        *) glow_arch="" ;; \
    esac; \
    if [ -n "${glow_arch}" ]; then \
        url="https://github.com/charmbracelet/glow/releases/download/v${GLOW_VERSION}/glow_${GLOW_VERSION}_Linux_${glow_arch}.tar.gz"; \
        if curl -fsSL --connect-timeout 15 --max-time 60 "${url}" -o /tmp/glow.tar.gz; then \
            mkdir -p /tmp/glow-extract; \
            tar -xzf /tmp/glow.tar.gz -C /tmp/glow-extract; \
            glow_bin="$(find /tmp/glow-extract -type f -name glow | head -n 1)"; \
            if [ -n "${glow_bin}" ]; then \
                install -m 0755 "${glow_bin}" /usr/local/bin/glow; \
            fi; \
            rm -rf /tmp/glow.tar.gz /tmp/glow-extract; \
        else \
            echo "NOTE: glow download skipped; markdown_glow will use bat fallback." >&2; \
        fi; \
    fi

# Install Kova Terminal's extended terminfo (TrueColor, Undercurl Smulx/Setulc, DEC 2026 Sync, OSC 8/52).
COPY packaging/terminfo/kova-terminal.terminfo /tmp/kova-terminal.terminfo
RUN tic -x /tmp/kova-terminal.terminfo && rm -f /tmp/kova-terminal.terminfo

# Copy showcase fixtures & launcher into /opt/kova-tui-lab.
WORKDIR /opt/kova-tui-lab
COPY packaging/icons/kova-terminal-256.png /opt/kova-tui-lab/kova-terminal-256.png
COPY tests/docker_tui/sample.md /opt/kova-tui-lab/sample.md
COPY tests/docker_tui/sample.kova /opt/kova-tui-lab/sample.kova
COPY tests/docker_tui/run_case.sh /opt/kova-tui-lab/run_case.sh
RUN chmod 0755 /opt/kova-tui-lab/run_case.sh

# Pre-configure deterministic, high-contrast TrueColor TUI settings for clean visual captures.
RUN mkdir -p /root/.config/nvim /root/.config/btop /root/.config/htop && \
    cat <<'EOF' > /root/.config/nvim/init.lua
vim.opt.termguicolors = true
vim.opt.number = true
vim.opt.relativenumber = false
vim.opt.cursorline = true
vim.opt.signcolumn = "yes"
vim.opt.laststatus = 2
vim.opt.showmode = true
vim.cmd("syntax enable")
pcall(vim.cmd, "colorscheme habamax")

-- Highlight an LSP-style undercurl diagnostic so Smulx/Setulc rendering is immediately visible.
vim.api.nvim_set_hl(0, "KovaDemoUndercurlErr", { undercurl = true, sp = "#ff5555", fg = "#ff79c6", bold = true })
vim.api.nvim_set_hl(0, "KovaDemoUndercurlWarn", { undercurl = true, sp = "#f1fa8c", fg = "#f1fa8c" })
vim.api.nvim_create_autocmd("BufReadPost", {
    pattern = "*.kova",
    callback = function(ev)
        local ns = vim.api.nvim_create_namespace("kova_demo_diag")
        pcall(vim.api.nvim_buf_set_extmark, ev.buf, ns, 18, 4, {
            end_col = 42,
            hl_group = "KovaDemoUndercurlErr",
            virt_text = { { "  [LSP] demo red undercurl (SGR 4:3 + 58:2)", "KovaDemoUndercurlErr" } },
            virt_text_pos = "eol",
        })
        pcall(vim.api.nvim_buf_set_extmark, ev.buf, ns, 24, 4, {
            end_col = 38,
            hl_group = "KovaDemoUndercurlWarn",
            virt_text = { { "  [LSP] demo yellow undercurl warning", "KovaDemoUndercurlWarn" } },
            virt_text_pos = "eol",
        })
    end,
})
EOF

RUN cat <<'EOF' > /root/.config/btop/btop.conf
color_theme = "Default"
theme_background = True
truecolor = True
force_tty = False
rounded_corners = True
graph_symbol = "braille"
shown_boxes = "cpu mem net proc"
update_ms = 500
proc_sorting = "cpu lazy"
vim_keys = True
EOF

RUN cat <<'EOF' > /root/.tmux.conf
set -g default-terminal "tmux-256color"
set -ga terminal-overrides ",xterm-256color:Tc,kova-terminal:Tc"
set -g status on
set -g status-style "bg=#1e222a,fg=#abb2bf"
set -g status-left "#[bg=#61afef,fg=#1e222a,bold] KOVA-TUI-LAB #[bg=#1e222a,fg=#61afef] "
set -g status-right "#[fg=#98c379]UTF-8 #[fg=#5c6370]| #[fg=#e5c07b]TrueColor #[fg=#5c6370]| #[fg=#c678dd]%H:%M "
set -g pane-border-style "fg=#3e4451"
set -g pane-active-border-style "fg=#61afef"
EOF

ENTRYPOINT ["/opt/kova-tui-lab/run_case.sh"]
CMD ["markdown_glow"]

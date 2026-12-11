# Manual Docker Linux TUI Visual Showcase Suite

> **Disabled by default everywhere.** This suite **never** runs during normal `ctest` or CI builds. It only executes when you manually invoke `scripts/run_docker_tui_visual.ps1` / `scripts/run_docker_tui_visual.sh` (or opt in explicitly via `-DKOVA_TERMINAL_ENABLE_DOCKER_TUI_TESTS=ON`).

This self-contained Debian Linux Docker image (`kova-tui-lab:latest`) bundles real Linux TUI applications and Kova Terminal's `terminfo` (`packaging/terminfo/kova-terminal.terminfo`) so you can inspect how `kova-terminal` renders real-world Linux TUIs end-to-end and collect a Markdown visual report (`report.md` + `shots/*.png`).

## Prerequisites

1. **Docker Desktop / Docker Engine** running locally (`docker info` succeeds).
2. Built **`kova-terminal`** executable in `./build` (or specify `-BuildDir` / `--build-dir`).

If Docker is not running, the runner scripts print a clear `[SKIP]` notice and exit cleanly without failing your shell or build.

## Quick Start

### Windows (PowerShell)

```powershell
# 1. Validate scripts, Dockerfile, and fixtures without needing Docker running:
.\scripts\run_docker_tui_visual.ps1 -ValidateOnly

# 2. Preview exact Docker & kova-terminal capture commands:
.\scripts\run_docker_tui_visual.ps1 -DryRun

# 3. Build kova-tui-lab:latest and capture all 7 Linux TUI screenshots -> reports/docker-tui/report.md:
.\scripts\run_docker_tui_visual.ps1

# 4. Reuse cached image and capture a subset of cases:
.\scripts\run_docker_tui_visual.ps1 -NoBuild -Cases markdown_glow,dashboard_btop,editor_neovim -OutDir reports/docker-tui
```

### Linux / macOS (Bash)

```bash
# 1. Validate scripts, Dockerfile, and fixtures without needing Docker running:
./scripts/run_docker_tui_visual.sh --validate-only

# 2. Preview exact Docker & kova-terminal capture commands:
./scripts/run_docker_tui_visual.sh --dry-run

# 3. Build kova-tui-lab:latest and capture all 7 Linux TUI screenshots -> reports/docker-tui/report.md:
./scripts/run_docker_tui_visual.sh

# 4. Reuse cached image and capture a subset of cases:
./scripts/run_docker_tui_visual.sh --no-build --cases markdown_glow,dashboard_btop,editor_neovim --out-dir reports/docker-tui
```

### Optional CTest Registration (Opt-In Only)

By default, `KOVA_TERMINAL_ENABLE_DOCKER_TUI_TESTS` is `OFF` and zero Docker tests are registered in CTest. To explicitly register the manual `kova_terminal_docker_tui_visual_manual` CTest target:

```bash
cmake -B build -DKOVA_TERMINAL_ENABLE_DOCKER_TUI_TESTS=ON
ctest --test-dir build -R kova_terminal_docker_tui_visual_manual --output-on-failure
```

## Visual Checkpoints

| Case | Tool(s) | What It Exercises |
| :--- | :--- | :--- |
| `markdown_glow` | `glow` (or `bat` fallback) | Rich ANSI Markdown headings, tables, CJK, Color Emoji, UAX #29 ZWJ, fenced code |
| `code_bat` | `bat` (`batcat`) | TrueColor syntax highlighting, Unicode box framing, line numbers on `sample.kova` |
| `image_chafa_kitty` | `chafa` | TrueColor Unicode block symbols + Kitty Graphics Protocol (`APC G`) on `kova-terminal-256.png` |
| `dashboard_btop` | `btop` | Full-screen alternate screen, Unicode Braille graphs, rounded boxes, live CPU/Mem/Proc panels |
| `multipane_tmux` | `tmux` + `bat` + `htop` | 3-pane split layout, TrueColor status bar, pane borders, SGR 4:3 undercurl + CJK/Emoji |
| `editor_neovim` | `neovim` | `termguicolors`, line numbers, syntax highlight, LSP-style red & yellow `undercurl` (`Smulx`/`Setulc`) |
| `process_htop` | `htop` | Alternate screen process meters, color bars, aligned tabular rendering |

## Notes

- **Alternate-Screen Capture Freeze**: Full-screen TUIs (`btop`, `tmux`, `neovim`, `htop`) run as child processes inside `tests/docker_tui/run_case.sh` and are terminated with `SIGKILL` after painting cleanly so they do not emit `rmcup` (`\x1b[?1049l`) before `kova-terminal` writes the final screenshot.
- **Terminfo & Protocol Passthrough**: The image compiles `packaging/terminfo/kova-terminal.terminfo` system-wide via `tic -x`. Pass `-Term kova-terminal` / `--term kova-terminal` to test with Kova's native terminfo entry. On Windows inbox ConPTY (`conhost.exe`), Kitty APC (`\x1b_G`) sequences may be stripped by ConPTY; `image_chafa_kitty` renders both TrueColor Unicode symbols and Kitty graphics so screenshots stay informative on every host OS.

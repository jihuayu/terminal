# Kova Terminal v2

[`TerminalPipeline`](x/terminal/app/pipeline.kova) connects a VT session to the
workbench in Kova 0.5. The standalone command mounts the workbench, renders a
headless frame, and exits. Hosts can supply an owned PTY to the pipeline.

## Desktop sessions

Run `kova-out/bin/kova-terminal-desktop` on macOS or add `.exe` on Windows.
The workspace sidebar starts open at 960 logical pixels. Use Ctrl+B to toggle it and Ctrl+T or +
to open another shell. Each of the 16 slots keeps its own PTY, draft, timeline
and bookmarks. Closing the last tab exits the window. An exited shell stays
visible with its exit code until you close the tab.

- Ctrl+Shift+D splits right and Ctrl+Shift+E splits down. Each split starts
  another shell in the current directory. Click a pane or use Alt+Arrow to
  focus it. Drag the separator to resize both PTYs. Ctrl+Shift+W closes the
  focused pane. The tab close button closes all panes in that tab.
- Split views use the live VT grid. The single-pane view can return to the
  command timeline when the shell is idle.
- Ctrl+Shift+F opens search for the current pane. Enter and Shift+Enter wrap
  through hits. Aa matches case and .* enables regular expressions. Esc
  closes search. Search results are capped at 100,000 matches.
- Hold Ctrl over an HTTP(S) link, OSC 8 label or compiler path such as
  src/main.kova:42:10. Click to open a URL or reveal the local file.
- The sidebar merges literal Host aliases from ~/.ssh/config with the
  comma-separated KOVA_SSH_HOSTS list (default localhost). OpenSSH receives
  the alias and resolves its HostName, User and Port itself.
- Select a timeline block and press Ctrl+Shift+B to pin it in Drive. Click a
  workflow or pinned command to fill the editor or send text without Enter.
- Click a workspace to change directory. Shift+click or middle-click launches
  a fresh shell there. Recent directories are local to the current window.
- Ctrl+P opens the palette. Ctrl+Shift+I toggles Telemetry. Command also
  works in place of Ctrl for these shortcuts.

## Desktop settings

Open Ctrl+P and select Settings to create or edit the file. Restart to
load manual edits. Theme Switcher cycles the five palettes immediately and
saves the selected name. Windows uses %LOCALAPPDATA%/kova-terminal/settings.toml.
macOS and Linux use ~/.config/kova-terminal/settings.toml.

~~~toml
font_family = "Cascadia Code"
font_size = 13
ligatures = false
theme = "zinc-dark"
default_shell = ""
backdrop_opacity = 0.92
scrollback_lines = 12000
cursor_style = "block"
keybindings.split_right = "ctrl+shift+d"
keybindings.split_down = "ctrl+shift+e"
keybindings.close_pane = "ctrl+shift+w"
keybindings.search = "ctrl+shift+f"
~~~

Use flat keys as shown. Bindings use a modifier and a letter, with modifiers
in ctrl, alt, shift order. Font size accepts integers from 8 to 48. An empty
shell selects the platform default. Cursor styles are block, bar and underline.
Available themes are zinc-dark, zinc-light, tokyo-night, catppuccin-mocha and
gruvbox-dark. ANSI color changes apply to subsequent VT output. Ligatures use
the selected font's shaping for adjacent operators. Install a programming
font and Symbols Nerd Font Mono locally for best coverage.

Inline images accept iTerm2 OSC 1337 File with inline=1 and Kitty direct
transmission with a=T,f=100. Windows uses the WIC image registry. macOS
uses ImageIO for JPEG and the shared VT PNG decoder for PNG. Linux supports
the shared PNG path.

## Architecture

- **Core, Mux and Lens** run without UI imports. `TerminalSessionV2` owns VT
  state, scrollback and PTY buffers. The local kmux attachment tracks delivered
  bytes. DataLens unwraps visible rows of the latest completed OSC 133 command
  and detects tables, key-value records and JSONL.
- **Surface** renders styled rows into a display list and projects the same
  frame into virtual accessibility nodes. Dirty rows and a deterministic
  checksum support offscreen regression tests.
- **App, Kit and Dev** route chords before sending encoded input to the PTY.
  Kit grids show detected data and OBS samples. PathA refresh restores the
  workbench from a KLHP1 vault while the session and mux attachment stay live.
- **OBS v2** correlates key input, writes, VT feeds and rendered frames by
  `request_tag`. The inspector shows VT bytes and timing alongside frame and
  arena data. The surface recorder can export KOBS v2.

## Build and verify

Use a matching Kova 0.5 compiler (`0.0.0-nightly.202612242142`) and
[kova-pl/ui](https://github.com/kova-pl/ui) checkout with `x.ui.window_shell` in
`deps/kova-ui`, or set `KOVA_UI_DIR`. Building uses pure `kova build`
(zero CMake/Ninja/CTest) driven by `mod.kova` and `src/pal/build_native_pal.py`.
Put `<KOVA_SDK_DIR>/bin` on `PATH` (or set `KOVA_BIN` / `KOVA_SDK_DIR`).

Install the matching native Desktop SDK as described in the UI checkout's
`docs/window-shell.md`. The driver reads `build/window/sdk` under that checkout
by default. Set `KOVA_UI_DESKTOP_SDK` to use another installation prefix.
On Windows the desktop, benchmark and render tests link the static
`lib/kova_window_shell.lib`. The desktop executable runs without a companion DLL.
macOS and Linux link the SDK's static host and UI archives. Linux supports
headless rendering, PNG output and timing only.

```sh
kova build --release          # pass -Dobs=false to disable --obs=lite
bash scripts/test.sh          # build, run all 21 suites + 2 POSIX E2E, and kova check
python3 scripts/check_terminal_layers.py
kova run cmd/kova_terminal/main.kova
kova test --sanitize=mem tests/test_terminal_v2_e2e_pipeline.kova
```

Outputs are placed under `kova-out/`:
- `kova-out/bin/`: `kova-terminal`, `kova-terminal-desktop`, `kova-terminal-mux`,
  `kova-ssh-askpass`, `kova-terminal-visual-report`, `kova-terminal-perf-bench`
  (`.exe` on Windows)
- `kova-out/lib/`: `kova_terminal_pal`, `kova_terminal_render_pal` (Windows),
  `kova_terminal_ui_sys_pal`, `kova_terminal_echo_pal`,
  `kova_terminal_ssh_e01_shim`, `kova_terminal_ssh_e01_stubs`,
  `kova_terminal_mux_test_stubs`

On Windows use `pwsh scripts/test.ps1` (auto-imports VS 2022 `vcvars64.bat`
when not already in a developer shell). Both test scripts run `kova build --release`,
all 21 cross-platform suites (including all 8 memory-sanitized v2 suites,
`kova_terminal_ssh_e01_cabi`, `kova_terminal_v2_command_editor`,
`kova_terminal_v2_warp_surface`, `kova_warp_sidebar_and_reactive`, `kova_daily_driver`, layer checks, and 7 binary smoke checks),
and `kova check`.

| Tier | Coverage |
| --- | --- |
| L1 | VT, input, metrics, mux, SSH and DataLens behavior |
| L2 | Workbench state, key routing, semantic locators and accessibility |
| L3 | Offscreen frame checksums, damage and capture provenance |
| L4 | Pipeline continuity across PathA refresh, CLI smoke and platform PTY tests |

The pipeline test uses an in-memory PTY sink. The POSIX suites exercise real
PTYs. Run `bash scripts/run_visual_report.sh` after building for SVG previews,
VT replay files and a Markdown report. The previews show display-list text and
rectangles and use the viewer's fonts.

### macOS on Apple Silicon

Install Xcode Command Line Tools and Homebrew `libpng` and `pkg-config`.
The mux uses Homebrew `lld` when available and falls back to Apple's linker.
Use the arm64 Kova nightly above and the Desktop SDK built from UI revision
`a68f85b419f898bd17dc0d34c7c80b1b4535ea0a`. From the Terminal checkout, run

```sh
export KOVA_SDK_DIR="$HOME/.kova-sdk/kova-v0.0.0-nightly.202612242142-macos-arm64"
export KOVA_BIN="$KOVA_SDK_DIR/bin/kova" PATH="$KOVA_SDK_DIR/bin:$PATH"
export KOVA_UI_DIR="$(cd ../keel-ui && pwd)"
export KOVA_UI_DESKTOP_SDK="$KOVA_UI_DIR/build/window/sdk"
kova build --release
kova-out/bin/kova-terminal-desktop
bash scripts/test.sh
```

The driver also searches `deps/kova-ui`, `../kova-ui` and `../keel-ui`, and
checks Homebrew library paths if pkg-config cannot find libpng. The desktop
uses `$SHELL` with a `/bin/zsh` fallback. Use `--shell /bin/bash` to override it.
Cmd+C copies a selection or block command, Cmd+V pastes, and Ctrl+C interrupts
a running command. For a windowless Retina capture, run

```sh
kova-out/bin/kova-terminal-desktop --headless --auto-exit-ms 1200 --screenshot kova-out/kova-terminal-macos.png
```

# Kova Terminal (`jihuayu/terminal`)

Native GPU-accelerated VT/PTY/SSH terminal emulator and workbench written in Kova with a thin C11 ABI (`include/kova/ffi/kova_terminal_abi.h`), consuming public APIs from [`kova-pl/ui`](https://github.com/kova-pl/ui).

## Architecture

- **Pure-Kova Core (`x/terminal/core/`)**:
  - `vt_session.kova`: Streaming VT session state, screen modes, and display-width accounting.
  - `pty_actor.kova`: Bounded-queue PTY actor lifecycle and resize/exit coordination.
  - `input_encoder.kova`: CSI-u / Kitty keyboard protocol, SGR-1006 mouse, bracketed paste, and IME encoding.
  - `scrollback_search.kova`: Ring-buffer scrollback storage and incremental regex/literal search.
  - `remote_ssh_broker.kova`: Pluggable local PTY / remote SSH transport abstraction, `StrictHostKey` verification, and exponential-backoff reconnect broker.
  - `recording_snapshot.kova`: Opt-in session recording with automatic `termios ECHO=0` & password-prompt redaction, plus CRC32-verified `KVTS` active-first snapshots.
- **Pure-Kova View (`x/terminal/view/`)**:
  - `grid_renderer.kova` & `dirty_row_scheduler.kova`: Shared glyph-grid batching and dirty-row scheduling.
  - `terminal_view.kova` & `interaction_a11y.kova`: Declarative `TerminalView`, selection, OSC 8 hyperlinks, and lazy virtual-row accessibility.
  - `kitty_graphics_layer.kova`: Kitty Graphics APC (`ESC _ G ... ST`) chunked RGB/RGBA transmission, 64 MiB LRU cache, and 7-layer Z-order compositor.
  - `multipane_embed_profile.kova`: Multi-pane shared atlas, mobile safe-area/IME inset adaptation, and browser host shortcut reservation.
- **Pure-Kova Workbench (`x/terminal/workbench/`)**:
  - `block_index.kova`, `shortcut_router.kova`, `classic_workbench.kova`, `command_editor_blocks.kova`: OSC 133 command blocks, shortcut routing, and command editor.
  - `split_tabs_workbench.kova` & `remote_block_workflow.kova`: Multi-tab recursive binary-tree split panes, cross-session deduplicated history fuzzy search, 16-ANSI hot theme switching, remote host/RTT badges, and block actions.
- **Thin C11 ABI & Native VT/PTY Engine (`include/kova/ffi/kova_terminal_abi.h`, `src/terminal/`)**:
  - Consumes only the public `kova/ffi/kova_app_infra_abi.h` header from `kova-pl/ui` with zero dependency on private UI internals.

## Build & Test

```bash
# Clone public kova-pl/ui dependency (or set KOVA_UI_DIR=/path/to/kova-ui)
git clone --depth 1 https://github.com/kova-pl/ui.git deps/kova-ui

# Run full C++ CTest, real POSIX PTY E2E, Kova type check, and Stage 1–3 conformance
bash scripts/test.sh
```

# Kova Terminal (`jihuayu/terminal`)

A Kova terminal emulator and workbench using [Kova UI](https://github.com/kova-pl/ui).

## Architecture

Read the [ownership rules](ARCHITECTURE.md) and [desktop migration map](docs/migration-map.md) before changing package boundaries. Run `python3 scripts/check_architecture.py` and `python3 scripts/test_architecture.py` without a Kova SDK.

The following inventory includes subsystem models. See the migration map for desktop integration status.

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
- **Compatibility bridge** (`x/terminal/ffi/c_abi_exports.kova`): C ABI exports for the desktop executable and existing consumers.

## Plugin SDK

See the [v1 contract and executable C11 example](docs/plugin-v1.md). The contract defines a provider boundary for future integration. The application does not load plugins yet.

## Build & Test

Follow the [locked build instructions](docs/build-baseline.md) before testing.

```bash
# Install the locked SDK and UI as documented in docs/build-baseline.md

# Run CTest, real POSIX PTY E2E, Kova type check, and Stage 1–3 conformance
bash scripts/test.sh
```

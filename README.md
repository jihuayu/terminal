# Terrim — Kova Terminal (`jihuayu/terminal`)

A 100% Pure-Kova terminal emulator, multiplexer, and semantic desktop workbench built on the public [Kova UI](https://github.com/kova-pl/ui) Desktop SDK (`x.ui`, `x.ui.base`, `x.ui.kit`, `x.ui.desktop`, `x.ui.hybrid`, `x.ui.workbench`, `x.app`).

## Architecture

Read the [ownership rules](ARCHITECTURE.md) and [desktop migration map](docs/migration-map.md) before changing package boundaries. Run `python3 scripts/check_architecture.py` and `python3 scripts/test_architecture.py` without a Kova SDK.

Terrim enforces a strict **zero local C/C++/ObjC** and **zero `ui-private` / private `build` edge** boundary:

- **Pure-Kova OS PAL (`x/terminal/pal/`)**:
  - `pal_core.kova`: Direct OS FFI for POSIX `openpty` / Windows `ConPTY`, monotonic clocks, atomic session generations, `RTLD_LOCAL` dynamic library loading (`pal_plugin_dynlib_open`), and `SSH_ASKPASS` IPC.
- **Pure-Kova Core, Session & Mux (`x/terminal/core/`, `x/terminal/session/`, `x/terminal/mux/`)**:
  - `vt_session.kova`: Streaming VT parser/state machine, alternate screen modes, Unicode grapheme/CJK width accounting, and custom box-drawing/braille geometry.
  - `pty_actor.kova`: Bounded-queue PTY actor lifecycle and resize/exit coordination.
  - `input_encoder.kova`: CSI-u / Kitty keyboard protocol, SGR-1006 mouse, bracketed paste, and IME composition encoding.
  - `scrollback_search.kova`: Ring-buffer scrollback storage and incremental literal/regex search.
  - `remote_ssh_broker.kova`: Local PTY and OpenSSH transport broker with `StrictHostKey` verification, `kova-ssh-askpass`, and exponential-backoff reconnect.
  - `recording_snapshot.kova`: Opt-in session recording with automatic `termios ECHO=0` & password-prompt redaction, plus CRC32-verified `KVTS` active-first snapshots.
  - `session_manager.kova` & `cmd/kova_terminal_mux/`: Single-input-owner lease management and `kova-terminal-mux` local/remote-stdio persistent session daemon.
- **Pure-Kova View (`x/terminal/view/`)**:
  - `grid_renderer.kova` & `dirty_row_scheduler.kova`: Shared glyph-grid batching and dirty-row scheduling.
  - `public_surface.kova` & `terminal_view.kova`: Public `BoundedSurfacePresenter` (`0` steady-state framebuffer readbacks), hot-reloadable `TerminalFontController`, declarative `TerminalView` wrapped in `x.ui.kit.composites.VisualIsland`, selection, OSC 8 hyperlinks, and virtual-row accessibility.
  - `kitty_graphics_layer.kova`: Kitty Graphics APC (`ESC _ G ... ST`) chunked RGB/RGBA transmission, 64 MiB LRU cache, and 7-layer Z-order compositor.
- **Semantic `x.ui.base` + `x.ui.kit` Workbench (`x/terminal/workbench/`)**:
  - `desktop_host_app.kova` & `semantic_ui_compositor.kova`: Single-host-per-window `DesktopWindow` composition root mounting a complete semantic `UiNode` tree (`KitSurface`, `KitNestedSurface`, `KitStack`, `KitCluster`, `KitText`, `Switch`, `Field` + `Controller`, `KitActionButton` + `ProminenceScope`, 4-state `AsyncBoundary`, and `W1301`–`W1306` `audit_workbench_ui_tree` diagnostics).
  - `split_tabs_workbench.kova` & `virtual_session_sidebar.kova`: `DockArea` / `DockGroup` multi-tab recursive binary-tree split panes (`DockSessionWorkbench`), `x.ui.Tree` + `x.ui.VirtualList` project/conversation sidebar, OSC 133 command blocks, 16-ANSI WCAG-checked theme switching, and Vi copy / quick-hint overlays.
  - `ssh_host_directory.kova` & `container_directory.kova`: Lazy dynamic-plugin workbench panels for OpenSSH hosts (`terrim.hosts`) and Docker / Podman / DevContainer / Compose containers (`terrim.containers`).
- **Compatibility Bridge (`x/terminal/ffi/c_abi_exports.kova`)**: Frozen C ABI exports (`380` audited symbols verified by `scripts/check_terminal_abi.py`).

## Dynamic Plugin Host & Production Pure-Kova Plugins (C11 ABI v1)

Terrim implements the frozen C11 plugin contract in [`include/terrim/plugin_v1.h`](include/terrim/plugin_v1.h) (`sizeof(terrim_plugin_v1) == 56`, `sizeof(terrim_request_v1) == 40`, `sizeof(terrim_reply_v1) == 24`, single exported symbol `terrim_plugin_query`). See [`docs/plugin-v1.md`](docs/plugin-v1.md) and [`docs/plugin-containers.md`](docs/plugin-containers.md) for the full lifetime and security specification.

### Host Loader Guarantees (`x/terminal/plugin/loader.kova` & `contract.kova`)

1. **Zero-Overhead Disabled & Idle Boot**: Plugins are disabled by default (`0 dlopen`, `0` filesystem scans, `0` worker threads, `0` background polling). Explicitly enabled plugins start in `Available` (`0 dlopen`) and load via `RTLD_LOCAL` **strictly on first workbench panel open**.
2. **Generation-Fenced Single-Flight Admission**: `PluginGate` enforces one active request per instance with monotonic timeouts, `TERRIM_PENDING` bounded retry polling, in-flight cancellation, and immediate scope teardown on runtime disable (`set_enabled(false)`).
3. **Data-Only Boundary & Failure Isolation**: No credentials, UI nodes, window handles, or Kova runtime objects cross the C11 ABI. Missing libraries, ABI mismatches, or timeouts isolate cleanly to the panel's `AsyncBoundary` status without affecting live PTY, SSH, or `kmux` panes.

### Production 100% Pure-Kova Shared-Library Plugins

| Plugin ID | Source & Compiled Artifact | Workbench Controller | Capabilities & Security Guardrails |
| :--- | :--- | :--- | :--- |
| `terrim.hosts` | `plugins/terrim_ssh_hosts/main.kova` -> `libterrim_ssh_hosts.so` / `.dylib` / `.dll` | `x/terminal/workbench/ssh_host_directory.kova` (`SshHostDirectoryController`) | Parses `TERRIM_SSH_CONFIG_PATH` / `~/.ssh/config` (`Host`, `HostName`, `User`, `Port`); skips `*`/`?`/`!` wildcards, `Match` blocks, and leading `-o...` option tokens; **never** reads or emits `IdentityFile` keys or `ProxyCommand`; host re-validates every alias with `validate_ssh_token_safe` before opening via `DockSessionWorkbench`. |
| `terrim.containers` | `plugins/terrim_containers/main.kova` -> `libterrim_containers.so` / `.dylib` / `.dll` | `x/terminal/workbench/container_directory.kova` (`ContainerDirectoryController`) | Discovers Docker & Podman containers (`op = "list_containers"` via `TERRIM_CONTAINERS_MANIFEST_PATH` pipe/tab/`ps --format` lines & JSONL) plus DevContainer (`.devcontainer/devcontainer.json`) & Compose (`compose.yaml`) services (`TERRIM_DEVCONTAINER_CONFIG_PATH`); enforces strict whitelists on `runtime` (`docker` \| `podman`), `container_id`/`name` (`[A-Za-z0-9][A-Za-z0-9_.-]*`, blocking `--privileged`, `-v`, `..`, and shell metacharacters), `workdir`, and `shell`; **never** reads `.env`, `DOCKER_AUTH_CONFIG`, `~/.docker/config.json`, or `remoteEnv`/`containerEnv` values; spawns `execve`-safe `<runtime> exec -it [--workdir <dir>] <name> <shell>` panes. |

## Build & Test

Follow the [locked build instructions](docs/build-baseline.md) before building or running the full suite:

```bash
# 1. Architecture & C ABI boundary gates (no Kova SDK required)
python3 scripts/check_architecture.py
python3 scripts/test_architecture.py
python3 scripts/check_terminal_abi.py --base main

# 2. C11 ABI v1 wire contract & production Pure-Kova dynamic plugin E2E suites
python3 tests/plugin/test_abi.py
python3 tests/plugin/test_ssh_host_list.py -v
TMPDIR=/tmp python3 tests/plugin/test_container_list.py -v

# 3. Full CTest, real POSIX PTY E2E, Kova typecheck, and Stage 1–3 conformance
bash scripts/test.sh
```

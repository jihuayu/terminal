# ADR-001: Kova Mux Daemon Architecture & Incremental Screen Resync Protocol (`KMUX v1`)

- **Status**: Accepted — Research & Out-of-Process Experimental Probe Verified (`TERMINA-19`); Target Production Rollout in `TERMINA-20`
- **Date**: 2026-12-11
- **Issue**: `TERMINA-19` (`[Term E02 · Research]`)
- **Components**: `x/terminal/core/{vt_engine,recording_snapshot,scrollback_arena,pty_actor,remote_ssh_broker}.kova`, `src/pal/{pty_pal_win32,pty_pal_posix,ssh_askpass_pal}.c`, `tests/mux_probe/mux_attach_detach_probe.cpp`

---

## 1. Context & Problem Statement

Following the Pure-Kova terminal core migration (`KOV-1453`..`KOV-1455`) and real system OpenSSH subprocess transport (`TERMINA-18`), `kova-terminal` executes its VT state machine (`VtSessionObj` in `x/terminal/core/vt_engine.kova`), compact scrollback slab allocator (`ScrollbackStore` in `x/terminal/core/scrollback_arena.kova`), and asynchronous PTY actor (`PtyActor` in `x/terminal/core/pty_actor.kova`) inside the same OS process as the GUI workbench window (`kova-ui`).

In-process coupling creates two structural reliability gaps:

1. **Local Workbench Lifecycle Coupling**: Upgrading `kova-terminal`, restarting the GPU/window host, or encountering a display-driver crash terminates the parent process and destroys every child ConPTY / POSIX `forkpty` session, killing active builds, REPLs, and TUI editors.
2. **Remote SSH Roaming & Transient Disconnect Loss**: While `TERMINA-18` provides authenticated system `ssh` PTY spawning (`SshLaunchSpec` + `kova-ssh-askpass`), a laptop sleep, Wi-Fi-to-cellular handoff, or VPN reset drops the underlying TCP connection, sending `SIGHUP` to the remote foreground job and losing all live terminal state.

### Architectural Goals & Hard SLAs

| Requirement | Target Metric / Invariant |
| :--- | :--- |
| **Reconnect First-Paint Latency** | **`< 50 ms`** local active-screen hydration (`120×36` or `160×48` grid) regardless of whether scrollback holds `0` or `100,000` rows; **1 RTT** remote hydration over WAN |
| **VT & Rich-Feature Fidelity** | **100% lossless** preservation of `24-bit TrueColor`, colon-SGR `Undercurl` & underline color, wide CJK / grapheme clusters, `OSC 8` hyperlinks, `OSC 7/133/633` semantic command blocks, `DEC ?2026` synchronized output, Kitty Keyboard flags, and placed Kitty Graphics (`\x1b_G`) |
| **Daemon Memory & Backpressure Safety** | Strictly **O(1) bounded memory** per pane under unbounded detached or slow-client PTY floods (`yes`, `cat 10GB.log`) — zero daemon OOM and zero unintended PTY stalls |
| **Single-User Local & Remote Zero-Trust Security** | Zero listening TCP/UDP ports; OS kernel peer-credential verification + explicit Windows Owner-SID DACL + 256-bit capability token locally; OpenSSH stdio/forwarding remotely |
| **Zero Orphan Resource Leaks** | Deterministic idle auto-reap when `active_ptys == 0 && attached_clients == 0`, while preserving live PTYs across GUI restarts |

### Scope & Strict Isolation Boundaries

- **Research & Probe Scope (`TERMINA-19`)**: Defines the `ADR-001` architecture & `KMUX v1` wire specification and validates it via a self-contained out-of-process dual-role experimental probe (`tests/mux_probe/mux_attach_detach_probe.cpp` -> CTest `kova_terminal_mux_probe_tests`). Full production daemon wiring belongs to `TERMINA-20`.
- **Module Isolation**: Zero modifications or runtime coupling to `x/terminal/agent/**` (Terminal G subsystem).

---

## 2. Post-De-C++ Baseline Audit (`D:\oss\terminal`)

Any mux design for `kova-terminal` must build directly on the existing Pure-Kova core data structures rather than introducing a duplicate C++ terminal emulator in the daemon:

1. **Authoritative VT Engine (`x/terminal/core/vt_engine.kova:118-243`)**:
   - `VtSessionObj` owns dual screen planes (`primary: GridPlane`, `alternate: GridPlane`, 16-byte `VtCellC` cells with physical ring-buffer row rotation `ring_top`), parser state, `DEC` mode flags, `OSC 8` hyperlink table (`hyperlinks_ptr`), `OSC 133/633` semantic blocks (`blocks_ptr: *mut CommandBlockRaw`), and Kitty Graphics placements (`kitty_images_ptr: *mut KittyImageRaw`).
2. **Compact Arena Scrollback (`x/terminal/core/scrollback_arena.kova:1-140`)**:
   - `ScrollbackStore` packs immutable evicted lines into `256 KiB` Arena slabs (`ScrollRowMeta` + UTF-8 bytes + `16-byte SparseStyleSpan[]`), achieving **15–20× lower memory footprint** than raw `16 B × cols` cell arrays.
3. **KVTS v3 Snapshot Format (`x/terminal/core/recording_snapshot.kova`, `vt_engine.kova:3827-4076`)**:
   - `vt_snapshot_serialize_obj` emits a 40-byte header (`magic = "KVTS" / 0x4B565453`, `version = 3`, `owner_uid`, `cols`, `rows`, `cursor_col`, `cursor_row`, `sb_rows`, `crc32`, `total_bytes`), followed by `cols * rows * 16 B` active `VtCellC` cells in logical row order, `sb_rows * 4 B` relative `u32` row offsets, and direct `memcpy` dumps of the compact Arena UTF-8 + `SparseStyleSpan` records.
   - `vt_snapshot_restore_active_obj` and `vt_snapshot_restore_history_obj` already separate active-grid restoration from chunked scrollback restoration at the API surface.
4. **C11 OS PAL (`src/pal/pty_pal_win32.c`, `src/pal/pty_pal_posix.c`, `src/pal/ssh_askpass_pal.c`)**:
   - Thin C11 PAL provides Win32 ConPTY (with dynamic `conpty.dll` / `OpenConsole.exe` side-by-side loading), POSIX `forkpty`, and authenticated `kova-ssh-askpass` Named Pipe / UDS IPC.

---

## 3. Three-Way Architecture Tradeoff Analysis & Verdict

We evaluated three industry-proven persistence and multiplexing architectures against `kova-terminal`'s post-decpp codebase and Warp-grade UX requirements:

- **Option ① — Native Kova Mux Daemon (`kova-muxd` + `kova-mux-agent`, WezTerm-Mux style + KVTS v3 resync)**: Out-of-process headless Pure-Kova session daemon running locally over POSIX UDS / Windows Named Pipe, and remotely as a zero-dependency single-file `kova-mux-agent` binary bootstrapped over OpenSSH `stdio` (`ssh -T ... kova-mux-agent --stdio`).
- **Option ② — Native `tmux -CC` Control Mode Integration (iTerm2 style)**: Delegate session persistence to a local/remote `tmux` server attached via `tmux -CC` line-oriented `%output` / `%layout-change` control notifications.
- **Option ③ — Predictive State-Sync over UDP (Mosh SSP style)**: Synchronize periodic terminal framebuffer diffs over an encrypted UDP roaming transport (`SSP`) with client-side speculative keystroke echo.

### 3.1 Multi-Dimensional Tradeoff Matrix

| Evaluation Dimension | Option ①: Native `kova-muxd` / `kova-mux-agent` (KMUX v1 + KVTS v3) | Option ②: `tmux -CC` Control Mode | Option ③: Mosh SSP (UDP State-Sync) |
| :--- | :--- | :--- | :--- |
| **Windows Native Local Persistence** | **First-class**: Native Win32 Named Pipe (`\\.\pipe\kova-mux-*`) + ConPTY / `OpenConsole.exe` | **Unsupported natively**: `tmux` requires POSIX `forkpty`/MSYS2/WSL; cannot host native Win32 ConPTY shells | **Poor**: Local UDP loopback adds unnecessary crypto/network framing without ConPTY lifecycle semantics |
| **Remote Deployment & Network Traversal** | **Zero firewall friction**: Tunnels over standard TCP/22 `ssh` stdio (`ProxyJump`, `SSH_ASKPASS`, hardware FIDO2/2FA work untouched); requires single static `kova-mux-agent` binary on remote (`Raw SSH` fallback if absent) | **Medium friction**: Works over TCP/22 `ssh`, **but requires `tmux >= 3.2` pre-installed** on every target container/VM/appliance | **High enterprise failure rate**: Requires `mosh-server` installed **AND inbound UDP `60000–61000` open**, failing behind corporate firewalls, `ProxyJump` bastions, and cloud security groups |
| **TrueColor, Undercurl & Kitty Keyboard Fidelity** | **100% native**: Same `VtSessionObj` parser runs in daemon and client; zero lossy intermediate VT re-encoding | **Degraded / version-fragile**: `tmux` re-parses and re-emits VT via its own `grid_cell`; colon-SGR `4:3m` Undercurl, underline color (`58;2;r;g;b`), and Kitty Keyboard stack vary or break across `tmux 2.9–3.4` | **Degraded**: Mosh's SSP terminal emulator lacks full Kitty Keyboard progressive enhancement and modern SGR extension parity |
| **Kitty Graphics (`\x1b_G`) & Inline Media** | **100% native**: Daemon tracks `KittyImageRaw` placement metadata and content hashes; lazy-streams binary image blobs on demand | **Broken / brittle**: Stripped unless `set -g allow-passthrough on` is configured, and **lost entirely upon detach/re-attach** because `tmux` does not retain image placements in its screen grid | **Unsupported**: SSP synchronizes character cells only; inline raster/Kitty graphics are discarded |
| **OSC 133 / 633 Semantic Blocks & Scrollback** | **100% native**: Preserves `CommandBlockRaw[]` exit codes, durations, CWD (`OSC 7`), and `ScrollbackStore` compact UTF-8 + `SparseStyleSpan` (`19.3×` wire compression) | **Lossy**: `capture-pane -e -S -` emits raw ANSI text without `CommandBlockRaw` metadata or exact prompt/input/output boundaries; `%output` octal escaping bloats high-throughput bursts | **Broken by design**: Mosh intentionally omits server-side scrollback synchronization over SSP, breaking terminal search and command-block history after reconnect |
| **Reconnect First-Paint Latency** | **`3.5 – 5.6 ms` local P50** (`67.6 KiB` active KVTS slice); **1 RTT** remote over warm/reconnected SSH | **50 – 250+ ms**: Multi-command `list-panes` + `capture-pane` handshake serialized over text control mode | **0 ms roaming (when UDP reachable)**, but full SSH bootstrap required whenever UDP is blocked or NAT state expires |
| **Build & Maintenance Complexity** | **Moderate & self-contained**: Reuses existing Pure-Kova `x/terminal/core` compiled into headless `kova-muxd` / `kova-mux-agent` (~0 duplicate VT code) | **Deceptively high**: Requires a full second parser for `tmux -CC` `%output` octal unescaping, layout tree sync, and version-quirk workarounds while still leaving Windows unsolved | **High**: Requires custom UDP crypto/roaming state machine, NAT keepalives, and maintaining a dual SSP diff layer alongside `VtSessionObj` |

### 3.2 Architectural Verdict

> [!IMPORTANT]
> **Decision**: Select **Option ① (Native Kova Mux Daemon — `kova-muxd` locally over UDS / Windows Named Pipe + zero-dependency single-binary `kova-mux-agent` remotely over OpenSSH stdio)** speaking the **`KMUX v1` Incremental Screen Resync Protocol** as the canonical architecture for `TERMINA-20`.

- **Why Option ① wins decisively**: Because `VtSessionObj` and `ScrollbackStore` are already Pure-Kova modules (`x/terminal/core/*.kova`) linked against a ~350-LOC C11 PAL, compiling a headless `kova-muxd` / `kova-mux-agent` shares **100% of the VT engine, KVTS v3 serializer, OSC 133 block tracker, and Kitty Graphics state** with zero C++ duplication and full Windows + macOS + Linux parity.
- **Role of `Raw SSH` (`TERMINA-18`)**: Preserved as an automatic zero-install fallback whenever a remote host prohibits user binaries (`noexec` `$HOME`/`/tmp`) or lacks a matching `kova-mux-agent` architecture (`x86_64-linux-musl`, `aarch64-linux-musl`, `darwin-universal`).
- **Disposition of Options ② & ③**:
  - `tmux -CC` (**Option ②**) is **rejected as the primary session architecture**, and may only be considered post-v1.0 as an optional foreign-session importer.
  - Mosh UDP SSP (**Option ③**) is **rejected**; however, **client-side speculative keystroke echo** (local overlay rendering while RTT > 40 ms, reconciled against `KMUX_MSG_LIVE_VT_DELTA` byte sequence numbers) can be layered cleanly onto `KMUX` over TCP/SSH later without UDP firewall breakage.

---

## 4. Code-Grounded KVTS v3 Findings & Incremental Resync Protocol (`KMUX v1`)

Auditing `x/terminal/core/vt_engine.kova` (`3827-4076`) and building the out-of-process experimental probe exposed **three concrete implementation invariants** in today's KVTS v3 snapshot layer that `KMUX v1` resolves cleanly:

### 4.1 Three Critical Code Findings in `vt_engine.kova`

1. **Finding #1 — Monolithic CRC-32 Head-of-Line Blocking (`vt_engine.kova:3852-3946`)**:
   - In `vt_snapshot_serialize_obj` (`line 3865`) and `validate_kvts_header` (`lines 3939-3946`), header offset `+36` stores `expected = KVTS_HEADER_BYTES + active_bytes + offsets_bytes + hist_data_bytes`, and `validate_kvts_header` enforces `if blob_len < expected { return SNAPSHOT_ERR_TRUNCATED }` before verifying the whole-blob CRC-32 (`crc32(0..32) ^ crc32(36..expected)`).
   - **Impact**: Even though `vt_snapshot_restore_active_obj` (`line 3951`) only unpacks the `cols * rows * 16 B` active grid (`69,120 B` at `120×36`), passing a partial network prefix of a 100,000-row snapshot (`~9.9 MiB` compact KVTS v3) fails with `SNAPSHOT_ERR_TRUNCATED`. Waiting for `9.9 MiB` over a 30 Mbps WAN link introduces **~2,640 ms of head-of-line blocking**, violating the `< 50 ms` first-paint gate by `52×`.
   - **KMUX v1 Fix (Validated in Probe)**: `KMUX_MSG_ACTIVE_HYDRATE` transmits a **self-contained Active-Only KVTS v3 slice** (`40 B` KVTS header with `sb_rows = 0` and recomputed `crc32` + `cols * rows * 16 B` cells = **`69,160 B`** at `120×36`) plus a `96 B` `KmuxHydrateTrailer` carrying `total_scrollback_rows = N`. `vt_snapshot_restore_active_obj` validates and hydrates the active viewport immediately in **`3.46 ms` P50**, while scrollback streams asynchronously in `KMUX_MSG_HISTORY_CHUNK` frames carrying **only** compact row offsets and UTF-8/`SparseStyleSpan` records (zero active-screen repetition on the wire).

2. **Finding #2 — Alternate-Screen (`?1049h`) & Extended `VtSessionObj` State Gap (`vt_engine.kova:118-243, 3868, 3966`)**:
   - Today's `vt_snapshot_serialize_obj` always serializes `s.primary` (`line 3872`) and `vt_snapshot_restore_active_obj` unconditionally resets `s.use_alternate = false` (`line 3966`), `s.app_cursor_keys = false`, `s.bracketed_paste = false`, and `s.mouse_sgr_1006 = false`.
   - **Impact**: Detaching while inside `nvim`, `hx`, `btop`, or `less` (`?1049h` active) and re-attaching would render the frozen underlying shell prompt instead of the TUI and break arrow keys / mouse reporting.
   - **KMUX v1 Fix (`KMUX_EXT_STATE_V1` TLV Trailer for `TERMINA-20`)**: Appends versioned TLV records to `KMUX_MSG_ACTIVE_HYDRATE` capturing:
     - `TLV_ALT_PLANE (0x01)`: Full `alternate` `GridPlane` (`cols * rows * 16 B` + `alt_cursor_col/row` + saved primary cursor) whenever `use_alternate == true`.
     - `TLV_TERM_MODES (0x02)`: Complete `VtSessionObj` mode vector (`use_alternate`, `cursor_visible`, `cursor_style` `DECSCUSR`, `decawm`, `decom`, `irm`, `scroll_top/bottom` `DECSTBM`, `g0_charset`, `g1_charset`, `use_g1`, `tab_stops`, `app_cursor_keys`, `bracketed_paste`, `focus_reporting`, `mouse_x10_9`, `mouse_btn_1002`, `mouse_any_1003`, `mouse_sgr_1006`, `sync_output_2026`, `kitty_kbd_stack[0..len]`, `pty_echo_enabled`).
     - `TLV_DYNAMIC_PALETTE (0x03)`: Modified `OSC 4` ANSI indices + `OSC 10/11/12` fg/bg/cursor overrides.
     - `TLV_OSC8_TABLE (0x04)`: Interned `hyperlinks_ptr[0..hyperlinks_len]` URI strings referenced by `VtCellC.reserved` (`u16` hyperlink ID).
     - `TLV_SEMANTIC_BLOCKS (0x05)`: `current_cwd` (`OSC 7`), `shell_phase`, and `CommandBlockRaw[]` (`OSC 133/633` row anchors, exit codes, timestamps).
     - `TLV_KITTY_MANIFEST (0x06)`: Placed `KittyImageRaw` descriptors (`image_id`, `placement_id`, `col`, `row`, `pixel_w`, `pixel_h`, `sha256[32]`) — actual pixel RGBA payloads are fetched lazily via `KMUX_MSG_KITTY_BLOB_REQ/CHUNK` so text first-paint never blocks on multi-megabyte images.

3. **Finding #3 — Newest-to-Oldest Progressive Scrollback Ordering (`vt_engine.kova:4032-4071`)**:
   - `vt_snapshot_restore_history_obj` currently appends restored chunks via `s.sb.push_row(...)` (oldest-to-newest).
   - **KMUX v1 Fix**: `KmuxHistoryCreditPayload` specifies explicit `[start_row_from_oldest, max_rows)` windows. In `TERMINA-20`, adding `ScrollbackStore::prepend_chunk` (decrementing `ScrollbackStore.head` modulo ring capacity) allows the client to request credits **newest-to-oldest** (`[N-512, N)`, `[N-1024, N-512)`, ...) so scrolling up 1 page immediately after attach hits already-hydrated rows within `< 5 ms`.

---

### 4.2 Binary Framing & Message Catalog

All `KMUX v1` frames are little-endian and prefixed by a fixed 16-byte `KmuxFrameHeader` with an IEEE 802.3 CRC-32 (`0xEDB88320`, matching `x/terminal/core/raw_mem.kova::crc32_bytes_raw`) over the payload:

```c
// 16-byte fixed wire frame header (little-endian)
struct KmuxFrameHeader {
    uint32_t magic;          // 0x58554D4B ("KMUX")
    uint16_t version;        // 1 (KMUX v1)
    uint8_t  msg_type;       // KmuxMsgType
    uint8_t  flags;          // KmuxFlags bitmask
    uint32_t payload_len;    // <= 4 MiB (kKmuxMaxFrameBytes)
    uint32_t payload_crc32;  // IEEE 802.3 CRC-32 of payload[0..payload_len)
};
```

| `msg_type` | Name | Lane | Direction | Payload Structure & Semantics |
| :---: | :--- | :---: | :---: | :--- |
| `0x01` | `HELLO_REQ` | `P0` | C -> D | `KmuxHelloPayload` (`client_uid`, `client_pid`, `feature_caps`, `256-bit auth_token`) |
| `0x02` | `HELLO_ACK` | `P0` | D -> C | Negotiated `version`, `daemon_pid`, `feature_caps`, active workspace/pane summary |
| `0x03` | `ATTACH_REQ` | `P0` | C -> D | `pane_id`, `last_seen_byte_seq` (`0` on cold attach), `viewport_cols`, `viewport_rows` |
| `0x04` | `ACTIVE_HYDRATE` | `P0` | D -> C | Self-contained `sb_rows=0` KVTS v3 active slice + `KmuxHydrateTrailer` + `KMUX_EXT_STATE_V1` TLVs. Sets `KMUX_FLAG_HAS_MORE_HISTORY` when `total_scrollback_rows > 0` and `KMUX_FLAG_BACKPRESSURE_RESYNC` when coalescing ring overflow |
| `0x05` | `HISTORY_CREDIT` | `P2` | C -> D | `KmuxHistoryCreditPayload` (`pane_id`, `snapshot_gen`, `start_row_from_oldest`, `max_rows`) |
| `0x06` | `HISTORY_CHUNK` | `P2` | D -> C | `KmuxHistoryChunkHeader` (`16 B`) + `u32 rel_offsets[row_count]` + compact Arena UTF-8/`SparseStyleSpan` records |
| `0x07` | `INPUT_BYTES` | `P0` | C -> D | `pane_id`, `input_seq`, raw UTF-8 / VT input bytes written to PTY master |
| `0x08` | `LIVE_VT_DELTA` | `P1` | D -> C | `pane_id`, `start_byte_seq`, `end_byte_seq`, raw PTY VT output slice (coalesced on `DEC ?2026` sync boundaries up to `16 ms`) |
| `0x0A` | `DETACH_REQ` | `P0` | C -> D | Graceful client detach; PTY continues running headless in daemon |
| `0x0B` | `SHUTDOWN_REQ` | `P0` | C -> D | Authenticated daemon termination (closes sessions and unlinks endpoint) |
| `0x0C` | `RESIZE_REQ` | `P0` | C -> D | `pane_id`, `cols`, `rows`, `pixel_w`, `pixel_h` -> triggers `kova_pal_pty_resize` + `VtSessionObj::resize` |
| `0x0D` | `PING / PONG` | `P0` | C <-> D | `timestamp_ns` keepalive & RTT estimator (detects half-open SSH tunnels within `3 s`) |
| `0x0E` | `KITTY_BLOB_CHUNK`| `P2` | C <-> D | Credit-paced lazy transfer of `KittyImageRaw` RGBA/PNG content by `sha256` |
| `0x7F` | `ERROR` | `P0` | D -> C | `KmuxErrorCode` (`VERSION_MISMATCH`, `AUTH_FAILED`, `BAD_FRAME`, `PANE_NOT_FOUND`) |

### 4.3 Three-Lane Priority Scheduling (Zero Scrollback Interference)

To guarantee interactive typing responsiveness while 100,000 rows of scrollback hydrate in the background, the daemon socket writer multiplexes three strict priority queues per attached client:

1. **`Lane P0` (Control, Input, Resize, `ACTIVE_HYDRATE`, `PING/PONG`)**: Immediate non-blocking dispatch; preempts all background transfers.
2. **`Lane P1` (`LIVE_VT_DELTA`)**: Dispatched immediately after `P0`, subject to per-client backpressure watermark (`512 KiB`).
3. **`Lane P2` (`HISTORY_CHUNK`, `KITTY_BLOB_CHUNK`)**: Strictly **receiver-credit-driven** (`HISTORY_CREDIT`, default window = `2` in-flight chunks of `512` rows ≈ `48–52 KiB` each). Only dequeued when `P0` and `P1` queues are empty, ensuring live `60/120 Hz` TUI output never stalls behind history hydration.

### 4.4 Reconnect & Incremental Resync Sequence

```mermaid
sequenceDiagram
    participant C as Kova GUI Client
    participant D as kova-muxd / kova-mux-agent
    participant P as Live PTY + VtSessionObj

    C->>D: HELLO_REQ (version=1, uid, token)
    D-->>C: HELLO_ACK (caps, pane_list)
    C->>D: ATTACH_REQ (pane_id, last_seen_byte_seq, 120x36)

    alt Micro-Disconnect (last_seen_byte_seq >= ring_min_seq)
        D-->>C: LIVE_VT_DELTA [last_seen_byte_seq .. pty_byte_seq)
    else Cold Attach or Burst Overflow (last_seen_byte_seq < ring_min_seq)
        D-->>C: ACTIVE_HYDRATE (67.6 KiB KVTS active slice + modes, < 6 ms!)
        Note over C: Immediate First Paint & Interactive Keyboard Ready
        loop Credit-Paced Background Lane P2 (Window = 2 chunks x 512 rows)
            C->>D: HISTORY_CREDIT (start_row, max_rows=512)
            D-->>C: HISTORY_CHUNK (compact UTF-8 + SparseStyleSpan, ~50 KiB)
        end
    end

    P->>D: Live PTY Output
    D-->>C: LIVE_VT_DELTA (Lane P1, preempts Lane P2)
```

---

## 5. Security Architecture: Single-User Local IPC & Zero-Port Remote SSH

`kova-muxd` holds live shell processes and terminal buffers; unauthorized local or network attachment is equivalent to arbitrary user-account code execution. `KMUX v1` enforces **defense-in-depth (OS Kernel ACL/PeerCred + 256-bit Capability Token)** with **zero listening TCP/UDP sockets**:

### 5.1 POSIX Local Transport (`Linux`, `macOS`, `FreeBSD`)

1. **Socket Path & Directory Permissions**:
   - Primary: `$XDG_RUNTIME_DIR/kova-mux/mux.sock` (`mkdir` with mode `0700`, verified via `fstat` that `st_uid == geteuid()` and `(st_mode & 0077) == 0`).
   - Fallback (macOS / headless Linux without `XDG_RUNTIME_DIR`): `/tmp/kova-mux-<uid>/mux.sock` after `lstat` symlink-attack rejection (`!S_ISLNK(st.st_mode)` and `st_uid == geteuid()`).
   - Race-free socket bind: sets thread/process `umask(0077)` *before* `bind()` so the `AF_UNIX` inode is created atomically with **`0600`** permissions (zero TOCTOU window between `bind()` and `chmod()`).
2. **Kernel Peer-Credential Verification**:
   - On `accept()`, daemon queries kernel credentials before reading `HELLO_REQ`:
     - Linux: `getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &ucred, &len)` -> verifies `ucred.uid == geteuid()`.
     - macOS / BSD: `getpeereid(fd, &euid, &egid)` -> verifies `euid == geteuid()`.
3. **256-Bit Capability Token**:
   - Daemon writes a 32-byte CSPRNG token (`/dev/urandom` / `getentropy`) to `$XDG_RUNTIME_DIR/kova-mux/mux.token` (`0600`). `HELLO_REQ` verifies the token in constant time (`kova_pal_ct_memeq`).

### 5.2 Windows Local Transport (`Win32`)

1. **Hardened Named Pipe Creation**:
   - Endpoint: `\\.\pipe\kova-mux-<UserSID-Hash>-v1`.
   - Flags:
     - `PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE` (on initial listener instance — **prevents local unprivileged pipe-squatting**).
     - `PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS` (**blocks all SMB / remote network Named Pipe connections at the Windows kernel level**).
2. **Explicit Owner-SID-Only `DACL`**:
   - Queries current process `OpenProcessToken` -> `GetTokenInformation(TokenUser)` and constructs an explicit `SECURITY_DESCRIPTOR` (`SetEntriesInAclW`) granting `GENERIC_READ | GENERIC_WRITE` **exclusively** to the current user's `TokenUser` SID (rejecting other local accounts, `Guest`, and network logons; implemented and verified directly in `tests/mux_probe/mux_attach_detach_probe.cpp:365-431`).
3. **Peer PID Audit & Capability Token**:
   - Verifies connected peer via `GetNamedPipeClientProcessId(pipe, &client_pid)` and validates a 256-bit `BCryptGenRandom` capability token stored in `%LOCALAPPDATA%\kova\mux\mux.token` (with user-only NTFS ACL inherited/explicitly set) in constant time.

### 5.3 Remote SSH Transport (`kova-mux-agent`)

- **Zero Open Ports**: `kova-mux-agent` never binds `0.0.0.0` or `127.0.0.1` TCP ports (which on multi-tenant Linux servers would expose localhost ports to other local UIDs).
- **Authenticated Bootstrap**: Reuses `TERMINA-18`'s `SshLaunchSpec` and `kova-ssh-askpass` bridge to execute:
  ```text
  ssh -T -o EscapeChar=none [~/.ssh/config options] -- user@host ~/.cache/kova/bin/kova-mux-agent --attach-stdio
  ```
  `kova-mux-agent --attach-stdio` proxies `stdin/stdout` directly to the remote user's `0600` `$XDG_RUNTIME_DIR/kova-mux/agent.sock` (spawning the background remote `kova-mux-agent --daemon` automatically on first run). All authentication relies on OpenSSH keys, `ssh-agent`, FIDO2 hardware tokens, `ProxyJump`, and `kova-ssh-askpass` 2FA prompts.

---

## 6. Bounded Backpressure, Slow-Client Drop/Resync & Orphan Lifecycle

### 6.1 Fixed Ring Buffer & O(Grid) Coalescing Under Floods

A classic failure mode of terminal multiplexers occurs when a pane runs `cat 10GB.log` while a client is either detached or connected over a congested 1 Mbps link:

- **Unbounded queue failure**: Buffering raw PTY deltas per client exhausts daemon RAM (`OOM`).
- **Naive TCP backpressure failure**: Stopping `read()` on the PTY master blocks the child application even when the user detaches or another fast local client is attached.

`KMUX v1` uses a **two-tier bounded ring + snapshot-upgrade state machine** per pane:

1. **Daemon PTY Reader Never Blocks on Slow/Detached Clients**:
   - The daemon continuously drains the PTY master into `VtSessionObj` (`vt_engine.kova`, running at hundreds of MB/s via the ASCII span fast path) and overwrites a fixed **`256 KiB` circular delta ring** tracking monotonic byte offsets `[ring_min_seq, pty_byte_seq)`.
2. **Fast-Path Delta Replay (`last_seen_byte_seq >= ring_min_seq`)**:
   - Clients experiencing brief micro-disconnects (`< 256 KiB` of missed output) receive exact `LIVE_VT_DELTA` bytes with zero full-screen redraw.
3. **Slow-Client Drop & Snapshot Upgrade (`pending_tx > 512 KiB` or `last_seen_byte_seq < ring_min_seq`)**:
   - If an attached client's outbound socket buffer exceeds `512 KiB` (or a detached client reconnects after `> 256 KiB` of output, such as the `544 KiB` flood tested in our probe), the daemon **drops all queued `LIVE_VT_DELTA` frames for that client**, marks `client.needs_resync = true`, and emits a single **`67.6 KiB` `KMUX_MSG_ACTIVE_HYDRATE` (`KMUX_FLAG_BACKPRESSURE_RESYNC`)** once the client socket becomes writable again.
   - Because `VtSessionObj` already absorbed the entire burst into `GridPlane` + `ScrollbackStore`, **100% of scrollback lines remain preserved in the daemon's `ScrollbackStore`** and hydrate progressively over `Lane P2`!

### 6.2 Multi-Client Viewport Resize Arbitration

When multiple clients attach to the same pane simultaneously (e.g., desktop `160×48` + laptop `120×36`):
- **Policy ("Latest Interactive Client Wins")**: The most recently focused/typing client (or explicit `ATTACH_REQ` resize) sets the authoritative PTY `winsize` (`kova_pal_pty_resize`). Passive viewers render the authoritative grid clipped/padded with a subtle status badge offering one-click "Resize to My Window".

### 6.3 Orphan Daemon Lifecycle & Auto-Reap Policy

| Daemon State (`active_ptys`, `attached_clients`) | Lifecycle Action | Rationale |
| :--- | :--- | :--- |
| `active_ptys > 0`, `attached_clients >= 0` | **Stay Alive** (`persist`) | Core mux contract: running shells/TUIs survive GUI close, crash, or SSH drop |
| `active_ptys == 0`, `attached_clients > 0` | **Stay Alive** | GUI workbench is connected and ready to spawn a new tab/pane in `< 1 ms` |
| `active_ptys == 0`, `attached_clients == 0` | **Idle Grace Timer -> Auto-Reap** | Exits cleanly after `idle_exit_grace_ms` (default `30,000 ms` in production; `0 ms` with `--exit-when-empty`), unlinking `mux.sock` / closing Named Pipe and releasing singleton lock |
| `--ephemeral` (CTest / one-shot embedded mode) | **Auto-Reap on `attached_clients == 0`** after `idle_ms` | Guarantees **zero leaked background processes** even if a test runner crashes (`SIGKILL` / broken pipe) |

---

## 7. Experimental Validation & Measured Benchmark Data (`TERMINA-19`)

To validate `KMUX v1` empirically against the real Pure-Kova `kova_terminal` engine, we built and registered an out-of-process dual-role experimental probe:

- **Source**: `tests/mux_probe/mux_attach_detach_probe.cpp` (`1,407` LOC, C++20/C11, zero external dependencies, `#if defined(_WIN32)` Named Pipe + explicit Owner-SID `DACL` / `#else` `0600` POSIX `AF_UNIX` UDS + `SO_PEERCRED` / `getpeereid`).
- **CTest Target**: `kova_terminal_mux_probe_tests` in `CMakeLists.txt`.

### 7.1 End-to-End Scenarios Verified by `kova_terminal_mux_probe_tests`

1. **Protocol & Auth Negative Matrix**: Verifies out-of-process rejection of unsupported protocol versions (`KMUX_ERR_VERSION_MISMATCH`) and invalid capability tokens (`KMUX_ERR_AUTH_FAILED`).
2. **Client #1 Cold Attach & Active-First Hydration**: Spawns child `--daemon` holding a live `kova_vt_session_t*` (`120×36`) pre-populated with **`10,000` logical lines (`10,095` wrapped physical rows)** of ANSI TrueColor + CJK (`中文终端持久化测试`) scrollback; attaches Client #1, hydrates active screen (`sb_rows = 0` KVTS slice), performs live interactive VT echo (`LIVE_VT_DELTA`), and detaches cleanly.
3. **Detached Server-Side Flood & Ring-Overflow Coalescing**: While **zero clients are attached**, drives **`544 KiB` of raw flood output** (exceeding the `256 KiB` delta ring by `> 2×`) plus `500` additional TrueColor/CJK lines (`total = 15,142` physical scrollback rows), forcing `KMUX_FLAG_BACKPRESSURE_RESYNC`.
4. **Client #2 Re-Attach (`< 50 ms` First Paint) + Credit-Paced Background Scrollback**: Client #2 connects from scratch, receives `KMUX_MSG_ACTIVE_HYDRATE` (`KMUX_FLAG_BACKPRESSURE_RESYNC | KMUX_FLAG_HAS_MORE_HISTORY`), verifies immediate interactive readiness, then streams all **`15,142` scrollback rows** across `30` credit-paced `512`-row `KMUX_MSG_HISTORY_CHUNK` frames (window = `2` credits) into `kova_vt_snapshot_restore_history`.
5. **100% Bit-Exact Screen & History Parity**: Asserts `64-bit FNV-1a` digest equality across all `4,320` active `VtCellC` cells (codepoints, flags, 24-bit TrueColor fg/bg, wide CJK continuation flags), cursor coordinates, window title (`OSC 2`), terminal modes (`DECCKM`, `BracketedPaste`, `FocusReporting`, `Mouse SGR 1006`), and row-by-row UTF-8 content from oldest row `0` (`BOOT_LINE_00000`) through detached row `15,141` (`DETACHED_BURST_0499`).
6. **Abrupt Pipe Drop & Orphan Auto-Reap**: Spawns a second `--daemon --idle-ms 160`, abruptly drops the client socket without `DETACH_REQ` or `SHUTDOWN_REQ`, and verifies deterministic daemon self-reap with exit code `0` and zero orphan processes.

### 7.2 Measured Benchmark Results (5 Consecutive Out-of-Process Trials)

- **Environment**: Windows 11 x64 (`AMD Ryzen 7 4800H`, `clang-cl` 23.1.6 Release `-O2`, Pure-Kova `dev/0.4.6` `kova_terminal`, `win32_named_pipe_owner_dacl` transport, `120×36` viewport, `15,142` physical scrollback rows).

| Phase / Metric | P50 | P95 | Min – Max | Wire Payload | Target Gate / Baseline Comparison |
| :--- | :---: | :---: | :---: | :---: | :--- |
| **Client #1 IPC Connect + Token Auth** (incl. cold daemon startup sync) | **`15.365 ms`** | `15.771 ms` | `0.209 – 15.771 ms` | `48 B` | Warm pipe connect = **`0.209 ms`** |
| **Client #1 `ACTIVE_HYDRATE` First Paint** (`120×36`, `10,095` sb rows on server) | **`3.464 ms`** | **`4.254 ms`** | `3.214 – 4.254 ms` | **`69,272 B`** (`67.65 KiB`) | **`14.4×` faster than `< 50.0 ms` gate** (PASS) |
| **Client #2 IPC Connect + Token Auth** | **`13.242 ms`** | `15.240 ms` | `11.282 – 15.240 ms` | `48 B` | Full Owner-SID DACL + PID check + token handshake |
| **Client #2 `ACTIVE_HYDRATE` Post-Flood Resync** (after detached `544 KiB` burst) | **`5.585 ms`** | **`5.842 ms`** | `5.324 – 5.842 ms` | **`69,272 B`** (`67.65 KiB`) | **`8.9×` faster than `< 50.0 ms` gate** (PASS) |
| **Client #2 Background Scrollback Stream** (`15,142` rows, `30 × 512`-row chunks, window=2) | **`24.073 ms`** | **`25.422 ms`** | `23.489 – 25.422 ms` | **`1,507,472 B`** (`1.44 MiB`) | **`~0.80 ms/chunk`** (`630,000 rows/sec` background throughput) |
| **Scrollback Wire Payload Efficiency** (`15,142` rows × `120` cols) | **`19.29×` smaller** | — | — | **`1.44 MiB` vs `27.73 MiB`** | Compact Arena UTF-8 + `SparseStyleSpan` vs raw `16 B` `VtCellC` (prior to any LZ4/zstd!) |
| **Abrupt-Disconnect Orphan Auto-Reap** (`--idle-ms 160`) | **`175.338 ms`** | `176.866 ms` | `174.020 – 176.866 ms` | `0 B` | **`+15.3 ms` timer precision**, **0 orphan daemons** |

---

## 8. Phased Production Rollout Roadmap (`TERMINA-20`)

`TERMINA-20` should execute in four incremental, independently verifiable commits:

1. **Step 1 — Native KVTS Active/Chunk Export & `KMUX_EXT_STATE_V1` in `x/terminal/core/vt_engine.kova`**:
   - Add direct `vt_snapshot_serialize_active_only_obj` (emitting the `69,160 B` `sb_rows=0` slice in O(grid) without allocating the multi-MB history buffer first) and `vt_snapshot_serialize_history_range_obj(start_row, max_rows)`.
   - Implement `KMUX_EXT_STATE_V1` TLV serialization/restoration (`alternate` plane, full `DEC` modes, `OSC 8` table, `OSC 133` `CommandBlockRaw[]`, `KittyImageRaw` manifest) and `ScrollbackStore::prepend_chunk` for newest-to-oldest hydration.
2. **Step 2 — Cross-Platform `mux_ipc_pal.c` (`include/kova/pal/kova_mux_ipc_pal.h`)**:
   - Extract the probe's hardened Win32 Owner-SID Named Pipe (`FILE_FLAG_FIRST_PIPE_INSTANCE | PIPE_REJECT_REMOTE_CLIENTS` + `BCryptGenRandom`) and POSIX `0600` UDS (`SO_PEERCRED` / `getpeereid`) into a ~350-LOC C11 PAL with non-blocking poll/IOCP readiness.
3. **Step 3 — Headless Local `kova-muxd` & Workbench Re-Attach Integration**:
   - Ship `kova-muxd` managing multi-workspace / multi-pane `PtyActor` + `VtSessionObj` instances with the 3-lane scheduler (`P0/P1/P2`), `256 KiB` delta ring, `512 KiB` slow-client resync watermark, and `30 s` empty-daemon auto-reap.
   - Wire `kova-terminal` local tabs to auto-spawn/re-attach to `kova-muxd` on startup with graceful fallback to in-process `PtyActor` if disabled via config.
4. **Step 4 — Remote Single-Binary `kova-mux-agent` over `TERMINA-18` OpenSSH**:
   - Build static `kova-mux-agent` (`linux-x86_64`, `linux-aarch64`, `darwin`), bootstrap over `ssh -T ... kova-mux-agent --attach-stdio` using `TERMINA-18` `SshLaunchSpec` + `kova-ssh-askpass`, add `3 s` `PING/PONG` dead-tunnel detection + exponential-backoff auto-reconnect, and fall back transparently to `TERMINA-18` Raw SSH PTY when remote execution is unavailable.

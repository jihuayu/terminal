# Terminal architecture

[Migration map](docs/migration-map.md) · [Architecture decision](https://linear.app/jihuayu/document/01terrim-kova-ui-总体架构依赖方向与渐进迁移-adr-875ed1594b8f) · [TERMINA-59](https://linear.app/jihuayu/issue/TERMINA-59)

This document sets the destination for new code. The migration map traces what the desktop executable actually calls today.

## Ownership and dependency direction

| Owner | Holds and does | May use |
| --- | --- | --- |
| VT core | Byte parser, screen grids, terminal width, cursor, modes, protocol replies and ordered effects | Value types, byte buffers and portable text primitives |
| Transport | Local PTY or ConPTY, remote SSH or Mux, partial reads and writes, exit | Narrow system interfaces and transport contracts |
| Session | Single writer for VT state, history, ordered events, input and resize authority | Core, transport interface and task lifetime |
| Viewport | Per-view selection, search, scroll anchor, preedit projection | Immutable session snapshots and geometry |
| TerminalView and renderer | Cell batches, SGR, cursor, Powerline geometry, image anchors, per-view caches | Viewport, decoration values, public UI components and surfaces |
| Workbench | Session binding to panes, commands, focus policy, host and Agent integrations | Application services, TerminalView and public UI |
| Kova UI | Native windows, input, IME, clipboard, fonts, presentation, layout, virtual lists and accessibility | Its own platform backends and foundation packages |
| Foundation packages | Process, file, bytes, text and codec primitives | Lower-level portable interfaces |

Keep VT and session buildable without graphics, Workbench or Agent support. A renderer receives immutable decorations. It cannot import a Workbench mode. An Agent adapter subscribes to bounded protocol effects and requests replies through typed session commands. The composition root selects adapters. Switching them off leaves a working local terminal.

Only consume exported Kova UI packages and build targets. Keep native window handles, private UI structs, GPU calls, pixel format conversion and event pumps inside Kova UI. Treat direct imports of UI internals, copied ABI declarations, private source links and application-owned host implementations as migration debt. Platform calls needed for PTY, IPC or plugin ABI belong to those specific adapters and grant no window access.

## One session, many views

1. Bind each pane to a view and each view to a session. Distinguish session identity from its generation on restart. Give the writable view an ownership epoch. Mirrors only observe, crop or scale. Only the size owner may request a grid resize. Recompute on font, scale, padding or bounds changes and skip unchanged row and column counts.
2. Process transport bytes serially per session. Apply bounded read budgets and high/low watermarks across sessions. Backpressure the transport when necessary. UI, plugin and archive callbacks must never run inline on this path. Report any unrecoverable gap explicitly.
3. Publish session ID, generation, revision, geometry, dirty rows, scroll delta, cursor and immutable row references. Bound outstanding references. Release them on frame retirement, replacement or detachment. Coalesce visual revisions and refresh from a full snapshot when deltas no longer apply. Hidden views consume no frame slots. Keep exits and approvals recoverable by sequence number.
4. Route composition events to the focused input client. Dispatch unconsumed shortcuts and encode remaining input exactly once. Check the original view, session generation and ownership epoch on asynchronous completion. A late paste cannot follow focus into another pane.
5. Closing a view releases capture, subscriptions, leases and graphics resources. Last-view policy may retain the process, prompt or detach a persistent session. Explicit termination drains remaining output and observes exit before releasing transport and state. Plain SSH cannot assume Mux persistence.

## How to move a capability upstream

Capture an application failure and baseline. Strip terminal semantics and reproduce it in a standalone UI example, such as a log grid beside a native input. Implement and test the public API in Kova UI without a Terminal dependency. Record a compatible SDK and UI revision. Switch the application, compare the same workload and remove the superseded code and debt entries. Roll back using a previously verified application and SDK pair. If a backend lacks support, return a specific error or expose a usable fallback.

Reserve protocol-specific behavior for Terminal. For example, UI supplies clipboard data and text events. Terminal owns bracketed paste and VT encoding. UI handles dock geometry and keyboard navigation. Workbench owns session binding and close policy. Evaluate primitives useful without a GUI separately in the deferred foundation backlog.

## Checks before review

Run from the repository root with Python 3, independently of the Kova toolchain.

```sh
python3 scripts/check_architecture.py
python3 scripts/test_architecture.py
```

Review [policy](scripts/architecture-policy.json) and [existing edges](scripts/architecture-debt.tsv) with the [migration map](docs/migration-map.md). Remove allowances as dependencies disappear. Never expand the baseline to make a failing check pass. Static checks cover recognizable source and build dependencies. Review lifetime, threading, indirect calls and actual backend behavior separately.

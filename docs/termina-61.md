# VT and Session ownership

The core consumes bytes and emits screen state and a pending reply queue.
A single serialized owner calls session_attach with the process and VT handles
and uses the same Transport for all operations. No reentrant calls are allowed.
The VT owns both planes and its history arena for the lifetime of that session.
Raw pointers to them are borrowed until the next feed, resize or close.
The desktop facade attaches View scratch and protocol services to a fresh VT.
KMUX attaches protocol services only. Neither service is required for replay.
Without a transfer service the core rejects external file transfers.
Transfer services must allocate result buffers with the C allocator.

session_detach clears the handle before transport close and returns the VT once.
The facade releases draw scratch and protocol tables, then destroys the VT and
frees the empty handle. A second detach is safe while the handle is alive.
An ABI caller must never use an already freed pointer. Explicit generation
tokens for delayed external callers are still outstanding.

## Reproduction

Tested from terminal a5e464d with Kova c553379 and UI f02c90d on Linux x64.
Resolve the project's existing deps/kova-ui path for the package loader.

```sh
kova check x/terminal/core/vt_engine.kova
kova check x/terminal/session/session.kova
kova build tests/headless_session/main.kova -o build/test_headless
build/test_headless
python3 scripts/check_terminal_abi.py --base 4857aaf --list
python3 scripts/check_architecture.py --base a5e464d
python3 scripts/test_architecture.py
```

- Static checks. 336 to 318 distinct debt entries. 380 export signatures
  retained, 333 with local references. Unknown external consumers remain supported.
- Headless Linux binary. One-byte chunks and 31 seeded partitions compare
  identical primary snapshots including history, alternate cells, cursors and
  DSR bytes before and after resize. A fake transport reports process exit
  before delivering its final byte, writes one byte at a time and closes once.
  The old actor could report exit before reading this byte. The fixture fills
  enough history for a taller resized viewport to consume one line.
- Desktop and real PTY. Pending. Kova 0.5 rejects existing lowercase C ABI
  declarations in the UI dependency and internal runtime imports in Agent.
  Signature checks cannot establish runtime ABI parity. No graphics performance
  or cross-platform measurements are claimed.

Roll back the entire extraction commit together. No persisted grid format
migration is required. Recompute the architecture inventory after a revert.

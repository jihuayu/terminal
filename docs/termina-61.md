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
Every compatible VT receives a nonzero process generation from an atomic
counter. The actor, View scratch and protocol ports carry that generation.
A bare headless caller supplies a fresh nonzero generation at attach time.
The same VT cannot be attached twice. Restart with a new VT and generation.

For delayed operations capture session_generation(actor) while the owner is
alive. At completion resolve the current owner through the application's
session ID and pass that live actor and the saved generation to session_write,
session_resize, session_pump, session_flush_vt_replies, session_has_exited or
session_detach. A mismatch fails before transport access. Legacy synchronous
C calls take their generation from the current actor. They cannot authenticate
delayed calls by themselves. Never retain or submit a freed pointer.

## Reproduction

Terminal comparison base 4857aaf. Tested on Linux x64 with Kova 0.5.0-breaking.
Resolve the project's existing deps/kova-ui path for the package loader.

```sh
kova check x/terminal/core/vt_engine.kova
kova check x/terminal/session/session.kova
mkdir -p build
kova build tests/headless_session/main.kova -o build/test_headless
build/test_headless
python3 scripts/test_headless_abi.py
python3 scripts/check_terminal_abi.py --base "$(git merge-base origin/main HEAD)" --list
python3 scripts/check_architecture.py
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
  Tests submit stale generation 41 to generation 42 and verify that neither
  transport counters nor grid size change. The replacement still closes once.
- Linux C ABI. The test builds a shared object from the four exact production
  feed, resize, reply drain and snapshot exports with only Core and Session.
  Python ctypes compares replies and serialized state after direct Kova calls
  and C calls. Session creation and destruction use a headless test harness.
- Linux real PTY. Run bash scripts/test_session_linux.sh with the path
  to the system PAL archive, or build the existing kova_ui_sys_pal_static
  target first. The real shell test passed 100 consecutive runs with the
  generation guard enabled. It verifies a TTY, resize, write, a result
  marker in VT cells, exit 7, zero dropped bytes and idempotent detach.
  Locally the archive was compiled with cc and ar. CI uses the CMake target.
- Desktop. The C ABI bridge and command entry point passed Kova check with
  compiler c553379 and UI from kova-pl/ui#219. No native presentation,
  graphics performance or cross-platform measurements are claimed.

Roll back the extraction and generation commits together. No persisted grid format
migration is required. Recompute the architecture inventory after a revert.

# Kova Terminal v2

[`TerminalPipeline`](x/terminal/app/pipeline.kova) connects a VT session to the
workbench in Kova 0.5. The standalone command mounts the workbench, renders a
headless frame, and exits. Hosts can supply an owned PTY to the pipeline.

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

Use a matching Kova 0.5 compiler and [kova-pl/ui](https://github.com/kova-pl/ui)
checkout in `deps/kova-ui`, or set `KOVA_UI_DIR`. CMake configures the public
package links. Set `KOVA_BIN` to override the compiler on PATH.

```sh
bash scripts/test.sh
python3 scripts/check_terminal_layers.py
kova run cmd/kova_terminal/main.kova
kova test --sanitize=mem tests/test_terminal_v2_e2e_pipeline.kova
ctest --test-dir build -L v2 --output-on-failure
```

On Windows use `pwsh scripts/test.ps1`. Both build scripts run CTest,
including all eight memory-sanitized v2 suites.

| Tier | Coverage |
| --- | --- |
| L1 | VT, input, metrics, mux, SSH and DataLens behavior |
| L2 | Workbench state, key routing, semantic locators and accessibility |
| L3 | Offscreen frame checksums, damage and capture provenance |
| L4 | Pipeline continuity across PathA refresh, CLI smoke and platform PTY tests |

The pipeline test uses an in-memory PTY sink. The POSIX suites exercise real
PTYs. Run `bash scripts/run_visual_report.sh` after building for SVG previews,
VT replay files, a Markdown summary (`report.md`), and a self-contained
interactive HTML test report (`report.html`, embedding live CTest results,
2560×1600@2x benchmarks, static gate checks, and 2x Retina desktop captures).

# Terminal VT Golden Corpora (`TERMINA-23`)

Curated deterministic VT byte-stream fixtures for golden screen/cursor/checksum
verification and chunk-split invariance testing (`tests/conformance/test_vt_chunk_invariance_and_corpora.cpp`).

## File Format (`*.vt.esc`)
- Pure UTF-8 with LF line endings (0 CRLF) for clean cross-platform git diffs.
- Lines starting with `#` are comments; literal newlines in the `.vt.esc` file are
  ignored formatting separators.
- Escape tokens decode byte-for-byte into the raw PTY byte stream:
  - `\xHH` -> raw byte `0xHH`
  - `\r` -> `0x0D` (CR), `\n` -> `0x0A` (LF), `\t` -> `0x09` (TAB), `\\` -> `\`
  - All other UTF-8 bytes pass through verbatim.

## Fixtures
| Fixture | Grid | Coverage |
|---|---|---|
| `vttest_core.vt.esc` | 80x24 | Cursor movement, wrap, tabs, ED/EL, SGR 16/256/RGB, VT102 IL/DL/ICH/DCH, DECSC/DECRC, alt-screen |
| `zsh_line_edit.vt.esc` | 80x24 | OSC 7 CWD, OSC 133 prompt/command lifecycle, autosuggestion preview + cursor-left redraw, CJK edit |
| `neovim_tui.vt.esc` | 80x24 | Alt-screen, DECCKM, SGR 1006, bracketed paste, DEC 2026 sync, TrueColor statusline, floating box + CJK/Emoji |
| `tmux_multipane.vt.esc` | 80x24 | Box-drawing multi-pane split, DECSTBM scroll region redraws, TrueColor bottom status bar |
| `less_pager.vt.esc` | 80x24 | Alt-screen forward/backward paging, reverse search highlight, clean primary screen restore |
| `btop_dashboard.vt.esc` | 80x24 | TrueColor RGB header, Unicode Braille graphs (`U+2800..U+28FF`), block meters, CJK process rows |

## Golden Checksums (`manifest.txt`)
Each fixture's FNV-1a 64-bit checksums (`screen_fnv64`, `scrollback_fnv64`,
`state_fnv64`) and final cursor/mode state are pinned in `manifest.txt` and
verified across whole-buffer, 1-byte-at-a-time, and PRNG random `1..67`-byte
chunk feeds.

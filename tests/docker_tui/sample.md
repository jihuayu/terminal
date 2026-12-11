# Kova Terminal — Linux TUI Visual Showcase

> **100% Pure-Kova VT Engine & GPU Renderer** running real Linux TUIs inside an isolated Docker lab container.

## Protocol & Unicode Matrix

| Subsystem | Protocol / Standard | Visual Sample | Status |
| :--- | :--- | :--- | :---: |
| **TrueColor & SGR** | 24-bit RGB, Undercurl `4:3`, Overline | `ESC[4:3;58:2::255:85:85m` | PASS |
| **CJK & Wide Glyphs** | East Asian Width (`wcwidth = 2`) | 中文渲染 · 日本語 · 한국어 | PASS |
| **Color Emoji & ZWJ** | UAX #29 Grapheme Clusters | 🚀 🔥 ✨ 👨‍👩‍👧‍👦 🧑‍💻 🇨🇳 | PASS |
| **Inline Graphics** | Kitty `APC G` & iTerm2 `OSC 1337` | Pure-Kova PNG/zlib decoder | PASS |
| **Multiplexing** | Alternate Screen + Scroll-Blit | `tmux` multi-pane split | PASS |

## Architecture Highlights

- **Zero third-party DLLs** on Windows (`kova-terminal.exe` standalone single-EXE).
- **Thin C11 PAL** (`<= 450` LOC per OS wrapper) with core VT, PNG/zlib, SSH broker, and KMUX logic in Pure Kova.
- **Synchronized Output (`DEC 2026`)** eliminates mid-frame tearing in fast TUIs like `neovim`, `btop`, and `tmux`.

## Sample Pure-Kova Code

```rust
// Pure-Kova zero-allocation VT cell packing (16 bytes per cell)
pub fn pack_truecolor_rgb(r: u8, g: u8, b: u8) -> u32 {
    return ((r as u32) << 16) | ((g as u32) << 8) | (b as u32)
}
```

---

*Captured via `scripts/run_docker_tui_visual` (manual opt-in showcase, disabled by default in CI).*

# TERMINA-65：统一公开输入到 VT 编码，修复长粘贴与焦点竞态

## 1. 源版本锁定与回滚点
- `jihuayu/terminal` 基线（回滚点）：`feat/termina-39-bare-terminal-perf-baseline` (`be192385760a2712dceb7088a44e4474a3cff6e7`)
- `kova-pl/ui` 源版本：`34ad2dc287b667ab137f1f4c183ef27e5393e10b`
- `kova-pl/kova` 编译器源版本：`c553379fedce012616b94531eed01b7945a6a616` (`kova 0.5.0-breaking`, sha256 `9d603c94f306a626f90c0daee85d32a785aa491baa2565b679ac4135b3498b07`)

## 2. 核心变更与架构债务收敛
1. **公开 `x.ui` 键码 1:1 对齐与单一编码入口**：`x/terminal/core/input_encoder.kova` 中 `KEY_F1..KEY_F12` 对齐至 `0x11000e..0x110019`（消除旧 Win32 `VK_PRIOR/VK_NEXT/VK_HOME/VK_END` 与 `F1..F4` 键码冲突），旧 `v0` 键码仅在显式兼容入口 `legacy_v0_keycode_to_canonical` 转换；`kova_vt_session_encode_key` 与 `kova_terminal_encode_key` 统一委托 `encode_kitty_or_legacy_key`；新增 `PublicTerminalInputAdapter` 消费公开 `x.ui.{KeyEvent, CompositionEvent, ImeCandidateAnchor}`，零 `ev.b` 与 Win32 `VK_*` 分支。
2. **单次异步剪贴板读取、焦点租约围栏与无 NUL 分块流式粘贴**：实现 `ChunkedPasteStreamer` 与 `AsyncTerminalPasteController`，单次异步读取并在提交前二次校验 `(session_id, view_id, focus_epoch)`；按 UTF-8 码点边界分块，修复 `kova_terminal_encode_paste` 结尾 C `NUL` 覆盖尾字节缺陷；超限首字节前拒绝（0 字节泄漏），中途切焦点或取消严格在原会话补齐 `\x1b[201~`。
3. **移除 Workbench 剪贴板直调**：从 `vi_hints_mode.kova` 与 `command_editor_blocks.kova` 移除 `clipboard_pal` 导入与直调。架构债务从 **`315 edges / 759 occurrences`** 降至 **`312 edges / 743 occurrences`**。

## 3. 复现命令与模型 / 无头 / 原生证据分列
```bash
env -u BASH_ENV python3 scripts/toolchain.py verify
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main
/tmp/kova-bin/test_termina65
/tmp/kova-bin/test_input_encoder_ctest
/tmp/kova-bin/test_command_editor
```
- **模型级证据**：`test_host_input_translation`、`test_public_input_to_pty_matrix`（DECCKM 方向键、F1/Home/PgUp 零冲突、Kitty 按住/重复/释放、中文 IME 预编辑与候选框 2x 单次缩放、AltGr `@`/`€`、失焦清理）。
- **无头级证据**：`test_async_paste_boundaries_and_focus_races`（`65535`/`65536`/`65537` 字节、`1 MiB`、跨界 4 字节 Emoji `🚀`、部分写与 `EAGAIN` 背压、超限首字节前拒绝、慢读取后切会话 0 字节泄漏、中途切会话/取消原会话收尾 `\x1b[201~`）+ `test_input_encoder_ctest` + `test_command_editor`（4/4）。
- **原生 OS PTY 证据**：`test_live_os_pty_64k_boundary_paste` 通过真实 Linux `openpty` 子进程端到端传输并回读 `65,553` 字节跨 64 KiB 内核缓冲边界粘贴，逐字节 100% 一致。

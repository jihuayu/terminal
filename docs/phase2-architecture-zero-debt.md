# Phase-2 架构债务全面清零工程总结（`0 distinct legacy edges, 0 occurrences`）

## 1. 背景与目标

在 Phase-1 完成 `ui-private` / `ui-core` 边界收敛后，`scripts/architecture-debt.tsv` 仍残留 **3 类规则、25 个文件、201 条独立架构债务边（543 处符号引用）**：

| 债务类别 | 清零前独立边数 | 清零前总引用数 | 涉及文件范围 | 清零后状态 |
| --- | ---: | ---: | --- | --- |
| `clipboard` | 24 | 51 | `clipboard_pal.kova`、`c_abi_exports.kova`、`vt_test_abi.kova` 及 4 个测试套件 | **`0 edges, 0 occurrences`** |
| `native-host` | 38 | 90 | `vt_test_abi.kova`、`cmd/kova_terminal_report`、`bench_terminal_warp` 及 16 个测试套件 | **`0 edges, 0 occurrences`** |
| `render` | 139 | 402 | `batch_renderer.kova`、`rich_sgr_decorations.kova`、`vt_test_abi.kova`、报告/基准及 16 个测试套件 | **`0 edges, 0 occurrences`** |
| **合计** | **201** | **543** | **全仓 25 个文件** | **`0 edges, 0 occurrences`** |

本轮改造在不修改任何架构检查脚本/策略配置（`scripts/check_architecture.py`、`scripts/architecture-policy.json`、`scripts/test_architecture.py`、`scripts/check_terminal_abi.py`）、不新增任何 C/C++/ObjC 文件、且 **100% 保持 380 个冻结 C11 ABI 导出符号签名零破坏**的前提下，将 `scripts/architecture-debt.tsv` 彻底清零。

## 2. 三大子系统架构收口设计

### 2.1 `clipboard` 债务清零：公共 `x.ui` 异步/信封传输桥接（`x/terminal/view/transfer_bridge.kova`）

1. **隔离层（`x/terminal/pal/clipboard_pal.kova`）瘦身**：
   - 移除全部直接 OS 剪贴板 FFI 与外部子进程调用（Win32 `OpenClipboard` / `GetClipboardData` / `SetClipboardData`、macOS `pbcopy` / `pbpaste`、Linux `wl-copy` / `xclip` 及 `pal_clipboard_*` 旧符号）。
   - 仅保留符合 `POLICY["isolated"]` 规范（零 `x.ui` 依赖）的进程级线程安全传输槽原语（`pal_transfer_slot_read` / `pal_transfer_slot_write`，支持最大 `64 MiB` 容量）与宿主环境探测（`KOVA_CLIPBOARD_MEMORY_ONLY=1`）。
2. **公共 `x.ui` 传输适配器（`x/terminal/view/transfer_bridge.kova`）**：
   - 统一通过 `x.ui.{AsyncClipboardService, ClipboardBackendMode, ClipboardReadSpec, MAX_CLIPBOARD_LIMIT_BYTES, MIME_TEXT, Transfer, TransferData, TransferFormat, TransferItem}` 完成剪贴板读写与快照校验。
   - 当 `KOVA_CLIPBOARD_MEMORY_ONLY=1` 时启用 `ClipboardBackendMode.ExplicitMemoryTest`（通过 `seed_memory_test_data` + `begin_read` + `pump_memory_test` + `poll_snapshot` 生成不可变快照），与 `ClipboardBackendMode.NativeHost` 严格隔离，绝不掩盖宿主错误。
   - 显式将 `ClipboardReadSpec.max_bytes` 设为 `MAX_CLIPBOARD_LIMIT_BYTES`（`67,108,864` 字节），配合 `ChunkedPasteStreamer`（`TERMINA-65`）与 `kova_vt_session_paste_clipboard_encoded` 尺寸探测，确保 `> 64 KiB` 载荷在剔除内嵌 `NUL`/`ESC` 后完整保留起始 `\x1b[200~` 与闭合 `\x1b[201~` 标记。
3. **C11 ABI 零破坏兼容（`x/terminal/ffi/c_abi_exports.kova`）**：
   - 通过 `@export("kova_terminal_clipboard_*")` 与 `@export("kova_pal_clipboard_*")` 导出别名将既有 C ABI 符号路由至 `transfer_bridge`，保持 `380` 个导出符号名称、参数与返回类型 100% 一致。

### 2.2 `native-host` 与 `render` 债务清零：公共 `x.ui` 离屏表面与 `Painter`/`RenderTape` 网格光栅引擎（`x/terminal/view/offscreen_surface.kova`）

1. **根因剖析**：
   - 全仓 `38` 条 `native-host` 债务边与 `19` 个测试/报告文件中的 `render` 债务边，均源于离屏测试为构造 `kova_gpu_device_create_for_host` 而创建虚拟 `kova_ui_host_create` 句柄；生产渲染层仅 `batch_renderer.kova` 与 `rich_sgr_decorations.kova` 残留 `kova_pal_{mono_font,draw_mono_grid,scroll_blit_mono_grid}_*` 及 `kova_render_2d_fill_rounded_rect`。
2. **纯 Kova `@repr(c)` 跨编译单元离屏渲染引擎（`offscreen_surface.kova` + `offscreen_typed.kova`）**：
   - **字体度量与缓存**：通过公共 `x.ui.FontInstance`（`FontSpec`）解析等宽网格度量（`cell_w_px`、`cell_h_px`、`baseline_px`），维护 O(1) ASCII 4 样式直接表与开放寻址码点/UAX #29 字素簇哈希表（`alpha_slab` 与 `color_slab` 双缓存池）。
   - **真实字形与多色 Emoji 光栅化**：字形缓存未命中时通过公共 `x.ui.paint.emit_draw_text_to_tape` 录制 Pango/Cairo `RenderTape`（含粗体水平增重与斜体基线仿射倾斜 `OP_TRANSFORM`）提取精确 `bearing_x` / `bearing_y` Alpha 字模；针对 Emoji / ZWJ / 国旗 / 肤色簇通过公共 `x.ui.paint.{Painter, Paint, RRect}` 录制多色抗锯齿矢量图元并写入 RGBA8 `color_slab`。
   - **O(1) 环形行映射滚动（`RingRowMap`）与 SDF 圆角矩形**：完整实现虚拟环形行滚动（`public_scroll_blit_mono_grid_to_texture`）、行级脏位图局部重绘、三层背景 Span（背景/选区/光标/Sticky Header/Quick Hints 徽章/Visual Bell 衰减条）、Kitty 行内图像缩放混合及 `BoundedSurfacePresenter` 容量校验，保证增量滚动与全量重绘字节级一致（`memcmp == 0`）。
   - **跨 C-ABI 零名义类型冲突**：`offscreen_surface.kova` 对外暴露原始标量纹理槽接口且不依赖 `x.terminal.core.raw_mem`，使自带本地 `@repr(c)` 结构体的 C-ABI 测试套件与内部视图渲染器共享同一套底层句柄布局而无任何重复类型定义。

## 3. 验证结果与门禁核对

1. **架构与 ABI 门禁**：
   - `python3 scripts/test_architecture.py`：`Ran 8 tests ... OK`
   - `python3 scripts/check_architecture.py`：`Architecture: 0 distinct legacy edges, 0 occurrences`（退出码 `0`）
   - `python3 scripts/check_architecture.py --base feat/termina-45-phase1-release-regression`：`Architecture: 0 distinct legacy edges, 0 occurrences`（单调递减，退出码 `0`）
   - `python3 scripts/check_terminal_abi.py --base main`：`380 exports`（0 新增/删除/签名变更，退出码 `0`）
2. **编译器全量语义检查与原生二进制实跑验证**：
   - 修改及关联的全部 `.kova` 模块均通过 `/tmp/kova-bin/kova-flock check`。
   - `c_abi_exports.kova` 静态库（`--emit-obj --export-only --release`）编译通过，无任何遗留 GPU/Host/Clipboard 私有未定义符号。
   - 实跑原生测试与报告二进制验证通过：剪贴板与 `> 64 KiB`（72 KiB）Bracketed Paste / `ChunkedPasteStreamer`（默认模式与 `KOVA_CLIPBOARD_MEMORY_ONLY=1`）、命令编辑器多行复制剪切粘贴、多字体 CJK + 彩色 Emoji + 1.0x/2.0x HiDPI 像素回读、Rich SGR 4:1..4:5 彩色波浪/双线/点虚线下划线与 SGR 8 隐藏零泄漏、Vi Copy + Quick Hints 琥珀徽章零残留、Scroll-Blit 环形滚动 `memcmp == 0` 像素一致性与 Kitty PNG / Visual Bell 平滑衰减，以及 `kova_terminal_report` 6/6 视觉检查点与 `--phase1-out-dir` 3/3 Pure-Kova UI 截图导出全部 PASS。

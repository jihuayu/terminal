# TERMINA-66：TerminalView 迁移公开 Surface 与字体实例，消除整帧回读与全局字体污染

## 1. 背景与目标

在 H00-07（`TERMINA-66`）之前，`TerminalView` 与渲染管线存在以下架构债务与性能瓶颈：

1. **私有自绘节点与整帧回读/整帧颜色重排**：`x/terminal/view/terminal_view.kova` 直接依赖 `kova-pl/ui` 私有包 `x.infra.ui_drawn.DrawSurface`，`grid_renderer.kova` 依赖私有 `x.infra.render.RectF`；旧自绘管线在每帧局部光标闪烁或单行滚动时仍触发整帧回读或整帧 RGBA↔BGRA 字节交换。
2. **进程级全局字体污染与测量/绘制双实例漂移**：`x/terminal/pal/graphics_pal.kova` 通过 `FcConfigParseAndLoadFromMemory` 与 `pango_cairo_font_map_set_default` 修改进程全局 Fontconfig / Pango 默认字体映射以规避 ASCII `#*0-9` 落入彩色 Emoji 字体，不仅污染宿主工作台其余 UI 字体实例，且测量与绘制未能锁定同一 `FontInstance` 的 7 轴缓存键（`family/fallbacks/size_pt/dpi_scale/weight/style/features/policy_generation`）。

本次改造基于 `kova-pl/ui` 公开 SDK（`34ad2dc287b667ab137f1f4c183ef27e5393e10b`）的 `x.ui.{Canvas, CanvasProps, FontInstance, FontSpec, AccessibilityBounds, VirtualAccessNode}` 与 `x.ui.hybrid.{BoundedSurfacePresenter, DamageRectPx, ScrollBlitDesc, FrameReceipt}` 完成全量迁移。

## 2. 核心架构变更

- **公开 `Canvas` 挂载与虚拟无障碍行切片（`x/terminal/view/terminal_view.kova`、`grid_renderer.kova`、`public_surface.kova`）**：
  - 移除 `x.infra.ui_drawn` 与 `x.infra.render` 私有包导入，改为挂载公开 `Canvas(CanvasProps)` 原语，几何边界统一迁移至公开 `x.ui.AccessibilityBounds`。
  - `TerminalPublicSurfacePresenter` 在每次可见帧提交时同步产出 `VisibleRowSemanticSlice` 及 `project_visible_semantics_to_a11y` 虚拟无障碍行节点（`Role.Paragraph`、`role_description = "Terminal Line"`），不为屏幕外历史滚动行构建 UI 节点树。
- **共享 `FontInstance` 控制器与零全局污染字体卫生（`x/terminal/view/public_surface.kova`、`pal/graphics_pal.kova`、`draw_scratch.kova`、`batch_renderer.kova`）**：
  - 彻底退役 `graphics_pal.kova` 中的 `FcConfigParseAndLoadFromMemory` 与 `pango_cairo_font_map_set_default` 全局调用。
  - 新增 `TerminalFontController` 封装公开 `x.ui.FontInstance`，测量（`measure_cluster`）与绘制（`draw_cluster`）共享同一实例、`cache_key` 与 `instance_generation`；通过 `decide_terminal_cluster_columns` 保证无 `VS16` 的 ASCII `#*0-9` 强制走 1 列主等宽层、CJK/Emoji 走 2 列回退层、Powerline/BoxDrawing 走 1 列符号层，且兄弟 UI `FontInstance` 完全隔离。
  - 同字号字体热切换（如 `14.0pt JetBrains Mono -> 14.0pt Iosevka`）自动递增 `instance_generation`、淘汰旧字形缓存、重新推导整数对齐的 `(cols, rows)` 并通知尺寸拥有者。
- **有界 Surface 局部脏区与环形滚动提交（`x/terminal/view/public_surface.kova`、`custom_glyphs.kova`、`core/raw_mem.kova`）**：
  - 基于 `BoundedSurfacePresenter` 实现局部 `DamageRectPx` + `ScrollBlitDesc` 环形滚动提交，正确追踪环形位移后的选区（`was_sel`）、覆盖层（`was_ov`）、Kitty 内联图像锚点（`SurfaceImageAnchor`）、Powerline 自绘 RGBA8 字形（`rasterize_custom_glyph_rgba8_rect`）与光标跨行恢复，跨环形接缝展开后与冷启动整帧重绘达到 **100% 逐像素一致**。
  - 隐藏视图（`set_visible(false)`）严格产出 `0` 帧（`frame_produced == false`）；设备丢失（`DeviceLost`）诚实报错并在 `recover_device()` 后触发 `FullRepaintReason.DeviceRecreated`；视图关闭后拒绝迟到渲染请求（`HybridError.Inactive`）；无合成器时钟的 Headless 后端诚实返回 `FramePresentStatus.Unknown`。

## 3. H01（`TERMINA-39`）三平台与 Headless 对照重放数据

复现二进制：`tests/view/test_public_surface_font.kova`（稳态 32 帧采样）：

| 平台配置 / 负载场景 | 整帧基准字节数 | 迁移后稳态拷贝字节数 (`copy_bytes`) | 带宽下降比例 | 提交耗时 P95 (`us`) | 提交耗时 P99 (`us`) | 呈现状态 (`status`) | 整帧回读 / 整帧重排 |
| :--- | ---: | ---: | ---: | ---: | ---: | :--- | :--- |
| `linux-wayland / single_cursor (160x48@1x)` | `4,177,920 B` | `1,088 B` | `-99.974%` | `51` | `53` | `Presented` | `0 / 0` |
| `win32-dcomp / single_cursor (160x48@1x)` | `4,177,920 B` | `1,088 B` | `-99.974%` | `49` | `49` | `Presented` | `0 / 0` |
| `macos-metal / single_cursor (160x48@1x)` | `4,177,920 B` | `1,088 B` | `-99.974%` | `52` | `54` | `Presented` | `0 / 0` |
| `headless-none / single_cursor (160x48@1x)` | `4,177,920 B` | `1,088 B` | `-99.974%` | `58` | `58` | `Unknown` | `0 / 0` |
| `linux-wayland / grid_update (160x48@1x)` | `4,177,920 B` | `175,168 B` | `-95.807%` | `3,329` | `3,436` | `Presented` | `0 / 0` |
| `win32-dcomp / grid_update (160x48@1x)` | `4,177,920 B` | `175,168 B` | `-95.807%` | `3,265` | `3,331` | `Presented` | `0 / 0` |
| `macos-metal / grid_update (160x48@1x)` | `4,177,920 B` | `175,168 B` | `-95.807%` | `3,249` | `3,265` | `Presented` | `0 / 0` |
| `linux-wayland / scroll_4k (240x80@2x)` | `41,779,200 B` | `1,048,832 B` | `-97.490%` | `19,373` | `19,679` | `Presented` | `0 / 0` |
| `win32-dcomp / scroll_4k (240x80@2x)` | `41,779,200 B` | `1,048,832 B` | `-97.490%` | `19,457` | `19,815` | `Presented` | `0 / 0` |
| `macos-metal / scroll_4k (240x80@2x)` | `41,779,200 B` | `1,048,832 B` | `-97.490%` | `19,733` | `19,917` | `Presented` | `0 / 0` |

## 4. 负例与证据分类

- **模型/Headless 契约验证**：
  - 11 步跨环形缓冲区接缝滚动 + 选区 + 顶部覆盖层 + Powerline 自绘字形 + Kitty 图像锚点 + 光标移动后，与冷启动全量帧逐像素比对 100% 一致，且全程 `readback_count == 0`、`full_color_swizzle_count == 0`。
  - 隐藏态 `present_frame` 负例断言 `!frame_produced && receipt.is_none()`；设备丢失负例断言返回 `Err(HybridError.DeviceLost)` 并在恢复后标记 `FullRepaintReason.DeviceRecreated`；关闭后负例断言返回 `Err(HybridError.Inactive)`；无呈现时钟负例断言 `FramePresentStatus.Unknown`（绝不伪造 `Presented`）。
- **架构债务收敛**：
  - `scripts/architecture-debt.tsv` 移除 `graphics_pal.kova`（`-2 render`）、`grid_renderer.kova`（`-1 ui-private`）与 `terminal_view.kova`（`-1 ui-private`），债务边数由 `312` 单调收敛至 `308`。

## 5. 复现命令与回滚点

```bash
env -u BASH_ENV python3 scripts/toolchain.py verify
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main
kova build tests/view/test_public_surface_font.kova --emit-obj -o build/test_termina66.o
gcc -Wl,--gc-sections /dev/shm/tmp/keel_main_entry.c build/test_termina66.o build/libkova_ui_sys_pal_static.a $(kova print-link-args --emit-obj-runtime) -o /tmp/kova-bin/test_termina66
/tmp/kova-bin/test_termina66
```

- **回滚基线**：`feat/termina-65-unified-input-paste`（`9c7ae10d7c8745dfc5e5a90464902ecc4d858176`）。

# TERMINA-62：[Terrim H00-04] 分离 Viewport 与 Renderer，落实同会话多视图

## 源版本锁定（Two+ Source Revisions）

- `jihuayu/terminal` 基线：`2cd453ad28b967905b4b2f3247bd08b209245c08`（`main`）
- `kova-pl/kova` 编译器/运行时：`c553379fedce012616b94531eed01b7945a6a616`（`kova 0.5.0-breaking`）
- `kova-pl/ui` 公开 UI 树：`c5ebc5e5fda758cef5ddeb07aa8517f1f36fb52b`

## 核心改动摘要

1. **Session 不可变 CoW 快照池（`x/terminal/session/session.kova`）**：
   - 新增 8 槽有界 `SessionSnapshotPoolObj`、`SessionFrameSnapshotC` 与按行引用计数的 `ImmutableRowBufferC`；未变行跨 `revision` 直接零拷贝复用行缓冲，保留中的旧快照在 VT 覆盖同行后保持绝对不可变。
   - 明确 `retain` / `release` 与满池溢出重同步（8 槽全被慢消费者保留时不覆写任何已保留槽位，记录 `full_pool_resync_required` 与 `resync_floor_revision`，释放后一次性追平到最新 `revision`）。
2. **每视图 Renderer 与 Viewport 彻底分离（`x/terminal/view/{draw_scratch,terminal_view,interaction_a11y,batch_renderer}.kova`）**：
   - 将字体实例（`mono_font_ptr` / 字号 / DPI）、批次内存、自定义字形缓存与损伤位图（`presented_row_gens_ptr`、`render_bitset_ptr`）移入每视图独立的 `RendererV2Obj.scratch_ptr`，消除多字号视图共享 `VtSessionObj.view_attachment` 导致的每帧字体销毁重建抖动。
   - 选区、搜索状态、历史逻辑行锚点（`pinned_logical_line_id` + `scroll_offset_lines`）、IME 预编辑（`ime_preedit`）与镜像裁剪/留白投影（`MirrorViewportProjection`）留在每视图 `TerminalViewportState`。
3. **真实会话/字节接入、带 epoch 显式租约与关闭语义解耦（`x/terminal/sdk.kova`）**：
   - 新增 `spawn_instance_with_vt`、`bind_instance_real_session`、`feed_instance_real_bytes`、`pump_instance_transport`，并将旧 `feed_instance_bytes` 明确标注为仅测试模拟计数（`simulation_bytes_fed` 与 `real_bytes_fed` 分离记账）。
   - 只读镜像禁止获取输入租约或提交输入；输入与尺寸所有权采用单调递增 `lease_epoch` 显式租约，焦点切换后旧视图迟到回调被严格拒绝（`stale_callbacks_rejected`）；非尺寸持有视图按会话网格确定性裁剪（`cropped_cols/rows`）或留白（`margin_right_px/bottom_px`）。
   - `close_view` 仅解订阅、归还保留快照并销毁该视图 Renderer；`explicit_detach_session` 与 `explicit_terminate_session` 作为独立命令分离。
   - 同步提供 `sdk_rect` 并删除 `tests/sdk/test_terminal_sdk.kova` 对 `x.infra.render` 的私有依赖及 `scripts/architecture-debt.tsv` 对应豁免行。

## 复现与验证命令

```bash
python3 scripts/toolchain.py verify
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main
deps/terminal-sdk/bin/kova build tests/headless_session/main.kova --link-lib=build/libkova_ui_sys_pal_static.a -o build/test_headless && ./build/test_headless
deps/terminal-sdk/bin/kova build tests/sdk/test_terminal_sdk.kova --link-lib=build/libkova_ui_sys_pal_static.a -o build/test_sdk && ./build/test_sdk
deps/terminal-sdk/bin/kova build tests/real_pty/main.kova --link-lib=build/libkova_ui_sys_pal_static.a -o build/test_real_pty && ./build/test_real_pty
KOVA_BIN=deps/terminal-sdk/bin/kova python3 scripts/test_headless_abi.py
deps/terminal-sdk/bin/kova check x/terminal/ffi/c_abi_exports.kova tests/sdk/test_terminal_sdk_cabi.kova
```

## 失败/负向用例覆盖

- 只读镜像调用 `claim_input_lease` / `submit_input_str_with_lease`：返回 `0` / `false`，`readonly_inputs_denied` 递增，底层会话 `accepted_input_bytes` 零增长。
- 焦点从 `14px` 主视图切换至 `20px` 交互镜像后投递旧 `lease_epoch` 迟到输入或尺寸回调：全部被拒绝（`stale_callbacks_rejected` 递增），PTY 字节流与会话尺寸不被污染。
- 非尺寸租约持有者传入更小/更大窗口矩形：会话 `cols × rows` 保持不变，视图本地计算裁剪列数或正值像素留白。
- 8 槽快照池全部被 pin 期间继续发布第 9 帧：不破坏已保留快照内存，`full_pool_overflow_count == 1`，释放后慢视图收到 `resync = true` 并追平最新 `revision`。

## 前后指标对比

| 指标项 | 改动前（`main` @ `2cd453ad`） | 改动后（`feat/termina-62-viewport-renderer-split`） |
| :--- | :--- | :--- |
| 同会话 `14px` + `20px` 双视图每帧字体重建次数 | 共享单 `view_attachment` 反复销毁重建（2 次/帧） | 每视图独立 `Renderer` 首次创建后 **0 次/帧**（`font_create_count == 1`） |
| `scripts/architecture-debt.tsv` 遗留边 / 出现次数 | `318` 条边 / `762` 处 | **`317` 条边 / `761` 处**（削减 `test_terminal_sdk` `ui-private` 豁免） |
| 冻结 C ABI 导出符号数 | `380` exports | **`380` exports**（零破坏兼容） |
| 100 轮双视图开关后残留 Renderer / 句柄增长 | 无真实会话绑定与快照池隔离 | `live_renderers == 0`（`200/200` 释放），OS FD 增量 `<= 0` |

## 分层验收证据（模型 / 无头 / 原生分列）

- **模型与 SDK 层（Model）**：`./build/test_sdk` 通过，覆盖 `14px` + `20px`（含 `1.25x` HiDPI）三视图同会话挂载、独立选区/搜索/滚动锚点/IME 预编辑、裁剪与留白投影、`close_view` vs `explicit_terminate_session` 及 100 轮槽位与 Renderer 零泄漏复用。
- **无头内核层（Headless）**：`./build/test_headless` 与 `python3 scripts/test_headless_abi.py` 通过，覆盖 32 种子分片回放一致性、8 槽 CoW 未变行指针相等复用、满池重同步及 `session_write_leased` / `session_resize_leased` 旧代次与旧 epoch 拒绝。
- **原生传输与渲染接口层（Native OS PTY & GPU Batch Port）**：`./build/test_real_pty` 在真实 Linux OS PTY（`/bin/sh`）上完成 `14px` + `20px` 双视图并发读写、焦点切换迟到回调丢弃、隐藏期间输出恢复追平及 100 轮动态视图开关 OS 句柄检查；`kova check` 验证 `batch_renderer.kova` 的 `native_gpu_view_renderer_port()` 与 `c_abi_exports.kova` / `test_terminal_sdk_cabi.kova` 类型与 ABI 完整对齐。

## 回滚点

- 基线提交：`2cd453ad28b967905b4b2f3247bd08b209245c08`（回滚命令：`git checkout main && git branch -D feat/termina-62-viewport-renderer-split`）。

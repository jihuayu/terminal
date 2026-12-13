# TERMINA-39 · 建立裸终端对照组与输入到呈现的性能基线（H01）

## 1. 冻结参考环境与两个源版本

- `jihuayu/terminal` 基线：`2cd453ad28b967905b4b2f3247bd08b209245c08`（堆叠于 `feat/termina-41-lazy-plugin-loader` @ `54a449adedcb376306ac0828fab9b436eaf0179d`）
- `kova-pl/kova` 编译器：`c553379fedce012616b94531eed01b7945a6a616`（`kova 0.5.0-breaking (stage1 self-hosted)`）
- `kova-pl/ui` 视图与宿主 SDK：`c5ebc5e5fda758cef5ddeb07aa8517f1f36fb52b`
- **参考硬件与冻结参数**：
  - CPU：`Intel(R) Xeon(R) Platinum 8481C`（Linux x86_64）
  - 刷新率预算：`60 Hz`（帧预算 `16,666,667 ns` = `16.67 ms`）
  - DPI 与字体：常规视图 `1.0x`、4K 滚屏视图 `2.0x`（`3864×2744`，`240×80`）；字体 `JetBrains Mono 14px (8x17 cell)`
  - 确定性回放种子：`0x54455252494d4831`（`"TERRIMH1"`）
  - 旧宿主与多会话限制声明：
    - Linux 旧原生窗口缺失按规范标记为 `legacy_linux_window=unavailable_non_blocking`，不阻塞无头/PTY/其他端采样，同时保留 F01（`benchmarks/bench_terminal_warp.kova` / `benchmarks/compare_terminals.py`）对照兼容。
    - 当前桌面宿主仅挂载单会话（记录为 `desktop_limit=single_session_desktop_only_pending_H05`），待 H05 完成后放行桌面完整多会话采样；30 路独立后台 PTY 压测在真实 OS `openpty` 会话层直接驱动。

## 2. 提交帧与真实呈现分离、端到端关联契约

1. **修复 `frames_presented` 误计（`x/terminal/view/terminal_view.kova`、`x/terminal/sdk.kova`、`cmd/kova_terminal/main.kova`）**：
   - 在 `TerminalFrameSyncState` 中显式拆分 `frames_submitted`、`frames_presented`、`present_failures` 与 `dropped_frames`。
   - `cmd/kova_terminal/main.kova` 仅在 `win != 0` 且 `kova_gpu_texture_readback_rgba` 与 `kova_term_window_present_bgra` 均返回 `true` 时递增 `frames_presented`；失败时递增 `present_failures` 与 `dropped_frames`；`win == 0`（无头模式）仅递增 `frames_submitted`，`frames_presented` 恒为 `0`。
   - `x/terminal/sdk.kova` 在无原生 GPU 交换链目标（`native_gpu_dev_ptr == 0`）的无头/模型路径中仅递增 `frames_submitted`，绝不虚增 `frames_presented`。
2. **五阶段单调时钟关联与分项负载隔离（`x/terminal/telemetry/perf_baseline.kova`）**：
   - 每条采样按 `(input_id, session_id, revision, frame_id)` 关联单调时钟 `key_ns -> write_ns -> pty_echo_ns -> submit_ns -> present_ns` 与呈现来源 `PresentationSource`（缺真实呈现强制标记 `Unknown` 且 `present_ns = 0`）。
   - 严格分桶采集：`single_cursor`（真实 PTY 单键回显与单光标更新）、`grid_update`（`160×48` 整屏网格更新）、`copied_bytes`（`64 KiB` 字节环喂入与滚回吸收）、`long_paste`（真实 PTY `16 KiB` 括号粘贴往返）、`scroll_4k`（`240×80 @ 2x` 4K 单行滚屏与 CoW 行共享投影）。

## 3. 复现命令（含 CI 快速门禁与 10 分钟完整 30 路 PTY 压测）

```bash
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main
deps/terminal-sdk/bin/kova build benchmarks/bare_perf_baseline.kova \
  --system-libs --link-lib=build/libkova_ui_sys_pal_static.a \
  --link-lib=-lutil --link-lib=-ldl --link-lib=-lpthread --link-lib=-lm \
  -o build/bare_perf_baseline

# 15 秒持续采样（150 MiB / 30 路真实 OS PTY @ 10 MiB/s）
./build/bare_perf_baseline --bg-ptys=30 --target-mib-per-sec=10 --duration-sec=15

# 10 分钟完整长稳基线（6,000 MiB / 30 路真实 OS PTY @ 10 MiB/s）
./build/bare_perf_baseline --bg-ptys=30 --target-mib-per-sec=10 --duration-sec=600
```

## 4. 实测性能基线、扩展关闭前后对比与故障门禁证据

### 4.1 冷启动（裸终端对照组 vs 扩展开启组）与会话切换

| 指标项 | 样本数 | P50 (`µs`) | P95 (`µs`) | P99 (`µs`) | 相对开启扩展的变化 |
| --- | --- | --- | --- | --- | --- |
| **裸终端冷启动（关闭 Agent Inbox/检测器 + 关闭动态插件）** | 25 | **`22 µs`** | **`26 µs`** | **`26 µs`** | **较扩展开启组降低 `-285 µs`（`-92.8%`，提速 `13.9×`）** |
| 扩展开启组冷启动（构造 Agent 适配器/Inbox/内置清单 + 注册插件） | 25 | `307 µs` | `338 µs` | `345 µs` | 对照基准 |
| 裸终端双会话 CoW 快照切换（`120×36`） | 200 | **`1 µs`** | **`1 µs`** | **`1 µs`** | O(1) 槽位引用切换 |

### 4.2 五类隔离工作负载（`key -> write -> PTY echo -> submit`）与呈现核账门禁

| 隔离负载 / 门禁项 | 样本数 | P50 (`µs`) | P95 (`µs`) | P99 (`µs`) | 提交帧 / 真实呈现帧 / 失败帧 / 丢帧 |
| --- | --- | --- | --- | --- | --- |
| `single_cursor`（真实 OS PTY 单键写入至回显快照提交） | 40 | **`20 µs`** | **`27 µs`** | **`32 µs`** | `source=Unknown`, `presented=0` |
| `grid_update`（`160×48` 全屏脏行刷新 + CoW 快照发布） | 30 | **`78 µs`** | **`151 µs`** | **`157 µs`** | `source=Unknown`, `presented=0` |
| `scroll_4k`（`240×80 @ 2.0x` 4K 单行滚屏 + CoW 79 行零拷贝复用） | 40 | **`20 µs`** | **`24 µs`** | **`27 µs`** | `source=Unknown`, `presented=0` |
| `long_paste`（真实 OS PTY `16 KiB` 括号粘贴往返） | 6 | `8,232 µs` | `9,401 µs` | `9,401 µs` | `< 16.67 ms` 帧预算，0 丢帧 |
| `copied_bytes`（`64 KiB` 批量吞吐灌入 + 滚回压缩，stage1 `-O0` 构建） | 25 | `82,429 µs` | `84,606 µs` | `85,240 µs` | 超出 60 Hz 单帧预算计入 `dropped_frames=24` |
| **模型与无头呈现隔离门禁** | 10 + 12 | — | — | — | `submitted=10/12`, **`presented=0`**（严禁虚增真实呈现数） |
| **强制呈现失败注入门禁**（8 帧交替注入 4 次呈现失败） | 8 | — | — | — | `submitted=8`, `presented=4`, **`present_failures=4`**, `dropped=4` |

### 4.3 30 路独立真实 OS PTY 后台 10 MiB/s 发生器（5 秒 & 15 秒实测核对）

| 持续窗口 | 并发后台 PTY 数 | 期望总字节 == 实收总字节 | 丢弃字节 (`dropped`) | 退出码 `0` 核对 | 实测总吞吐 | CPU (`permille`) | RSS 峰值 / 结束 (`KiB`) | 后台满载下前台单键 P50 / P95 / P99 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `5 s` (`5,188 ms`) | `30` 路 + `1` 路前台 | `52,346,880 == 52,346,880` | **`0`** | **`30 / 30`** | `9,853 KiB/s` (`9.62 MiB/s`) | `578` (`57.8%` 单核) | `89,124` / `71,460` | **`26 µs` / `46 µs` / `374 µs`** |
| `15 s` (`15,174 ms`) | `30` 路 + `1` 路前台 | `157,286,400 == 157,286,400` | **`0`** | **`30 / 30`** | **`10,122 KiB/s` (`9.88 MiB/s`)** | `649` (`64.9%` 单核) | **`88,988` / `88,804`**（零增长平台期） | **`26 µs` / `88 µs` / `98 µs`** |

### 4.4 原始关联采样记录摘录（Raw Correlated Samples）

```text
RAW[0]   input_id=1   session_id=301 revision=2 frame_id=1   category=single_cursor key_ns=15073099481137 write_ns=15073099509502 pty_echo_ns=15073100080224 submit_ns=15073100080552 present_ns=0 source=Unknown failed=false bytes=1
RAW[1]   input_id=2   session_id=301 revision=3 frame_id=2   category=single_cursor key_ns=15073100087442 write_ns=15073100091047 pty_echo_ns=15073100119574 submit_ns=15073100119708 present_ns=0 source=Unknown failed=false bytes=1
RAW[40]  input_id=41  session_id=302 revision=1 frame_id=41  category=grid_update   key_ns=15073106215894 write_ns=15073106215894 pty_echo_ns=15073106322581 submit_ns=15073106373268 present_ns=0 source=Unknown failed=false bytes=4505
RAW[70]  input_id=71  session_id=303 revision=1 frame_id=71  category=copied_bytes  key_ns=15073120464121 write_ns=15073120464121 pty_echo_ns=15073132610268 submit_ns=15073132629809 present_ns=0 source=Unknown failed=false bytes=64000
RAW[95]  input_id=96  session_id=304 revision=5 frame_id=96  category=long_paste    key_ns=15074875975489 write_ns=15074876028393 pty_echo_ns=15074882220469 submit_ns=15074882221013 present_ns=0 source=Unknown failed=false bytes=16092
RAW[101] input_id=102 session_id=305 revision=2 frame_id=102 category=scroll_4k     key_ns=15074931711070 write_ns=15074931711070 pty_echo_ns=15074931720976 submit_ns=15074931735196 present_ns=0 source=Unknown failed=false bytes=64
```

## 5. 回滚点

- 如需回退本分支，切回前置堆叠分支 `feat/termina-41-lazy-plugin-loader`（提交 `54a449adedcb376306ac0828fab9b436eaf0179d`），原有 F01 套件 `benchmarks/bench_terminal_warp.kova` 与 380 个冻结 C ABI 导出完全无改动。

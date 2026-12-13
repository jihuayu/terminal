# TERMINA-63 · 解耦 Agent 协议、命令块装饰与终端内核（H00-05）

## 1. 两个源版本与锁定基线

- `jihuayu/terminal` 基线：`2cd453ad28b967905b4b2f3247bd08b209245c08`（堆叠于 `feat/termina-62-viewport-renderer-split` @ `e6b053fc490fcc4cc04abc624edcd1dbcc61c08f`）
- `kova-pl/kova` 编译器：`c553379fedce012616b94531eed01b7945a6a616`（`kova 0.5.0-breaking (stage1 self-hosted)`）
- `kova-pl/ui` 视图与宿主 SDK：`c5ebc5e5fda758cef5ddeb07aa8517f1f36fb52b`

## 2. 架构解耦与技术落地

1. **标准 VT 处理与扩展 OSC 事实解耦（`x/terminal/core/vt_engine.kova` & `x/terminal/agent/session_adapter.kova`）**：
   - `VtSessionObj` 为每条扩展 OSC 事实（`0` RIS、`9`、`99`、`133`、`633`、`777`、`7501`、`7577`）分配单调递增 `seq` 与最大 `4096` 字节受限载荷（`SessionOscFactC`，超限标记 `payload_truncated = true` 并计数 `ext_osc_facts_truncated`）。
   - Core 仅接收配置开关 `CoreExtensionConfigC`（`allow_extended_osc_replies`、`record_builtin_blocks`、`record_builtin_notifs`）与类型化回复 `TypedProtocolReply`（`PROTO_REPLY_OSC_CAPABILITY`），零 `agent`/`workbench` 反向依赖。
   - `x/terminal/agent/session_adapter.kova` 独立解释 `7501`（程序状态与待处理阻塞动作）、`7577`（签名恢复记录）、命令块（`133`/`633`）与桌面通知（`9`/`99`/`777`）；`OSC7577_TOKEN` 启动环境规划与退出恢复判定完全驻留在组合层 `compose_terminal_session`。
2. **Agent 停用零构造 & 视图只读装饰批次（`x/terminal/view/decorations.kova`）**：
   - 当 `agent_enabled == false` 时，`compose_terminal_session` 不构造 `ProtocolState`、`AgenticInboxStore` 或 `AgentManifestSpec` 检测器（`adapter_constructed == false`、`inbox_constructed == false`、`detector_constructed == false`），同时剥离继承的 `OSC7577_TOKEN` 并禁止扩展 OSC 回复。
   - 新增纯 `view` 层只读装饰批次 `QuickHintsDecorationBatchC`、`StickyHeaderDecorationC`、`FocusMarkerDecorationC` 与 `TerminalDecorationBatchC`，保留终端单元格几何（`viewport_row`、`start_col`、行 0 粘性标题栏、底层字形遮罩零透字与焦点侧边标记）。
   - 彻底移除 `x/terminal/view/batch_renderer.kova` 与 `x/terminal/view/vi_hints_overlay.kova` 对 `x.terminal.workbench.vi_hints_mode` 的反向导入，同步从 `scripts/architecture-debt.tsv` 删除全部 **2 条 `extension` 豁免记录**（全仓 `extension` 架构债务归零）。
3. **事件订阅过滤、状态合并、缺口提示与非阻塞生命周期（`x/terminal/session/event_bus.kova`）**：
   - `SessionEventHub` 严格按 `(session_id, generation, seq > cursor_seq)` 过滤订阅，跨会话/跨代际事件零泄漏。
   - `StatusUpdate` 支持就地合并（累加 `coalesced_count` 并推进最新 `seq`）；慢订阅者队列满时绝不阻塞生产者，自动淘汰旧的非关键状态并记录 `[gap_from_seq..gap_to_seq]` 缺口提示，同时完整保留 `PendingAction` 与 `SessionExited` 关键事件及单调游标。
   - `replay_from` 与 `close_session` / `unsubscribe` 保证零重复派发与关闭后零残余投递。

## 3. 复现命令与失败回归用例

```bash
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main
deps/terminal-sdk/bin/kova check tests/traditional_terminal/main.kova tests/termina63_decoupling/main.kova
deps/terminal-sdk/bin/kova build tests/termina63_decoupling/main.kova \
  --system-libs --link-lib=build/libkova_ui_sys_pal_static.a \
  --link-lib=-lutil --link-lib=-ldl --link-lib=-lpthread --link-lib=-lm \
  -o build/test_termina63
./build/test_termina63
```

- **覆盖的失败防御用例**：
  1. 同一录制在 Agent 启用、Agent 停用、以及“启用 Agent 但关闭扩展回复”三种配置下，若标准 VT 网格、滚回历史或普通 DSR/DA1 回复出现 1 字节差异则立即失败。
  2. 超长 `>4096` 字节 `OSC 7501` 载荷若未截断或阻塞解析流则断言失败。
  3. 慢订阅者（容量 3）在高频事件洪峰下若丢失 `PendingAction` 或 `SessionExited`、未标记 `has_gap`、或在 `replay_from` / `close_session` 后出现重复派发则断言失败。
  4. `tests/traditional_terminal/main.kova` 传递闭包若出现任何 `x.terminal.agent.*` 或 `x.terminal.workbench.*` 导入则门禁直接失败。

## 4. 前后指标对比（模型 / 无头 / 原生证据分列）

| 维度 | 变更前（TERMINA-62 基线） | 变更后（TERMINA-63） |
| --- | --- | --- |
| `scripts/architecture-debt.tsv` | `317` 类 / `761` 处（含 `2` 条 `view -> workbench` `extension` 反向债务） | **`315` 类 / `759` 处（全仓 `extension` 债务降至 `0`）** |
| C ABI 导出符号（`check_terminal_abi.py`） | `380 exports, 333 with local references` | `380 exports, 333 with local references`（0 退化） |
| **模型证据**（事件总线与同一录制对照） | 缺少 `(SessionId, generation, seq)` 合并/缺口订阅总线与 Agent 停用零构造开关 | 同一录制下标准 VT 网格 + 36 行滚回 + 普通 DSR/DA1 回复 100% 一致；Agent 关闭时 `0` Inbox / `0` 检测器构造 |
| **无头证据**（只读装饰批次渲染） | `vi_hints_overlay` 与 `batch_renderer` 直接读取 `workbench.QuickHintsStateObj` | 仅消费 `x.terminal.view.decorations` 只读批次，底层被遮盖字形零透出 |
| **原生证据**（独立传统终端 + 真实 OS PTY） | 传统终端路径耦合 `session_adapter` | `tests/traditional_terminal/main.kova` 零 `agent`/`workbench` 依赖，在真实 Linux `openpty` 子进程下完成读写、忽略扩展 `7501/7577` 查询并驱动只读装饰批次渲染 |

## 5. 回滚点

- 若需回退本分支，直接切回前置堆叠分支 `feat/termina-62-viewport-renderer-split`（提交 `e6b053fc490fcc4cc04abc624edcd1dbcc61c08f`），冻结 C ABI（380 导出）保持完全兼容。

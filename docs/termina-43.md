# TERMINA-43（Terrim H06）：交付项目分组的虚拟会话侧栏与待处理跳转

关联工单：`TERMINA-43` · 架构依据：[01 · Terrim × Kova UI 总体架构、依赖方向与渐进迁移 ADR](https://linear.app/jihuayu/document/01terrim-kova-ui-总体架构依赖方向与渐进迁移-adr-875ed1594b8f)

## 1. 核心架构与公开 UI SDK 组合设计

本分支仅通过导出的 Kova UI Desktop SDK v1 公开组件（`x.ui.workbench.window.{VirtualWorkbenchList, VirtualRowItem, VirtualLayoutSnapshot, VirtualWorkbenchError, fixed_window}`、`x.ui.workbench.dock_model.PublicDockWorkspace`、`x.ui.{VirtualAccessNode, ListItems, Each, Scroll, Row, Column, Text}`）交付项目分组的万行虚拟会话侧栏（`x/terminal/workbench/virtual_session_sidebar.kova`），并将 `x/terminal/workbench/agent_sidebar.kova` 原先固定的两行 `Text` 升级为基于视口窗口的公开虚拟列表投影：

1. **三类标识严格分离与项目分组生命周期**：
   - `ProjectId`、`ConversationId`、`RunId`、`SidebarPaneId`（及 `SidebarViewId`/`SidebarSessionId`）独立建模：同一 `ConversationId` 可跨轮次重绑新 `RunId` 或新 `PaneId`（`bind_new_run_or_pane`）而不丢失会话上下文。
   - 支持新建（`create_conversation`）、改名（`rename_conversation`）、置顶（`set_pinned`，在所属项目组内优先排前）、归档（`set_archived`，从活跃虚拟行移除）、未读计数（`mark_unread` / 聚焦清零）与重启恢复快照（`export_recovery_snapshot` / `restore_from_recovery_snapshot`，持久化分组、标题、置顶/归档、OSC 7577 `resume_token_hint` 与 `last_event_cursor_seq`）。
2. **Agent 状态单行投影、断线显式 `Unknown` 与游标重连合并**：
   - 状态变更通过稳定行键调用 `VirtualWorkbenchList.update_badge_by_key`，**零整树布局重建（`full_tree_rebuilds == 1`）**。
   - 终端纯日志输出（`notify_terminal_log_output_tick`）不触发任何侧栏布局或徽章失效。
   - 当 Agent 或远端连接断开（`notify_agent_disconnected`）或应用从崩溃/重启快照恢复曾处于 `Running` 的条目时，状态**显式转为 `Unknown`（`未知/断线`）**，绝不残留失真的 `Running`。
   - 重连时（`reconnect_and_coalesce_from_hub`）基于 `last_event_cursor_seq` 在 `SessionEventHub` 中跳过旧序号并将中间高频状态合并为单次净徽章更新。
3. **万行严格 `O(visible + overscan)` 布局与离屏观察增量释放**：
   - 10,000 条记录下仅格式化并布局当前视口可见行与两侧预取行（`12` 可见行 + `2×4` 预取 = 顶部 `16` 行 / 中部 `20` 行）。
   - `layout_and_sync_observations` 采用窗口差分 `[prev_obs_begin..prev_obs_end)` vs `[render_begin..render_end)` 释放离屏详细观察（`detailed_observation_attached = false`），复杂度严格为 `O(visible + overscan)`，绝不遍历离屏万行记录。
   - 分屏几何与拖拽分割条捕获直接复用公开 `PublicDockWorkspace`（`drag_sidebar_sash`）；滚动条指标、徽章覆盖物与 `VirtualAccessNode` 无障碍子树均严格绑定可见视口。
4. **待处理键盘跳转、目标关闭清理与焦点确定性恢复**：
   - `jump_to_next_pending_keyboard` 按紧急度（`PendingApproval > Failed > CompletedUnseen > Unread`）定位下一待处理会话，自动滚动 `VirtualWorkbenchList` 至目标行并置入键盘焦点。
   - 目标终端窗格关闭（`handle_target_pane_closed`）安全解绑悬挂 `pane_id`/`view_id`；当前聚焦条目归档或移除（`close_conversation_and_restore_focus`）时委托 `VirtualWorkbenchList.remove_and_restore_focus` 将焦点确定性恢复至最近存活邻行。

## 2. 万行规模与 30 会话输出风暴实测数据

执行 `tests/workbench/test_virtual_session_sidebar.kova`（`10,000` 条项目分组会话，视口高 `336px`、行高 `28px` → `12` 可见行，`overscan = 4`）：

| 验收维度 / 对照场景 | 全量非虚拟化对照（Eager 10k） | 公开虚拟列表侧栏（`TERMINA-43`） | 提速与不变量判定 |
| :--- | ---: | ---: | :--- |
| **10,000 条目连续 50 帧状态更新 + 布局总耗时** | `64,740 us`（`1,294.8 us/frame`） | **`1,808 us`（`36.1 us/frame`）** | **`35.8x` 提速（耗时下降 `-97.2%`）** |
| **10,000 条目单帧实际布局行数（顶部 / 滚动至第 5,000 行）** | `10,000` 行 | **`16` 行 / `20` 行** | 仅布局 `visible + overscan`（`0.16%–0.20%`） |
| **活跃详细观察数 / 滚动后离屏释放数** | `10,000` 常驻 | **`16 → 20` 活跃 / 释放 `16` 项** | 离屏立即释放观察 |
| **30 会话输出风暴（30,000 次 PTY 日志块 + 15 次状态迁移）** | 每次日志触发整栏刷新 | **整树重建 `1`（零新增）、单行徽章更新 `15`、忽略日志 `30,000`** | 日志风暴零整栏更新，失效严格有界 |
| **可见视口 `VirtualAccessNode` 无障碍节点数** | `10,000` 节点 | **`12` 节点（严格匹配可见行）** | `focused,selected` / `active-item` 精确投影 |

## 3. 复现命令、负例证据与回滚点

```bash
# 1. 工具链、架构零新债务（234/577）与冻结 C ABI（380 exports）门禁
env -u BASH_ENV python3 scripts/toolchain.py verify
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main

# 2. 编译并运行 5 组项目分组生命周期、断线 Unknown、万行虚拟布局、30 会话风暴与键盘跳转/A11y 测试
$KOVA build tests/workbench/test_virtual_session_sidebar.kova --emit-obj -o build/test_termina43.o
cc /dev/shm/tmp/keel_main_entry.c /dev/shm/tmp/ctest_render_stubs.c build/test_termina43.o \
   build/libkova_ui_sys_pal_static.a $($KOVA print-link-args) -lutil -o /tmp/kova-bin/test_termina43
/tmp/kova-bin/test_termina43
```

- **负例与边界保护证据**：
  1. **非法视口参数拒绝**：传入 `row_height_px = 0.0` 调用 `VirtualSessionSidebar.create(0.0, 280.0, 336.0, 4)` 立即返回 `Err(VirtualWorkbenchError.InvalidViewport)`。
  2. **断线与重启禁止残留失真 `Running`**：会话 `#1001` 在 `Running` 态下导出重启快照并恢复，或会话 `#3` 触发 `notify_agent_disconnected`，状态均立即变为 `Unknown`（`未知/断线`）。
  3. **重复/过期事件游标过滤**：重连回放中 `seq <= last_event_cursor_seq` 的历史事件被严格跳过，不产生重复徽章刷新。
- **回滚点**：上游分支 `feat/termina-42-bg-pty-backpressure` @ `1caf290211071b56eacb28cb5739206f9078b11b`（Draft PR `#67`）。

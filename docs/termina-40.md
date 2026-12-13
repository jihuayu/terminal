# TERMINA-40（Terrim H02）：核验桌面入口并接通本地 PTY、SSH 与会话生命周期

关联工单：`TERMINA-40` · 架构依据：[01 · Terrim × Kova UI 总体架构、依赖方向与渐进迁移 ADR](https://linear.app/jihuayu/document/01terrim-kova-ui-总体架构依赖方向与渐进迁移-adr-875ed1594b8f)

## 1. A–G 已实现模块桌面入口可达性盘点表

从应用入口 `cmd/kova_terminal/main.kova`（原固定 `pane=1` + `kova_terminal_workbench_v3_*` 单窗格路径，现已通过 `--ssh <user@host>` 接通公开 `DockSessionWorkbench` + `SessionManager` + `x.ui.workbench.{dock_model, dock_area}`）逐项核对 A–G 模块真实可达性：

| 阶段 | 功能域 | 可达命令 / 入口 API | 调用链（从应用或工作台根可达） | 三平台差异 | 可验证证据（分层记账） |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **A / B** | VT 解析、宽字符/Grapheme、主备屏与环形回滚存储 | `kova-terminal --smoke`、`kova-terminal --headless -c ...` | `cmd.kova_terminal.main` → `TerminalDesktopComposition` / `SessionManager.spawn_*` → `VtSessionObj` / `ScrollbackStore` | 三平台纯 Kova 内核一致 | Headless + 真实 OS PTY（`test_public_desktop_host`、`test_live_pty_ssh_lifecycle`） |
| **C** | 公开 Surface 呈现、共享 `FontInstance` 与 TOML 热重载 | `kova-terminal --config <toml> --font-size <px> --theme <name>` | `cmd.kova_terminal.main` → `TerminalDesktopComposition.hot_reload_font` / `present_visible_rows` → `x.ui.hybrid.BoundedSurfacePresenter` | Linux (X11/Wayland)、macOS (AppKit/CoreText)、Windows (Win32/DirectWrite) 由 UI 公开宿主协商；无显示服务时显式失败退出 `3` | Headless 帧呈现 + 脏行语义投影（`test_public_surface_font`、`kova-terminal --smoke`） |
| **D** | 分屏/标签 Dock、拖拽分割条、镜像复用与焦点租约 | `kova-terminal --ssh <user@host>`、`DockSessionWorkbench` | `cmd.kova_terminal.main` → `DockSessionWorkbench` → `PublicDockWorkspace` + `DockArea`/`DockGroup` + `SessionManager` (`PaneId → ViewId → SessionId`) | UI 几何/焦点跨平台一致；网格缩放经 `session_resize_leased` 下发 OS PTY `TIOCSWINSZ` / `ResizePseudoConsole` | 真实 POSIX OS PTY 并排双会话 + Sash 拖拽改尺寸 + 跨槽位拖拽（`test_live_pty_ssh_lifecycle` `[2/4]`） |
| **E01** | 普通 SSH（系统 OpenSSH 子进程传输 + 参数注入拦截 + Askpass） | `kova-terminal --ssh <user@host>`、`kova-ssh-askpass` | `DockSessionWorkbench.open_plain_ssh_in_slot` → `SessionManager.spawn_plain_ssh_session` → `build_interactive_ssh_argv` → `kova_pal_pty_spawn("ssh", ...)` | POSIX 使用 `openpty` + 系统 `ssh` + `SSH_ASKPASS=require`；Windows 使用 ConPTY + Win32-OpenSSH `ssh.exe` | 真实 OS PTY 上的本地受控 SSH 进程替身（`ControlledLocalSshProcessDouble`）与真实系统 `ssh`（`RealSystemOpenSsh`）**独立记账**；`-oProxyCommand=id` 预检阻断（`exit 4`） |
| **E03** | 本地/远端持久化守护（`kmux` v1 二进制帧协议） | `kova-terminal-mux`、`DockSessionWorkbench.open_kmux_in_slot` / `detach_mux_session` / `reattach_mux_in_slot` | `DockSessionWorkbench` → `SessionManager.{spawn_kmux_persistent_session, detach_mux, reattach_mux}` → `KmuxFrameHeader` (`KMUX_MSG_DETACH_REQ` / `KMUX_MSG_ATTACH_REQ`) | Linux/macOS 使用 Unix Domain Socket (`AF_UNIX`)；Windows 映射至 Named Pipe (`\\.\pipe\kmux-*`)，普通 SSH 断线即终止远端前台连接而 KMUX 分离后后台会话继续存活 | 真实 OS PTY 后台存活验证 + `KMUX` 协议帧分离/重连（`RealKmuxDaemonProtocol`，`test_live_pty_ssh_lifecycle` `[3/4]`） |
| **F** | Kitty 键盘协议、SGR 1006 鼠标与异步分块 Bracketed Paste | `PublicTerminalInputAdapter`、`AsyncTerminalPasteController` | `TerminalDesktopComposition` → `PublicTerminalInputAdapter` / `AsyncTerminalPasteController` → `x.ui.transfer.TransferService` → OS PTY 写入 | 剪贴板后端由 Kova UI `TransferService` 按平台封装，应用层零原生剪贴板符号 | 真实 POSIX OS PTY 65,553 字节分块粘贴零死锁核验（`TERMINA-65`） |
| **G** | 解耦 Agent 协议（OSC 7501/7577/133）、只读命令装饰与侧栏投影 | `AgentExtensionRuntime`、`AgenticInboxStore`（`TERMINA-43` 升级为万行公开虚拟列表） | `SessionEventHub`（有界事件总线） → `AgentExtensionRuntime` → `TerminalView` / `AgenticInboxSidebar` | 三平台纯 Kova 状态机一致 | 纯模型 + 视图层解耦验证（`TERMINA-63`，`x/terminal/core` 与 `session` 零 `agent` 反向依赖） |

## 2. 核心设计不变量与普通 SSH vs KMUX 边界

1. **三层显式标识映射（`PaneId → ViewId → SessionId`）**：
   - `SessionManager`（`x/terminal/session/session_manager.kova`，零 `x.ui`/`x.app`/`workbench`/`view`/`agent` 依赖）维护会话槽位、视图槽位与窗格绑定。
   - 同一 `SessionId` 可同时挂载主读写 `ViewId` 与只读镜像 `ViewId`（`read_only_mirror = true`）；关闭视图（`close_view`）仅解绑 `PaneId` 并保留底层进程与 `ViewScrollAnchor`，支持原 `ViewId` 跨槽位复用（`reuse_view_on_pane`）。
2. **双代次焦点输入租约（`InputFocusLease`）**：
   - 每次焦点切换递增 `manager_focus_epoch` 并向底层 `PtyActorObj` 申领新 `actor_lease_epoch`。
   - 切换分屏后迟到的旧租约输入在 `write_input_with_lease` 处被立即拒绝并记入 `late_inputs_rejected`，绝不写错会话；只读镜像视图写入被拒绝并记入 `readonly_inputs_rejected`。
3. **每视图独立回滚锚点（`ViewScrollAnchor`）**：
   - 当某视图上滚浏览历史（`follow_bottom = false`）时，记录 `anchor_logical_line_id` 与 `last_total_pushed`；后台会话持续输出新行时自动按新增推入行数补偿 `scroll_offset_lines`，保持视口首行锚定不跳动，而同会话的另一底部跟随镜像视图实时展示最新输出。
4. **三种独立关闭动作与退出尾包排空**：
   - `close_view`：仅从 `PublicDockWorkspace` 卸载标签（支持宿主 `VetoKeepOpen` 拦截），底层会话继续运行。
   - `detach_mux`：**仅对 `SessionKind.MuxPersistent` 生效**（对 `LocalPty` 或 `PlainSsh` 调用返回 `RejectedWrongSessionKind`），发出 `KMUX_MSG_DETACH_REQ` 并将状态切为 `DetachedMux`（`已分离(后台存活)`），支持 `reattach_mux` 恢复并读取分离期间的后台输出。
   - `terminate_process` 与自然退出：在检测到子进程退出（或主动终止）时先执行有界尾包排空循环（`final_output_drained = true`），确保退出前最后一段输出完整进入 VT 缓冲区；普通 SSH `exit 255` 显式标记为 `Disconnected`（`已断线: SSH 传输断线 (exit 255)`），绝不伪装为正常退出或 KMUX 分离。
5. **五类证据账本严格分账（`SessionEvidenceLedger`）**：
   - `live_local_pty_sessions`（真实本地 OS PTY）、`controlled_ssh_double_sessions`（运行在真实 OS PTY 上的受控本地 SSH 替身进程）、`real_system_ssh_sessions`（真实系统 `ssh` 子进程）、`real_kmux_sessions`（KMUX 持久化协议会话）、`simulated_model_sessions`（纯内存 `Transport` 基准模型）独立计数，互不混充。

## 3. 性能对比（单会话基线 vs 双会话并排 Dock）

在相同内存 `Transport` 下执行 `2,000` 次 `SessionManager.pump_all(65536)` 轮询采样（`tests/session/test_live_pty_ssh_lifecycle.kova` `[4/4]`）：

| 对照场景 | 2,000 Tick 总耗时 | 单 Tick 耗时 | 折算每会话每 Tick 开销 | 说明 |
| :--- | ---: | ---: | ---: | :--- |
| 单会话基线（关闭多会话 Dock 分发） | `2,769 us` | `1,384 ns/tick` | `1,384 ns/session` | 单个 `120x36` 会话轮询与状态检查 |
| 并排双会话（本地 PTY + 普通 SSH `DockSessionWorkbench`） | `6,055 us` | `3,027 ns/tick` | `1,513 ns/session` | 线性 `O(N)` 扩展，双会话租约与状态路由增量仅约 `+9.3%/session`，空闲轮询零 `SlotMap` 写回与零 Kova `String` 分配 |

## 4. 复现命令、负例/失败证据与回滚点

### 复现与门禁命令

```bash
# 1. 架构依赖与冻结 C ABI 门禁
env -u BASH_ENV python3 scripts/toolchain.py verify
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main

# 2. 端到端真实 OS PTY + 受控 SSH 替身 + KMUX 分离重连 + 双会话开销基准
$KOVA build tests/session/test_live_pty_ssh_lifecycle.kova --emit-obj -o build/test_termina40.o
cc /dev/shm/tmp/keel_main_entry.c /dev/shm/tmp/ctest_render_stubs.c build/test_termina40.o \
   build/libkova_ui_sys_pal_static.a $($KOVA print-link-args) -lutil -o /tmp/kova-bin/test_termina40
/tmp/kova-bin/test_termina40

# 3. 桌面入口双窗格（本地 PTY + 受控 SSH 替身）Headless 运行验证
/tmp/kova-bin/kova-terminal --ssh dev@prod-edge-01 \
  --ssh-double-cmd "printf 'SSH_DOUBLE_BANNER_OK\n'; exit 0" \
  --headless --auto-exit-ms 400
```

### 负例与失败阻断证据

1. **OpenSSH 选项注入阻断**：执行 `/tmp/kova-bin/kova-terminal --ssh -oProxyCommand=id --headless`，在 `build_interactive_ssh_argv` 预检阶段即拒绝派生任何子进程，打印 `kova-terminal: rejected --ssh target (ssh_unsafe_option_injection_blocked)` 并以退出码 **`4`** 失败关闭。
2. **错误关闭语义阻断**：对 `SessionKind.LocalPty` 调用 `detach_mux_session` 返回 `CloseActionOutcome.RejectedWrongSessionKind`，禁止将非持久化本地进程伪装为可重连 Mux 会话。
3. **切换焦点后迟到输入阻断**：分屏焦点切走后持旧 `InputFocusLease` 调用 `write_input_with_lease` 返回 `false`，`late_inputs_rejected` 计数递增，目标与原会话均不发生跨窗格串写。

### 回滚点

- 上游基线提交：`feat/termina-37-public-desktop-host` @ `987eda6c5c5aa5854bf2637d450e6b1616633567`（Draft PR `#65`）。
- 若需回滚本分支：`git checkout feat/termina-37-public-desktop-host`（移除 `x/terminal/session/session_manager.kova`、`DockSessionWorkbench` 与 `cmd/kova_terminal/main.kova` 的 `--ssh` 双窗格分支，恢复单窗格宿主入口）。

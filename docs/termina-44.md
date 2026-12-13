# TERMINA-44 (`[Terrim H07]`): 首个生产级动态插件 (`terrim.hosts`) 与主窗口根节点语义 UI 挂载验收文档

## 1. 交付架构概览

1. **首个生产级 C11 ABI v1 动态共享库插件 (`plugins/terrim_ssh_hosts/main.kova`)**:
   - 基于冻结契约 `include/terrim/plugin_v1.h`（`sizeof(terrim_plugin_v1) == 56`、`sizeof(terrim_request_v1) == 40`、`sizeof(terrim_reply_v1) == 24`、`TERRIM_ABI_V1 = 1`、`TERRIM_CAP_HOST_DIRECTORY = 1`、`TERRIM_LIST_HOSTS = 1`）实现纯 Kova 零全局可变状态动态插件，仅导出单一符号 `terrim_plugin_query`。
   - 解析 `TERRIM_SSH_CONFIG_PATH` 或 `~/.ssh/config`（Windows `%USERPROFILE%\.ssh\config`）中的 `Host`、`HostName`、`User`、`Port` 指令，自动剔除注释、`Match` 条件块、`*`/`?`/`!` 通配符及以 `-` 开头的危险参数，**绝不读取或输出** `IdentityFile`、密钥、口令或 `ProxyCommand` 凭据。
   - 原生支持 `TERRIM_PENDING` 异步分步轮询与 `cancel_fn` 在途请求取消。

2. **宿主侧 SSH 主机目录控制器与纵深防御 (`x/terminal/workbench/ssh_host_directory.kova`)**:
   - 默认禁用（`0 dlopen`、零目录扫描、零后台轮询）；显式开启后处于 `Available` 态仍保持 `0 dlopen`，仅在用户首次打开 SSH 主机目录面板（`open_panel_and_begin_refresh`）时按需触发首次 `dlopen`。
   - 对插件返回的每个 `alias` 二次执行 `validate_ssh_token_safe(alias, false)` 纵深校验，并通过 Terrim 自有 `DockSessionWorkbench` / `SessionManager` 连接服务发起受控或真实 OpenSSH 会话。
   - 插件缺失、ABI 不匹配、超时或运行时关闭（`set_enabled(false)`）仅更新面板 `Role.Status` 状态徽标并回收插件作用域，绝不影响本地 PTY、已打开分屏会话或 `VirtualSessionSidebar`。

3. **主程序窗口根节点完整语义化 Kova UI 挂载 (`desktop_host_app.kova`、`cmd/kova_terminal/main.kova`、`semantic_ui_compositor.kova`)**:
   - 修复此前 `desktop_host_app.kova` 仅挂载裸 `TerminalView`（`PrimitiveKind.Canvas`）以及 `cmd/kova_terminal/main.kova` 丢弃 `wb.render_dock_ui()` 的断层。
   - 通过 `assemble_semantic_workbench_shell` 与 `mount_workbench_root_view` 将完整语义化 `UiNode` 树（`Role.Group` 工作台根容器与顶部导航栏、`Role.Heading`、`Role.Button`、`Role.Status`、`When` 条件挂载的 `VirtualSessionSidebar` 与 `SshHostDirectoryController` 面板、`Role.TextBox` 搜索框、`Role.List`/`Role.ListItem`、`DockArea`/`DockGroup` 的 `Role.TabList`/`Role.Tab`/`Role.Separator` 分割条以及 `TerminalView` `PrimitiveKind.Canvas`）挂载到主程序窗口根节点。

## 2. 实测指标与门禁记录

- `tests/plugin/test_ssh_host_list.py`（加载真实 `libterrim_ssh_hosts.so` + 窗口根节点语义按钮真实坐标点击打开实时 PTY SSH 会话）：
  - `disabled_boot_ns = 591,076 ns`（`loaded_libraries = 0`）
  - `available_boot_ns = 10,842 ns`（`loaded_libraries = 0`）
  - `first_open_ns = 502,461 ns`（首次打开按需 `dlopen`，`loaded_libraries = 1`，解析 3 台有效主机并过滤通配符/`Match`/`-oProxyCommand=id`）
  - 窗口根节点点击 `Role.Button` `"连接 prod-bastion"` 后自动在 `DockSessionWorkbench` 右侧槽位拉起实时 PTY SSH 会话（`semantic_canvases_after_click = 2`）。
- 仓库门禁：
  - `python3 scripts/toolchain.py verify`: 通过
  - `python3 scripts/check_architecture.py --base main`: `234 distinct legacy edges, 577 occurrences`（零新增架构债务）
  - `python3 scripts/check_terminal_abi.py --base main`: `380 exports, 333 with local references`（零 ABI 破坏）
  - `python3 tests/plugin/test_abi.py`: 通过（冻结头文件哈希与结构体尺寸一致）

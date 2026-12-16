# `terrim.containers`：第二个生产级纯 Kova C11 ABI v1 动态容器插件与 `x.ui.kit` 工作台面板设计文档

## 1. 架构目标与隔离契约

`terrim.containers` 是继 `terrim.hosts`（OpenSSH 主机目录插件）之后的第二个 100% 纯 Kova 生产级动态共享库插件（`0` 行 C/C++/ObjC），严格遵循冻结契约 [`include/terrim/plugin_v1.h`](../include/terrim/plugin_v1.h)：

- **ABI 布局与符号隔离**：
  - `sizeof(terrim_plugin_v1) == 56`、`sizeof(terrim_request_v1) == 40`、`sizeof(terrim_reply_v1) == 24`。
  - 编译产物 `libterrim_containers.so`（通过 `-Wl,--exclude-libs,ALL` 隐藏内部符号）**仅导出唯一符号 `terrim_plugin_query`**。
  - **零全局可变状态**：每个生命周期作用域（`generation`）在 `open` 时分配独立 `ContainerInstanceC` 实例句柄（带魔数校验与句柄混淆），在 `close` 时精确释放，原生支持单飞（single-flight）门控、`TERRIM_PENDING` 分步异步轮询与 `cancel` 在途取消。
- **按需懒加载不变量（Lazy `RTLD_LOCAL` `dlopen`）**：
  - 默认禁用态（`Disabled`）：`0 dlopen`、`0` 文件系统读取、`0` 后台轮询线程。
  - 显式启用态（`Available`）：仍保持 `0 dlopen`，直到用户首次打开容器目录面板（`ContainerDirectoryController.open_panel_and_begin_refresh`）才通过 `RTLD_LOCAL` 按需加载 `libterrim_containers.so`。

## 2. 多源容器发现与安全脱敏护栏

`terrim.containers` 支持 `op = "list_containers"` 请求，聚合两类本地零守护进程阻塞数据源：

1. **`TERRIM_CONTAINERS_MANIFEST_PATH`**：
   - 管道分隔清单行：`runtime|container_id|name|image|status|workdir|shell`
   - `docker ps --format` / `podman ps --format` 管道或制表符输出行
   - Docker / Podman JSON-Lines（`ps --format json`）
2. **`TERRIM_DEVCONTAINER_CONFIG_PATH`**（可选，支持 POSIX `:` 分隔多路径）：
   - `.devcontainer/devcontainer.json`（支持带 `//` 与 `/* ... */` 注释的 JSONC）
   - `compose.yaml` / `docker-compose.yml`（仅提取 `services:` 下的服务名、`container_name`、`image` 与 `working_dir`）

### 纵深防御白名单与零凭据泄露（插件侧 + 宿主侧双重校验）

- **`runtime` 严格白名单**：仅允许 `"docker"` 或 `"podman"`。
- **`container_id` / `name` 严格白名单**：必须满足 `[A-Za-z0-9][A-Za-z0-9_.-]*`，直接拒绝以 `-` 开头的参数注入（如 `--privileged`、`-v /:/host`、`-oProxyCommand=id`）、路径穿越 `..`、空白字符与一切 Shell 元字符（`;|&$><`、反引号、引号等）。
- **`workdir` 安全校验**：允许为空，非空时必须为以 `/` 开头的纯 POSIX 安全绝对路径（`[A-Za-z0-9_./-]+` 且不含 `..`）。
- **`shell` 严格白名单**：仅允许 `/bin/bash`、`/bin/sh`、`/bin/zsh`、`sh`、`bash`、`zsh`（拒绝 `/bin/sh -c ...` 等夹带参数）。
- **零秘密文件与环境变量读取**：
  - `is_forbidden_secret_path` 在 `fopen` 前直接拦截 `.env` / `.env.*`、`~/.docker/config.json` 与 `containers/auth.json`。
  - JSON 提取器仅在顶层深度 `depth == 1` 匹配白名单元数据键，彻底跳过 `remoteEnv`、`containerEnv`、`environment`、`env_file` 以及镜像 URL 中潜在的 `user:token@registry` 凭据。
  - 宿主侧 `build_container_exec_launch_spec` 构建纯 `execve` 参数数组 `["exec", "-it", "--workdir", <dir>, <name>, <shell>]` 交由 `DockSessionWorkbench` 启动终端分屏，**绝不拼接 `sh -c` 命令字符串**。

## 3. `x.ui.base` + `x.ui.kit` 语义工作台面板与门禁验证

[`x/terminal/workbench/container_directory.kova`](../x/terminal/workbench/container_directory.kova) 完全基于 `kova-pl/ui` 公开 Desktop SDK 组件构建（零 `ui-private` 依赖）：

- 受控筛选输入框：`x.ui.base.Field` + `InputProps.controlled(Controller[String])`
- 四态异步边界：`x.ui.kit.composites.AsyncBoundary`（`Disabled/Empty`、`Loading`、`Failed`、`Ready`）
- 虚拟化容器列表与层次控制：`x.ui.VirtualList`、`KitSurface`、`KitNestedSurface`、`KitStack`、`KitCluster`、`KitText`、`KitActionButton` + `ProminenceScope.standard()` 与 `x.ui.base.Button`（`"进入 <container>"`），整棵窗口根节点通过 `audit_workbench_ui_tree`（`W1301`–`W1306` `error_count == 0`）。

运行端到端编译与回归测试：

```bash
TMPDIR=/tmp python3 tests/plugin/test_container_list.py -v
```

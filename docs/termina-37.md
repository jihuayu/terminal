# TERMINA-37：改用 Kova UI 公开桌面宿主与模块构建，退役应用自建窗口

## 1. 背景与迁移目标

在 H00 集成收口（`TERMINA-37`）之前，唯一应用入口 `cmd/kova_terminal/main.kova` 与构建脚本仍直接耦合以下历史过渡层：

1. **应用自建原生窗口与私有 Host/GPU FFI**：`cmd/kova_terminal/desktop_host_pal.c`（Win32 窗口、消息泵、IMM32 光标、GDI 位图呈现）、`cmd/kova_terminal/desktop_host_pal_macos.m`（AppKit `NSWindow`/`NSView`/`NSApplication`）、`tests/cli/test_macos_host.m` 以及 `main.kova` 中的 `HostNodeDescC`、`kova_ui_host_*`、`kova_gpu_texture_readback_rgba` 与 `kova_terminal_clipboard_set_utf8`。
2. **跨仓私有源码与软链构建耦合**：`CMakeLists.txt` 与 `scripts/test.sh` 直接引用 `${KOVA_UI_DIR}/src/pal/sys_pal.c` 和 `${KOVA_UI_DIR}/x/ui`，未通过 `kova-pl/ui` 官方导出的 `desktop-sdk` 构建目标消费公开包。

本次改造将 `cmd/kova_terminal/main.kova` 全量迁移至 `kova-pl/ui` 公开桌面 SDK v1（`34ad2dc287b667ab137f1f4c183ef27e5393e10b`），并串联 `TERMINA-65` 统一输入/分块长粘贴与 `TERMINA-66` 公开 `Canvas` / `BoundedSurfacePresenter` / 共享 `FontInstance`。

## 2. 核心架构变更

- **公开桌面宿主组合根（`x/terminal/workbench/desktop_host_app.kova`、`cmd/kova_terminal/main.kova`）**：
  - 组合装配 `x.app.scope.AppScopes`、`x.ui.ReactiveGraph`、`x.ui.desktop.{DesktopWindow, Backend, HostReport, LinuxHostProbe, DesktopMenuItem, NotificationRequest, negotiate, resolve_linux_host_report, query_desktop_service_matrix}`、`TERMINA-65` 的 `PublicTerminalInputAdapter` / `AsyncTerminalPasteController` 与 `TERMINA-66` 的 `TerminalFontController` / `TerminalPublicSurfacePresenter` / `TerminalView`。
  - 通过 `SingleWindowHostRegistry` 强制保证**同一窗口只允许挂载一个宿主**（重复挂载返回 `Err(WindowError.InvalidReport)`）。
  - **诚实显示能力协商与无显示服务门禁**：Linux 显式区分 `Wayland`（`WAYLAND_DISPLAY` → `DesktopHostPlatform.Gtk4Wayland`）与 `X11`（`DISPLAY` → `DesktopHostPlatform.Gtk4X11`）；当无显示服务且未显式传入 `--headless` / `--smoke` 时，原生模式直接以退出码 `3` 诚实失败（**严禁无显示服务下的 native 假成功**）。通知守护进程缺失时显式降级为 `ServiceSupportLevel.Degraded`（`NotificationOutcome.DegradedInApp`）。
  - **本机平台配置路径解耦**：新增 `resolve_local_host_config_path` 严格依据本机操作系统（`OS_LINUX` / `OS_MACOS` / `OS_WIN32`）解析 `config.toml` 路径，不受远端 SSH 目标系统或 PTY 后端种类干扰。
- **彻底退役应用自建窗口源码与清零 `main.kova` 架构债务**：
  - `git rm` 移除 `cmd/kova_terminal/desktop_host_pal.c`、`cmd/kova_terminal/desktop_host_pal_macos.m` 与 `tests/cli/test_macos_host.m`。
  - 环境、可执行程序探测与截图 PNG 落盘收敛至非 UI 窄适配层 `x/terminal/pal/pal_core.kova`，`cmd/kova_terminal/main.kova` 的 `ui-private`、`native-host`、`render`、`clipboard` 架构债务**全部清零**。
- **模块构建与发行链路对齐（`mod.kova`、`build.kova`、`CMakeLists.txt`、`scripts/test.sh`）**：
  - 通过 `kova build --release -Dnative=false -Dtools=false -Dobjects=false -Ddesktopsdk=true` 安装 `kova-pl/ui` 公开 `desktop-sdk`（挂载 `x/app` 与 `x/ui`），在 `CMakeLists.txt` 中退役手编 `${KOVA_UI_DIR}/src/pal/sys_pal.c` 与 `desktop_host_pal*`，改用 `kova-pl/ui` 导出的 `kova_pal_sys` 目标并直接由 `kova build` 产出纯 Kova `kova-terminal`、`kova-terminal-mux` 与 `kova-ssh-askpass` 可执行程序，完整保留 `packaging/{linux,macos,windows,terminfo,icons}` 发行资源、嵌入 SDK 与无头测试能力。

## 3. 跨平台构建与实机运行状态矩阵

| 目标平台 | 编译与打包配置状态 | 实际运行验证状态 | 证据分类与说明 |
| :--- | :--- | :--- | :--- |
| `Linux x86_64` | `CMake` + `mod.kova`/`build.kova` + `.tar.zst`/`.deb` 脚本已对齐并本地编译链接通过 | **实机运行已验证**：`kova-terminal`（`--version`/`--smoke`/`--headless` 真实 POSIX PTY + PNG 截图 / 无显示服务 native 退出码 `3`）、`kova-terminal-mux`、`kova-ssh-askpass`、`test_termina37` | 真实 OS PTY + Headless Surface（沙盒无物理 X11/Wayland 显示服务，实窗交互留待桌面机器复核） |
| `Linux aarch64` | CI / Release workflow（`ubuntu-24.04-arm`）纯 Kova 跨架构构建矩阵已覆盖 | 未在本机（`x86_64`）实机运行（单列待 CI / arm64 机器验证） | 构建矩阵就绪，未测实机单列 |
| `macOS arm64` | CI / Release workflow（`macos-15`）+ `.app`/`.dmg` 脚本已对齐（移除应用自建 `.m` 后消费 `kova_ui` AppKit 导出） | 模型契约已测（`AppKitCoord` 单次缩放转换、`Cmd+Q` 系统保留快捷键、菜单与通知降级）；实机 AppKit 窗口单列待 `macos-15` 验证 | 模型契约已验证，实机窗口单列 |
| `Windows x86_64` | CI / Release workflow（`windows-2022`）+ Inno Setup 打包脚本已对齐（移除应用自建 Win32 窗口后消费 `kova_ui` Win32 导出） | 模型契约已测（`compute_win32_client_metrics` 144 DPI 缩放、本机 `%APPDATA%` 配置路径）；实机 Win32/ConPTY 窗口单列待 `windows-2022` 验证 | 模型契约已验证，实机窗口单列 |

## 4. H01（`TERMINA-39`）同机对照与架构债务收敛

- **表面渲染与回读指标（同机对照 `TERMINA-39` / `TERMINA-66`）**：
  - 旧 `cmd/kova_terminal/main.kova` 每帧均执行 `kova_gpu_texture_readback_rgba` + `swizzle_rgba_to_bgra_in_place`（`160x48@1x` 每帧固定回读并重排 `4,177,920 B`）。
  - 迁移至 `TerminalDesktopComposition` + `TerminalPublicSurfacePresenter` 后，稳态呈现 `readback_count == 0`、`full_color_swizzle_count == 0`，光标移动仅提交 `1,088 B`（下降 `99.974%`），2 行局部输出更新仅提交 `175,168 B`（下降 `95.807%`）。
- **架构债务单调大幅收敛**：
  - `cmd/kova_terminal/*`、`CMakeLists.txt`、`tests/cli/test_macos_host.m` 与 `scripts/test.sh` 一次性消除 **74 条** 历史架构债务边与 **162 处** 出现（由 `TERMINA-66` 的 `308/739` 大幅收敛至 **`234/577`**，其中 `cmd/kova_terminal/*` 清零）。

## 5. 复现命令与版本回滚对

```bash
env -u BASH_ENV python3 scripts/toolchain.py verify
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main
/tmp/kova-bin/test_termina37
/tmp/kova-bin/kova-terminal --version
/tmp/kova-bin/kova-terminal --smoke
env -u DISPLAY -u WAYLAND_DISPLAY /tmp/kova-bin/kova-terminal   # 预期退出码 3（拒绝无显示服务假成功）
/tmp/kova-bin/kova-terminal --headless --cmd "printf 'HELLO_PUBLIC_DESKTOP_HOST\n'" --screenshot /tmp/kova-bin/t37_shot.png
```

- **版本回滚对**：
  - `jihuayu/terminal` 回滚基线：`feat/termina-66-public-surface-font`（`08bbd38577685594c2d39c0fdeeb86a5b84077f8`）
  - `kova-pl/ui` 配套基线：`34ad2dc287b667ab137f1f4c183ef27e5393e10b`（`kova` 编译器 `c553379fedce012616b94531eed01b7945a6a616`）

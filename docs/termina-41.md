# TERMINA-41 · 实现 DLL / dylib / so 的显式启用与首次使用加载（H04）

## 1. 两个源版本与锁定基线

- `jihuayu/terminal` 基线：`2cd453ad28b967905b4b2f3247bd08b209245c08`（堆叠于 `feat/termina-63-decouple-agent-decorations` @ `5ac2f41f061b652638235876a9e76edca065e282`）
- `kova-pl/kova` 编译器：`c553379fedce012616b94531eed01b7945a6a616`
- `kova-pl/ui` 视图与系统 PAL：`c5ebc5e5fda758cef5ddeb07aa8517f1f36fb52b`
- 冻结插件 C11 ABI 头文件：`include/terrim/plugin_v1.h`（SHA-256 `bd81d93dd9476d00270c81bffc42f2a7726634a6065e934a8d63ee9555d93923`，零修改）

## 2. 架构设计与状态机契约

1. **独立于工作台（Workbench-Independent）的注册与加载分离（`x/terminal/plugin/loader.kova`）**：
   - `x.terminal.plugin.loader` 位于 `isolated` 核心插件层，零 `x.terminal.workbench` / `x.terminal.view` / `x.terminal.agent` 依赖。
   - 宿主显式调用 `register_manifest` 注册 JSON 清单描述符（校验 `id`、`abi == 1`、`mode == "in-process"`、`required == ["host-directory"]` 与合法 C 符号 `entry`），由宿主配置 `PluginHostSettings` 独占决定启用状态、动态库路径、信任标记与能力授权。
   - **禁用态与注册态零开销**：未启用（`Disabled`）、安全模式（`safe_mode = true`）、持久化重启禁用（`PluginRestartPersistence`）以及已启用但尚未首次打开功能（`Available`）时，均执行 **0 次目录扫描、0 次后台轮询、0 次 `dlopen`/`LoadLibraryW`**。
2. **严格状态流转与并发首次打开合并**：
   - 状态机严格遵循：`Disabled -> Available -> Loading -> Ready | Failed -> Stopped`。
   - 同一插件的并发首次请求（包括协程分步 `begin_lazy_open` 与多线程互斥 `open_on_first_use`）合并至同一 `scope_generation` 加载票据，仅触发 **1 次**动态库加载与 **1 次** `provider->open(generation, granted, &handle)`；已处于 `Ready` 时的重复打开直接复用现有句柄。
3. **作用域生命周期、迟到结果拒绝与保留至进程退出**：
   - 先读取 `terrim_plugin_v1` 首字 `size`（校验 `>= 56`）再读取 56 字节已知前缀与 5 个必需函数指针，并经 `PluginGate` 执行单飞准入、超时判定与 `cancel`。
   - `stop_plugin_scope` 立即断开关联订阅（`connected = false`）、撤销 `PluginGate` 准入、取消在途请求、调用 `provider->close(instance)` 并清空 `scope_generation`，确保任何迟到的旧代际完成信封均返回 `Decision.Stale` 被拒绝。
   - 首版遵循契约不执行 `dlclose`/`FreeLibrary` 热卸载，保留库映像至进程退出；单插件缺库、ABI 不兼容或 `open` 初始化失败仅将该插件置为 `Failed`，不影响其余插件与终端主路径；进程内崩溃按契约不承诺隔离。

## 3. 三平台动态库编译样例（Linux `.so` / macOS `.dylib` / Windows `.dll`）

使用冻结的 `include/terrim/plugin_v1.h` 导出 `terrim_plugin_query`：

```c
#include "terrim/plugin_v1.h"
#if defined(_WIN32)
#  define TERRIM_EXPORT __declspec(dllexport)
#else
#  define TERRIM_EXPORT __attribute__((visibility("default")))
#endif

TERRIM_EXPORT const terrim_plugin_v1 *terrim_plugin_query(uint32_t requested_abi);
```

- **Linux (`.so`)**：`cc -std=c11 -pedantic -Wall -Wextra -Werror -shared -fPIC -I include provider.c -o libhosts.so`（通过 `dlopen(path, RTLD_NOW | RTLD_LOCAL)` + `dlsym` 加载）
- **macOS (`.dylib`)**：`clang -std=c11 -pedantic -Wall -Wextra -Werror -dynamiclib -fPIC -I include provider.c -o libhosts.dylib`（通过 `dlopen` + `dlsym` 加载）
- **Windows (`.dll`)**：`clang -std=c11 -shared -I include provider.c -o hosts.dll` 或 `cl /std:c11 /LD /I include provider.c /Fe:hosts.dll`（通过 UTF-8 转 UTF-16 `LoadLibraryW` + `GetProcAddress` 加载）

## 4. 复现命令与故障覆盖矩阵

```bash
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main
deps/terminal-sdk/bin/kova build tests/plugin/test_lazy_loader_cli.kova \
  --system-libs --link-lib=build/libkova_ui_sys_pal_static.a \
  --link-lib=-ldl --link-lib=-lpthread --link-lib=-lm \
  -o build/test_plugin_loader
python3 tests/plugin/test_lazy_loader.py
python3 tests/plugin/test_abi.py
```

- **已验证故障与边界用例**：
  1. `MissingLibrary`：路径 `/nonexistent/terrim_missing_v1.so` -> `Failed(MissingLibrary)`，同注册表内 `terrim.hosts` 保持 `Ready` 正常服务。
  2. `AbiIncompatible`：真实编译 `abi = 2` 的 `.so` -> `Failed(AbiIncompatible)`，不调用任何回调指针。
  3. `OpenInitFailed`：真实编译 `open()` 返回 `TERRIM_FAILED (-6)` 的 `.so` -> `Failed(OpenInitFailed)`。
  4. `Cancel`：在 `TERRIM_PENDING` 期间调用 `cancel_active_request` -> 投递立即抑制（订阅收到 `0` 条），随后新请求正常完成并返回校验通过的 `LIST_HOSTS` JSON。
  5. `SafeMode` & `RestartDisabled`：`safe_mode = true` 启动与 `stop_plugin_scope(..., disable_for_restart=true)` 重启后均落入 `Disabled` 且库加载数为 `0`；停止后旧代际迟到信封被拒绝（`total_late_results_rejected == 1`）。

## 5. 库加载数量与相对关闭功能的冷启动性能对比（Linux x86_64 实测）

| 阶段 / 对照组 | 状态 | `/proc/self/maps` 插件库加载数 | `dlopen` 次数 | 目录扫描 / 后台轮询 | 实测耗时 (`ns` / `µs`) | 相对禁用态冷启动差异 |
| --- | --- | --- | --- | --- | --- | --- |
| 关闭插件功能（对照组） | `Disabled` | **`0`** | `0` | `0` / `0` | `1,790 ns` (`1.79 µs`) | 基线 (`0.00 µs`) |
| 显式启用并注册清单（首次打开前） | `Available` | **`0`** | `0` | `0` / `0` | `5,304 ns` (`5.30 µs`) | `+3.51 µs`（纯内存清单登记，零 I/O 零 `dlopen`） |
| 安全模式启动（强制屏蔽全部插件） | `Disabled` | **`0`** | `0` | `0` / `0` | `39,859 ns` (`39.86 µs`) | 零动态库加载 |
| 首次打开主机目录功能（8 路并发合并） | `Loading -> Ready` | **`1`** | `1` | `0` / 按需单飞 | `329,097 ns` (`329.10 µs`) | `329.10 µs` 动态加载开销被 100% 推迟至首次打开功能时 |
| 已就绪后重复打开（含 4 个 OS 线程并发） | `Ready` | **`1`** | `1`（无新增） | `0` / `0` | `2,323 ns` (`2.32 µs`) | 零重复加载 |

## 6. 回滚点

- 如需回退本分支，切回前置堆叠分支 `feat/termina-63-decouple-agent-decorations`（提交 `5ac2f41f061b652638235876a9e76edca065e282`），冻结的 `include/terrim/plugin_v1.h`、`x/terminal/plugin/contract.kova` 与 380 个终端 C ABI 导出完全无改动。

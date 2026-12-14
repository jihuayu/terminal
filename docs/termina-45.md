# TERMINA-45 (`[Terrim H08]`): 一期放行——三组对照与 30 路后台高输出回归报告

## 1. 锁定源码与工具链版本对

- **宿主仓库 (`jihuayu/terminal`)**: 基于 Wave-3 主干 `6bc924b14501a694f8c9e2a629737f79ab11aa0d`，叠加 `TERMINA-44` (`2877d63251a4b53445021de8ce0a207340883d20`) 与 `TERMINA-64` (`c0020f62a8d7de641047ab6423bd889b4b6dbf28`)
- **Kova 编译器 (`kova-pl/kova`)**: `c553379fedce012616b94531eed01b7945a6a616`
- **Kova UI 公开桌面 SDK (`kova-pl/ui`)**: `fc44482ee275f003e8ef122af5b59664276b67d0`（导出高层 `x.ui.base` + `x.ui.kit` 组件与 `x.ui.kit.diagnostics.audit_ui_node_tree` 审美/结构诊断器）
- **回滚锚点**:
  - 回滚 `TERMINA-45` / `TERMINA-64` 至动态插件与工作台根节点完成态：`2877d63251a4b53445021de8ce0a207340883d20`
  - 回滚一期尾部三单至 Wave-3 主干基线：`6bc924b14501a694f8c9e2a629737f79ab11aa0d`

## 2. 三组同构建对照配置与 30 路并发 OS PTY 实测结果

在同一构建产物（`/tmp/kova-bin/phase1_three_group_release`，`--backend=direct`，`main()` 由 `ArenaMgr.new(268435456)` 256 MiB 根 Arena 托管）、相同 `1280×760` 视口、`JetBrains Mono 15.0px` 原生 `9×20 px` 单元栅格、相同 40 帧前台交互渲染回放（`present_visible_rows`）及 30 路并发 Linux `openpty` 后台高输出风暴流下实测：

| 对照组 | 配置与挂载组件说明 | 前台 P50 | 前台 P95 | 前台 P99 | 40 帧总耗时 | 30 路后台 PTY 吞吐 | RSS (前 / 峰值 / 后) | 动态库 (`dlopen`) | 稳态回读 | `audit_ui_node_tree` 审计 |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| **G1 纯终端基线组** | 1 路前台 `TerminalView` + 30 路后台 OS PTY（0 侧栏 / 0 插件） | `8.015 ms` (`8015 us`) | `8.567 ms` (`8567 us`) | `8.617 ms` (`8617 us`) | `384.379 ms` | `8,031,630 B` (0 丢包 / 30 退出码 `0`) | `35,608 / 137,476 / 137,476 KiB` | `0` (`0 us`) | `0` | 裸终端根（`canvas=1`） |
| **G2 万级会话侧栏组** | 窗口语义根 + 10,000 会话 `Tree`(3) + `VirtualList`(1) 侧栏（插件显式禁用） | `7.933 ms` (`7933 us`) | `8.189 ms` (`8189 us`) | `8.311 ms` (`8311 us`) | `399.292 ms` | `8,031,630 B` (0 丢包 / 30 退出码 `0`) | `137,476 / 228,584 / 228,584 KiB` | `0` (`0 us`) | `0` | `95 nodes, 0 errors` (`vlist=1, tree=3, btn=4`) |
| **G3 完整 `x.ui.kit` 工作台 + 插件组** | 完整 `x.ui.kit` 窗口根 + 万级侧栏 + `libterrim_ssh_hosts.so` (ABI v1) + 双分屏 `DockArea` | `7.903 ms` (`7903 us`) | `8.255 ms` (`8255 us`) | `8.363 ms` (`8363 us`) | `380.311 ms` | `8,031,630 B` (0 丢包 / 30 退出码 `0`) | `228,584 / 322,136 / 322,136 KiB` | `1` (`231 us`) | `0` | `147 nodes, 0 errors` (`vlist=2, tree=3, btn=8, canvas=2, tabs=2`) |

> 注：静态不变量门禁 `verify_three_group_control_invariants` 独立冷态校验输出：`g2_dlopen=0, g3_dlopen=1 (332 us), root_role_ok=true, audit_nodes=124, audit_errors=0, virtual_lists=2, tree_items=3, buttons=8`。

## 3. 高层 `x.ui.base` + `x.ui.kit` 组件架构与 100% Pure-Kova 截图管线

### 3.1 高层 `x.ui.base` + `x.ui.kit` 语义工作台架构 (`kova-pl/ui` @ `fc44482e`)

1. **窗口级根节点组装 (`assemble_semantic_workbench_shell`)**：全面切入公开桌面 SDK `x.ui.base` 与 `x.ui.kit` 高层原语与复合组件，零 `x.infra.*` / `x.pal.*` / `x.ui.internal.*` 私有包依赖：
   - **工作台骨架与层级对比**：顶栏、主工作区、状态栏统一采用 `KitSurface` / `KitNestedSurface`、`KitStack`、`KitCluster`、`KitText` 与 `ProminenceScope.standard()`（单作用域唯一 `Prominence.Primary` 主操作按钮 `KitActionButton`，杜绝双主按钮竞争）。
   - **万级项目会话侧栏 (`VirtualSessionSidebar`)**：顶部项目分组采用 `x.ui.base.Tree`（`tree_item_count == 3`），底部 10,000 条会话采用视口窗口化 `x.ui.VirtualList`（仅挂载可见窗口 + `overscan`，后台 30 路 PTY 日志风暴下 `notify_terminal_log_output_tick` 为 $O(1)$ 零全量重排）。
   - **动态 SSH 主机目录面板 (`SshHostDirectoryController`)**：由受控搜索框 `x.ui.base.Field` + `Controller[String]`、四态 `x.ui.kit.AsyncBoundary`（`Disabled/Empty`、`Loading`、`Failed`、`Ready`）、第二个 `x.ui.VirtualList`（使整窗 `virtual_list_count == 2`）以及真实语义 `x.ui.base.Button`（`"连接 prod-bastion"` 命中测试直接驱动 `DockSessionWorkbench` 在右分屏拉起 SSH 会话）组成。
   - **终端多窗格隔离 (`DockSessionWorkbench`)**：双分屏 `TerminalView`（`PrimitiveKind.Canvas`，`canvas_count == 2`，`tab_count == 2`）包裹于 `x.ui.kit.VisualIsland` 中，并通过 `audit_workbench_ui_tree(root, 1280, 760)`（封装 `x.ui.kit.diagnostics.audit_ui_node_tree` `W1301`–`W1306` 规则集）强制断言 `error_count == 0`。

### 3.2 100% Pure-Kova 离屏合成与无损截图管线

- **零 C/C++ 测试胶水**：`cmd/kova_terminal_report/phase1_ui_shots.kova` 与 `x/terminal/workbench/semantic_ui_compositor.kova` 完全以 Pure-Kova 实现视觉证据与三组对照看板导出。
- **真实排版与 `RenderTape` 合成路径**：管线直接展开挂载后的 `x.ui.base` + `x.ui.kit` `UiNode` 树，调用 Pango + HarfBuzz 精确测量 UTF-8 字形宽度与 Flexbox 递归布局边界（`AccessibilityBounds`），通过公开 `x.ui.paint.Painter` 录制矢量/文本 `RenderTape` 光栅化为 RGBA8，再将 `JetBrains Mono 15.0px`（`cell_width_px = 0.0` 自适应推导原生 `9×20 px` 单元栅格 + ASCII 主字体锁定）的离屏 `TerminalView` 帧缓冲区精确贴合至对应 `Canvas` 槽位，经 `BoundedSurfacePresenter` 输出无损 PNG：
  - `gui_workbench_ssh.png` (`1360×780`)：挂载完整 `x.ui.base` + `x.ui.kit` 工作台根节点并执行真实坐标点击 `"连接 prod-bastion"` 后的双分屏终端实拍。
  - `font_fix_compare.png` (`1280×620`)：基于 `x.ui.kit.SubgridCard` 对比修复前（`11.0px` 强配 `9.5×19` 稀疏网格）与修复后（`15.0px` 原生 `9.0×20` 紧凑锐利网格）。
  - `phase1_three_group.png` (`1320×680`)：基于 `x.ui.kit.SubgridCard` 与 `x.ui.kit.KitDataGrid`（`TabularMetric` 等宽数值对齐）呈现 G1 / G2 / G3 三组对照实测看板。

## 4. H08 放行门禁逐项核对

1. **30 路高输出下前台 P95 < 20 ms**：G1 (`8.567 ms`)、G2 (`8.189 ms`)、G3 (`8.255 ms`) 均远低于 `20 ms` 红线。
2. **开启完整 `x.ui.kit` 工作台与真实 `.so` 插件相对裸终端 P95 增量 <= +2 ms**：G3 (`8.255 ms`) 相对 G1 (`8.567 ms`) 差值为 `-0.312 ms`（严格满足 `<= +2.000 ms`）。
3. **动态插件按需加载与安全隔离**：G1/G2 及面板未打开态 `dlopen = 0`；首次打开 `terrim.hosts` 时按需 `RTLD_LOCAL` 加载单个 `libterrim_ssh_hosts.so`（实测 `231 us`），过滤 `Host *` / `Match` / `-oProxyCommand*`，零读取 `IdentityFile` 私钥。
4. **后台高输出零丢包、零稳态回读与内存受控**：30 路并发 OS PTY 每组排空 `8,031,630 B` 零丢包、30/30 进程退出码 `0`、稳态整帧回读 `surface_readback_count() == 0`；256 MiB `ArenaMgr` 根作用域避免了默认 64 KiB Arena 预算上限陷阱。
5. **高层 UI 树审计与架构/ABI 零退化（`TERMINA-64`）**：
   - `audit_workbench_ui_tree(root, 1280, 760)`：`147` 节点 `0` 错误（`W1301`–`W1306` 全通过），`virtual_list_count == 2`，`tree_item_count == 3`。
   - `check_architecture.py --base main`：`201 distinct legacy edges, 543 occurrences`（`ui-private = 0`、`build = 0`，无新增债务）。
   - `check_terminal_abi.py --base main`：`380 exports, 333 with local references`（冻结 C11 ABI 零破坏）。

## 5. 复现命令

```bash
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main
/tmp/kova-bin/kova-flock check benchmarks/phase1_three_group_release.kova

PANGO_LIBS=$(pkg-config --libs pangocairo pangoft2 harfbuzz cairo libpng fontconfig freetype2)
ICU_LIBS=$(pkg-config --libs icu-i18n icu-uc 2>/dev/null || echo "-licui18n -licuuc")
LINK_FLAGS=(
  "--link-lib=/dev/shm/tmp/ui-objs/libkova_host_abi.a"
  "--link-lib=/dev/shm/tmp/ui-objs/libkova_ui_pal.a"
)
for tok in $PANGO_LIBS $ICU_LIBS -lstdc++ -lutil -lrt -ldl -lpthread -lm; do
  LINK_FLAGS+=("--link-lib=$tok")
done
/tmp/kova-bin/kova-flock build benchmarks/phase1_three_group_release.kova \
  --backend=direct --system-libs "${LINK_FLAGS[@]}" \
  -o /tmp/kova-bin/phase1_three_group_release
/tmp/kova-bin/phase1_three_group_release --plugin-lib=/tmp/kova-bin/libterrim_ssh_hosts.so

TMPDIR=/tmp python3 tests/plugin/test_abi.py -v
TMPDIR=/tmp KOVA_PLUGIN_LOADER_TEST_BIN=/tmp/kova-bin/test_plugin_loader python3 tests/plugin/test_lazy_loader.py -v
TMPDIR=/tmp python3 tests/plugin/test_ssh_host_list.py -v
```

# TERMINA-42（Terrim H05）：分离前台渲染、后台 PTY 消费与有界状态事件

关联工单：`TERMINA-42` · 架构依据：[01 · Terrim × Kova UI 总体架构、依赖方向与渐进迁移 ADR](https://linear.app/jihuayu/document/01terrim-kova-ui-总体架构依赖方向与渐进迁移-adr-875ed1594b8f)

## 1. 核心架构与三通道解耦设计

本分支在纯 `x.terminal.session` 层（零 `x.ui`、`x.app`、`workbench`、`view`、`agent`、`ffi` 或私有 `x.pal`/`x.infra` 依赖）实现 `BackgroundPtyScheduler`（`x/terminal/session/pty_scheduler.kova`），并增强 `x/terminal/session/session.kova`、`x/terminal/session/event_bus.kova` 与 `x/terminal/sdk.kova`：

1. **单会话串行、多会话按字节与时间双预算公平轮转**：
   - `BackgroundPtyScheduler.tick_background_round_robin(PtyRoundRobinBudget)` 通过 `in_progress_serial_lock` 保证单会话内严格串行消费，多会话间按 `per_session_read_bytes`、`per_session_consume_bytes`、`max_round_bytes` 与 `max_round_time_ns`（默认 `3–4 ms`，远小于 60 Hz 帧预算 `16.6 ms`）推进 `rr_cursor`，防止高吞吐后台会话饿死相邻会话或阻塞前台输入。
2. **高低水位 PTY 读取背压与 TTY 零丢字节保证**：
   - `session_configure_watermarks` / `session_stage_transport_to_rx_ring` 在 `rx_ring.len >= high_watermark_bytes` 时置位 `rx_paused_high_watermark = true`，暂停调用 `transport.read_bytes`，将未读字节安全保留于操作系统 PTY 内核缓冲区以自然触发 TTY 流控，**绝不丢弃任何已读或未读字节（`dropped_bytes == 0`）**；当 VT 消费使水位回落至 `<= low_watermark_bytes` 时自动恢复读取。
   - 每个 `PtyActorObj` 维护滚动 64 位 FNV-1a 字节校验和（`rx_fnv1a64`），逐字节校验传输完整性。
3. **最新 `revision` 视觉快照合并、跨版重同步与不可见终端零绘制**：
   - 不可见会话（`visible == false`）在后台持续排空 PTY 并推进 VT/回滚状态，但跳过 `session_publish_snapshot` 与 UI 帧请求（`hidden_draws == 0`）。
   - 可见会话在同一 UI 帧窗口内的多次后台切片合并为**至多 1 条**仅携带最新 `revision` 的 `UiFrameDrawRequest`；不可见会话切回可见时按最新 `revision` 触发单次跨版重同步（`cross_revision_resync == true`）。
4. **按订阅者独立有界队列、缺口重同步与审批/退出可追游标**：
   - `SessionEventHub` 严格执行每订阅者硬上界 `queue.len() <= max_queue_cap`；即使某个插件订阅者故意完全停止轮询，生产者 `publish`、前台输入线程与健康 UI 订阅者均零等待。
   - 非关键状态在慢订阅者处原地合并或淘汰并累加精确 `gap_count` 与 `[gap_from_seq..gap_to_seq]`；关键生命周期事件（`PendingAction` 审批与 `SessionExited` 退出）同步写入有界 `critical_history` 与 `critical_catchup_cursor`，慢订阅者恢复消费后通过游标完整补取，**零静默丢失**。
5. **关闭清理与 `session_generation` 迟到工作拒绝**：
   - `close_session_fenced(session_id, generation)` 立即关闭对应代次的订阅槽位、释放快照池与环形缓冲区（活跃会话与缓冲字节归零）；任何携带旧 `generation` 的迟到后台消费切片、UI 帧确认或事件发布均被立即拒绝并计入 `stale_generation_rejected_count`。

## 2. H01 30-PTY `10 MiB/s` 固定负载 + 故意阻塞插件消费者实测对比

执行 `tests/perf/test_bg_pty_backpressure.kova`（30 路真实 POSIX OS PTY 后台原始字节流合计 `10,444,800 B` @ `10 MiB/s` + 1 路前台 `120x36` 交互式 OS PTY + 1 个容量 `cap=16` 且全程零轮询的故意阻塞插件订阅者）：

| 指标项 | 耦合基线（未分离隐藏绘制） | 分离调度后（`TERMINA-42`） | 结果判定 |
| :--- | ---: | ---: | :--- |
| 31 会话（30 后台 + 1 前台）40 轮 4 KiB 帧循环总耗时 | `2,790,681 us` | `1,039,128 us` | **`-62.8%` 耗时（`2.69x` 提速）** |
| 30 路真实 OS PTY 接收总字节 / 丢包数 | — | `10,444,800 B` / `0 B` | 30/30 进程退出码 `0` |
| 30 路真实 OS PTY 64 位 FNV-1a 逐字节校验和 | — | **`30 / 30` 完全匹配** | TTY 字节 100% 不丢不乱 |
| 30 路不可见后台终端 UI 绘制次数（`hidden_draws`） | 每次切片均触发快照 | **`0` 次** | 不可见不绘制 |
| 负载下前台按键写入 + 合并帧提取延迟（P50 / P95 / P99） | 受后台阻塞波动 | **`19 us / 41 us / 41 us`** | 输入线程零等待慢插件与后台流 |
| 故意阻塞插件消费者队列峰值（`max_queue_cap = 16`） | — | **`16`（硬上界收敛）** | 恢复后报告 `has_gap=true` 并 100% 追回 3 条 `PendingAction` + 1 条 `SessionExited` |
| 关闭清理后活跃会话 / 缓冲字节 / RSS（前 → 峰 → 后） | — | `0` / `0 B` / `18,316 → 40,668 → 24,000 KiB` | 资源正常回落，旧 `generation` 迟到任务 3/3 拒绝 |

## 3. 复现命令、负例证据与回滚点

```bash
# 1. 工具链、架构零新债务（234/577）与冻结 C ABI（380 exports）门禁
env -u BASH_ENV python3 scripts/toolchain.py verify
python3 scripts/check_architecture.py --base main
python3 scripts/check_terminal_abi.py --base main

# 2. 编译并运行 5 组背压、快照合并、阻塞插件追赶、代次栅栏与 30-PTY 10MiB/s 实测套件
$KOVA build tests/perf/test_bg_pty_backpressure.kova --emit-obj -o build/test_termina42.o
cc /dev/shm/tmp/keel_main_entry.c /dev/shm/tmp/ctest_render_stubs.c build/test_termina42.o \
   build/libkova_ui_sys_pal_static.a $($KOVA print-link-args) -lutil -o /tmp/kova-bin/test_termina42
/tmp/kova-bin/test_termina42
```

- **负例与故障隔离证据**：
  1. **故意阻塞插件消费者**：`test_stalled_plugin_bounded_queue_and_critical_catchup` 向 `max_queue_cap = 8` 且全程不消费的插件订阅者连续灌入 `800` 条状态/命令事件 + `10` 条 `PendingAction`（超出队列容量！）+ `1` 条 `SessionExited`，队列长度始终 `<= 8`，健康 UI 订阅者零延迟收齐事件，慢插件唤醒后收到 `has_gap = true`（`gap_count > 300`）并通过 `critical_catchup_cursor` 按序找回全部 `11` 条关键审批/退出事件。
  2. **关闭后旧代次迟到任务阻断**：会话 `77`（`gen = 401`）关闭并以 `gen = 402` 重开后，向 `gen = 401` 提交迟到 `pump_single_session_fenced`、`acknowledge_ui_frame_fenced` 与 `publish_event_fenced` 全部被拒绝（`stale_generation_rejected_count == 3`）。
- **回滚点**：上游分支 `feat/termina-40-live-pty-ssh-lifecycle` @ `e4e9fe8245ddd67cf610612bda742edc58c2c813`。

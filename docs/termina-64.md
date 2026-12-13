# TERMINA-64 (`[Terrim H00-08]`): 清零桌面私有依赖与模块独立嵌入验收

## 1. 清零成果
- **`ui-private` 债务**: `29 -> 0`（全仓 `cmd/**`、`x/terminal/**`、`tests/**`、`benchmarks/**` 彻底清零 `x.infra.render` 与 `x.pal.sys` 私有包导入）。
- **`build` 私有构建边**: `5 -> 0`（移除 `CMakeLists.txt`、`build.kova`、`scripts/test.sh` 中对 `${KOVA_UI_DIR}/x/{infra,pal}` 与 `deps/kova-ui/src/pal/sys_pal.c` 的全部私有引用，仅消费导出 `desktop-sdk/` 产物）。
- **全仓架构遗留边**: 从 `234 distinct edges / 577 occurrences` 单调下降至 **`201 distinct edges / 543 occurrences`**，380 个导出 C ABI 符号保持 100% 兼容。

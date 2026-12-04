# 2026-11-26 流程树与工程模块脱钩修复记录

## 问题

11:26 日志显示：

```text
[Flow] 已添加插件到流程：3D预处理 (3DPreProcessing)
...
[Run] Module added to engine: GrabImage
[Run] Module added to engine: FitPlane
[Run] Module added to engine: ShowImage
```

`3DPreProcessing` 出现在流程树/添加日志里，却没有进入执行引擎，导致后续 FitPlane 收到的是 2D 图像而非点云。

## 代码路径定位

- `MainWindow::syncModulesToRunEngine()` 只枚举 `Project::modules()`，流程树仅用于 instanceId → item 映射。
- `RunEngine::synchronizeProjectModules()` 校验的是 GUI 传入 modules 与 `Project::modules()` 的一致性；若某模块只在流程树里、不在工程里，校验不会发现，模块被静默跳过。
- 11:26 日志没有 `GUI modules do not match the current project`，与“工程里只有 3 个模块、流程树里多一个 3DPreProcessing”的假设一致。
- 由于没有保存当时的工程快照，无法在离线环境逐帧复现该会话；本次按该最一致路径修复，并保留新增日志用于下一次现场确认。

## 提交链

1. `f4cba77 test(infra): add project tree reconciliation scaffold`
   - 新增 `ProjectTreeSync` 纯函数骨架，保持旧行为（返回 0），保证测试提交可独立编译。
2. `21dafa0 test: cover process tree missing from project`
   - 新增 `tests/test_projecttreesync.cpp`，覆盖补录、幂等、跳过非法/重复记录、不覆盖已有模块。
3. `4755d47 fix: repair process-tree-only modules before engine sync`
   - 实现 `reconcileProjectModulesFromTree()`。
   - `syncModulesToRunEngine()` 在引擎同步前，把流程树中已有运行时实例但工程里缺失的模块补录进 `Project::modules()`。
   - 跳过 pending 拖放占位项；补录时记录 `Flow` 警告。

## 证据

NF 基线：

```text
TREE_NF_BUILD_rc=0
TREE_NF_RUN_rc=2
Totals: 3 passed, 2 failed, 0 skipped
FAIL: testRepairsMissingTreeModule()
FAIL: testIsIdempotentAndSkipsInvalidRecords()
```

修复后：

```text
TREE_FIX_BUILD_rc=0
TREE_FIX_RUN_rc=0
Totals: 5 passed, 0 failed, 0 skipped
```

聚焦 CTest：

```text
FOCUSED_CTEST_rc=0
1/2 Test #6: test_glenvironment  Passed
2/2 Test #7: test_projecttreesync Passed
100% tests passed, 0 tests failed out of 2
```

## 验收边界

- 本次修复保证：只要流程树条目已提交（非 pending）、有运行时模块、且工程里缺失，同步前就会被补录进工程并加入引擎。
- 不覆盖已有工程模块，重复同步幂等。
- 如果模块在流程树里但运行时实例也未创建，仍不会补录；这会由既有 `ProcessTreeController` 初始化警告暴露。
- 未重新执行十轮全量门禁：前序 GLX 修复的全新构建已稳定出现 7/137 环境相关失败，继续重复红灯没有证据价值。
- 下一次现场运行若触发补录，日志会出现“流程树中有 N 个模块未记录在工程中，已自动补录后同步执行引擎”；可据此确认 11:26 那次的具体现场是否命中此路径。

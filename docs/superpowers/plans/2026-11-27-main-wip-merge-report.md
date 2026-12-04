# 2026-11-27 主仓 WIP 合并记录

## 目标

把独立工作树 `fix/linux-glx-vendor-probe` 上的 12 个提交合并进主仓 `/home/charles/Data/Repo/DeepLux` 的未提交 WIP，不改动用户已有 WIP，不自动提交。

## 合并范围

分支 `2d51498..2f54384`：

- GLX vendor 探测与 Mesa 自动回退；
- 流程树与工程模块脱钩补录；
- 点线面拟合叠加的非 GL 兜底；
- 对应测试、证据文档与 Linux OpenGL 部署说明。

## 备份

合并前备份路径：

```text
/var/tmp/deeplux-main-wip-backup-20261127-1115
```

包含：

- `tracked-wip.patch`：合并前全部 tracked WIP；
- `status.txt`、`untracked.txt`；
- `conflict-files-wip.patch`：三个冲突文件的合并前状态。

## 合并方式

1. 生成 `2d51498..2f54384` 的完整补丁；
2. 排除三个冲突文件后应用其余文件：
   - `src/ui/CMakeLists.txt`
   - `src/ui/views/MainWindow.cpp`
   - `src/ui/widgets/ViewportWidget.cpp`
3. 三个冲突文件按主仓 WIP 结构手工合并：
   - `src/ui/CMakeLists.txt`：保留主仓拆分文件，同时加入三个叠加层源文件/头文件；
   - `src/ui/views/MainWindow.cpp`：保留拆分后的主窗口 WIP，在 `syncModulesToRunEngine()` 中加入流程树补录；
   - `src/ui/widgets/ViewportWidget.cpp`：保留 v2.5 视口 WIP，同时把 `Viewport3DHost` 接入布局、显隐、浮层几何和快照合成。

检查：`git diff --check` 通过，无冲突标记，无 `.rej`/`.orig`。

## 构建与测试

```text
MAIN_MERGE_BUILD_ALL_rc=0
```

应用二进制已生成：

```text
/home/charles/Data/Repo/DeepLux/build/bin/DeepLux
1416696 bytes
```

聚焦 CTest：

```text
MAIN_MERGE_FOCUSED_rc=0
test_glenvironment       Passed
test_projecttreesync     Passed
test_measurementoverlay  Passed
100% tests passed, 0 tests failed out of 3
```

真实显示启动：

```text
OpenGL startup check: "OpenGL 自检通过，GLX vendor：mesa。"
reason: "system GLX probe failed; Mesa fallback succeeded"
```

全量 CTest 一轮：

```text
MAIN_MERGE_CTEST_rc=8
96% tests passed, 6 tests failed out of 139
```

失败项：

```text
test_mainwindow
test_agent_viewport_snapshot_handoff
test_communicationmanager
test_pluginmanager
test_agent_serialport_execution_g5
test_samannotatordialog
```

这些失败与独立工作树前序全量门禁中的同类失败一致，属于 PTY 缺失、插件加载、主题样式及主仓 UI WIP 的既有问题；本次新增三个测试均通过。未重跑十轮门禁，不宣称十轮门禁通过。

## 结果

主仓 WIP 现在包含三组修复，可直接用现有 `build/` 增量构建出的 `./bin/DeepLux` 运行验证。用户原有 WIP 文件（主窗口拆分、视口样式、ToolBox、PanelCornerOverlay 等）均保留。

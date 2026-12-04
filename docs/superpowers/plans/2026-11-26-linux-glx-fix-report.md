# 2026-11-26 Linux GLX vendor 策略修复执行记录

## 范围

- 工作树：`/var/tmp/deeplux-glx-fix`
- 分支：`fix/linux-glx-vendor-probe`
- 基线：`2d51498`
- 构建目录：`/var/tmp/deeplux-glx-build`
- 不在主仓 `main` 工作树内修改；主仓已有无关 WIP 保持原样。

## 阶段 0：基线与假设校正

独立探针源码：`/var/tmp/deeplux-glx-evidence/gl_widget_probe.cpp`，按 `Viewport3DContent` 的 format（OpenGL 2.1、depth 24、stencil 8）创建 `QOpenGLWidget`。

| 场景 | 证据 | 结论 |
|---|---|---|
| 系统默认 | `glxinfo-system.txt`：`GLX opcode 152 (X_GLXCreateNewContext) BadValue`；`probe-system.txt`：`widget_valid=0`、`initializeGL_called=0` | 系统默认不可用 |
| `__GLX_VENDOR_LIBRARY_NAME=mesa` | `glxinfo-mesa.txt`：Mesa llvmpipe；`probe-mesa.txt`：`widget_valid=1`、`initializeGL_called=1` | Mesa 是本机可用兼容路径 |
| `__GLX_VENDOR_LIBRARY_NAME=nvidia` | `glxinfo-nvidia.txt` 与 `probe-nvidia.txt` 同系统默认失败 | NVIDIA vendor 本机不可用 |

关键校正：`failed to create drawable` 在 Mesa 路径下仍会出现，但 `QOpenGLWidget` 上下文实际创建成功；不能仅凭该字符串判定 3D 必失败。上一轮“强制 Mesa 是主要缺陷”的判断不成立。

## 提交链

1. `8f3eb22 test(infra): add GLX vendor decision scaffold`
   - 加入纯函数策略骨架，保持旧行为（默认 Mesa），供测试独立编译。
2. `cf71fb3 test: cover Linux GLX vendor decision policy`
   - 加入 `tests/test_glenvironment.cpp`，注册到 CTest。
   - NF 基线：`NF_BUILD_rc=0`，`NF_RUN_rc=4`，`Totals: 4 passed, 4 failed`；失败均为 `QCOMPARE` 运行断言。
3. `07061de fix: probe GLX vendor before forcing Mesa`
   - 实现显式策略、已有环境变量保留、系统默认优先、失败自动回退 Mesa。
   - 新增应用内 `--gl-probe` 子进程检测和 GL 不可用中文提示。
   - 新增 `docs/linux-opengl.md`。

## 修复后验证

- 聚焦测试：`FIX_RUN_rc=0`，`Totals: 8 passed, 0 failed`。
- 应用内置探测：
  - `__GLX_VENDOR_LIBRARY_NAME=mesa ./bin/DeepLux --gl-probe`：rc=0。
  - `__GLX_VENDOR_LIBRARY_NAME=nvidia ./bin/DeepLux --gl-probe`：rc=2。
- 真实 `DISPLAY=:1` 启动：
  - 默认：日志 `OpenGL 自检通过，GLX vendor：mesa`，原因 `system GLX probe failed; Mesa fallback succeeded`。
  - `DEEPLUX_GL_VENDOR=system`：明确提示 3D 不可用，2D 不受影响。
  - `DEEPLUX_GL_VENDOR=mesa`：Mesa 兼容路径自检通过。
  - `DEEPLUX_GL_VENDOR=nvidia`：明确提示 3D 不可用。

## 全量门禁

- 全量构建：`FULL_BUILD_rc=0`。
- CTest 注册测试数：137（本次全新构建目录的实际值，不沿用旧构建目录的 97）。
- 第 1 轮：`rc=8`，7 tests failed out of 137；`test_glenvironment` Passed；三个关键运行引擎套件均 Passed。
- 第 2 轮：`rc=8`，7 tests failed out of 137；`test_glenvironment` Passed；三个关键运行引擎套件均 Passed。
- 失败集合在两轮相同：`test_mainwindow`、`test_agent_viewport_snapshot_handoff`、`test_communicationmanager`、`test_pluginmanager`、`test_agent_serialport_execution_g5`、`test_samannotatordialog`、`test_acceptance_flows`。
- 已停止后续 8 轮，避免把稳定红灯重复跑完；**不宣称十轮门禁通过**。

失败原因均为独立环境问题或干净 HEAD 工作树与当前主仓未提交 WIP 的差异，不涉及本次修改的 `main.cpp` 启动路径或 `GlEnvironment`：

- `posix_openpt failed: No such file or directory`：串口 PTY 测试；
- metadata fixture 缺失：验收流程测试；
- 主题/布局断言：干净 HEAD 缺少主仓当前未提交的 UI WIP；
- 相机插件加载：Hikvision/Basler 关闭后的插件管理用例。

新增 `test_glenvironment` 两轮全量 CTest 均 Passed；聚焦测试独立运行结果 8/8。

## 未纳入本次范围

- `3DPreProcessing` 未进入执行引擎的问题另立排查。
- 测量点线面叠加从 `paintGL()` 拆到非 GL 叠层属于后续增强；GL 完全不可用时叠层仍会消失。

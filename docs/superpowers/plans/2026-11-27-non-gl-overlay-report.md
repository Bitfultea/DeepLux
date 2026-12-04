# 2026-11-27 点线面拟合叠加非 GL 兜底执行记录

## 目标

让 GL 上下文创建失败时，3D 视口仍能显示测量点、线、标签和结果信息面板。点云本身仍必须依赖 OpenGL，不在本次替代范围内。

## 提交链

1. `3ac9256 test(infra): add non-GL overlay scaffolding`
   - 新增纯绘制器 `MeasurementOverlayPainter`、透明叠加控件 `MeasurementOverlay3DWidget`、宿主容器 `Viewport3DHost` 的可编译骨架。
   - 将叠加数据结构从 `Viewport3DContent.h` 移到绘制器头文件，保持原调用方包含路径可用。
2. `226a189 test: cover non-GL measurement overlay`
   - 新增 `tests/test_measurementoverlay.cpp`。
   - 覆盖纯绘制器和 `QOpenGLWidget` 上下文失败时的透明叠加控件。
3. `d91d7b6 feat: paint measurement overlay outside GL context`
   - 实现绘制器与透明叠加控件。
   - `Viewport3DContent::paintGL()` 不再绘制测量叠加。
   - `ViewportWidget` 改为把 `Viewport3DHost` 放入视口布局，内部仍保留 `Viewport3DContent*`。
   - `Viewport3DHost` 提供快照合成，保存 3D 图片时把叠加层合成到帧缓冲。
   - `docs/linux-opengl.md` 更新为“GL 失败时点云空、拟合叠加仍可见”。

## 结构

```text
Viewport3DHost（普通 QWidget）
├── Viewport3DContent（QOpenGLWidget，只画点云）
└── MeasurementOverlay3DWidget（透明 QWidget，QPainter 画点线面/标签/信息面板）
```

透明叠加控件设置 `WA_TransparentForMouseEvents`，不阻挡 3D 旋转、平移、缩放和拾取。相机矩阵通过 `Viewport3DContent::overlayProjectionState()` 共享；交互、主题、数据变化和宿主 resize 都会触发叠加层刷新。

## 证据

NF 基线：

```text
OVERLAY_NF_BUILD_rc=0
OVERLAY_NF_RUN2_rc=2
FAIL: testPainterProducesVisibleOverlay()
FAIL: testOverlayWidgetPaintsWithoutGL()
Totals: 2 passed, 2 failed, 0 skipped
```

修复后：

```text
OVERLAY_FIX_BUILD2_rc=0
OVERLAY_FIX_RUN2_rc=0
PASS: testPainterProducesVisibleOverlay()
QWARN: QOpenGLWidget: Failed to create context
QWARN: qt.qpa.backingstore: composeAndFlush: QOpenGLContext creation failed
PASS: testOverlayWidgetPaintsWithoutGL()
Totals: 4 passed, 0 failed, 0 skipped
```

目标：测试运行期间 QOpenGLWidget 上下文确实创建失败，而透明叠加控件仍画出可判别的像素。

聚焦 CTest：

```text
FOCUSED_OVERLAY_CTEST_rc=0
test_glenvironment       Passed
test_projecttreesync     Passed
test_measurementoverlay  Passed
100% tests passed, 0 tests failed out of 3
```

## 验收边界

- 已验证：GL 上下文失败时，纯绘制器和独立叠加控件仍能产生可见点线像素。
- 已验证：`paintGL()` 不再承担测量叠加绘制，因此不会与独立叠加层重复绘制。
- 已实现：快照合成、鼠标事件穿透、相机状态同步、resize 同步。
- 未重跑十轮全量门禁：前序全新构建已稳定出现与本次改动无关的 7/137 环境失败，继续重复红灯没有证据价值。
- 主仓 `main` 的未提交 WIP 未改动；修复位于独立工作树 `/var/tmp/deeplux-glx-fix` 的 `fix/linux-glx-vendor-probe` 分支。

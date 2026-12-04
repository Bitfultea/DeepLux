# Linux OpenGL / GLX 部署与故障排查

## 适用范围

本文只描述 Linux/X11 下的 GLX 行为。Windows 使用 WGL，不受这里的环境变量与 GLX vendor 选择逻辑影响。

DeepLux 的 3D 点云视图基于 `QOpenGLWidget`，需要 X server 提供可用的 GLX 上下文。2D 图像、插件流程和 CLI 不依赖 GLX。

## 环境变量

| 变量 | 作用 |
|---|---|
| `DEEPLUX_GL_VENDOR` | 显式选择策略。`system` 强制使用系统默认；`mesa` 强制 Mesa；`auto` 或不设置表示先探测系统默认、失败后回退 Mesa；其他值作为 GLX vendor 名称原样传递。 |
| `__GLX_VENDOR_LIBRARY_NAME` | Mesa/GLVND 使用的底层 vendor 选择变量。用户已设置时优先保留，应用不会覆盖。 |

优先级：`DEEPLUX_GL_VENDOR` > 已有 `__GLX_VENDOR_LIBRARY_NAME` > 自动探测。

## 自动探测行为

GUI 启动时会先在独立子进程中按 `Viewport3DContent` 使用的格式（`OpenGL 2.1`、深度 24、模板 8）创建 `QOpenGLWidget`：

1. 系统默认可用：不设置任何 vendor 变量。
2. 系统默认不可用、Mesa 可用：自动设置 `__GLX_VENDOR_LIBRARY_NAME=mesa`。
3. 两者都不可用：保持系统默认，给出中文提示；2D 功能仍可使用。

探测在子进程完成，不会在 GL 初始化后尝试进程内切换 vendor。

## 常见日志

### `libGL error: glx: failed to create dri3 screen` / `failed to load driver: nouveau`

Mesa 尝试 DRI3/nouveau 失败后回退软件渲染。若后续 `QOpenGLWidget` 可创建成功，这只是 noisy warning，不代表 3D 一定不可用。

### `failed to create drawable`

字符串来自 `libGLX_mesa.so.0`，不是 DeepLux 源码。单独出现不能判定上下文创建失败，应结合应用启动自检结果判断。

### `QOpenGLWidget: Failed to create context`

`QOpenGLWidget` 真实上下文创建失败。此时 3D 点云不可用；应用会提示用户检查显卡驱动或远程 X 配置。

### `foo: Sorry, can not handle images with 32-bit samples.`

libtiff 对 32-bit float TIFF 的一次读取尝试失败。DeepLux 随后通过 OpenCV 读取点云时通常仍可成功，属于非致命信息。

## 诊断命令

```bash
DISPLAY=:1 glxinfo -B
DEEPLUX_GL_VENDOR=system DISPLAY=:1 ./bin/DeepLux --gui
DEEPLUX_GL_VENDOR=mesa DISPLAY=:1 ./bin/DeepLux --gui
```

应用启动日志会打印最终 vendor 策略和探测结果。排查远程 X 或无头机器时，应先确认 `DISPLAY` 指向的 X server 具有可用 GLX 扩展。

## 已知限制

- 点云渲染必须依赖 OpenGL；GLX 完全不可用时无法用纯 QPainter 替代。
- 测量点线面、标签和结果信息面板由独立透明 QWidget 绘制；GL 上下文失败时点云为空，但拟合叠加仍可显示。
- 3D 快照会把该透明叠加层合成到点云帧缓冲中；点云帧缓冲不可用时仍按原有逻辑回退到 2D 图像。
- 3D 模块是否进入执行引擎与 GLX 可用性是两个独立问题，需分别排查。

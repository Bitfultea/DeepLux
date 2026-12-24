# DeepLux Vision

面向工业现场的跨平台机器视觉软件（C++17 / Qt 5.15 & Qt 6 / OpenCV / Eigen3 / OpenGL）。以可视化流程组织图像采集、2D/3D 处理、检测测量与设备控制，算法以动态插件交付，内置多视窗显示、受控 AI Agent 与 SAM 快速标注。

![DeepLux 主界面（深色主题）](docs/images/main-window-dark.png)

> 实时构建基线、测试证据与未完成验收项统一维护在 [docs/STATUS.md](docs/STATUS.md)。

## 核心特性

- **可视化流程与后台引擎**
  - 流程树与节点画布双向联动，支持多区域裁剪路由、检查器输入源切换与单节点耗时展示。
  - 异步后台执行引擎（`FlowExecutionService` + `RunEngine`），支持单次、单步、循环、断点与交互输入暂停，增量编辑时保留上游结果与单步游标。
- **多视窗与 2D/3D 检视**
  - 支持 1 / 2 / 1+2 / 4 分屏布局、视窗来源绑定（跟随 / 概览 / 固定模块或裁剪区域）、临时单格放大（`Esc` 恢复）以及视窗/画布独立窗口弹出。
  - OpenGL 3D 点云渲染与 LOD 交互优化；支持免建流程的快速测量（两点距离、点到线、线段间距、三点角度/拟合圆、矩形面积）。
- **模块化插件体系**
  - 覆盖图像处理、检测识别、几何测量、标定、3D 算法（默认集成 `HymsonVision3D`）、逻辑控制、通信、变量、系统与相机 10 大领域（仓库含 70 份插件定义，Linux 默认构建 68 个插件）。
  - 构建产物通过 SHA-256 清单锁定加载，并通过参数 Schema 与 ABI 契约测试持续守护。
- **内置受控 Agent**
  - 所有操作通过声明式工具执行（无任意 Shell 权限），写操作经过权限分级、确认卡片、撤销栈与审计日志。
  - 支持多模态视觉闭环调参（2D/3D 视窗截图、像素坐标网格、局部放大、3D 四视图投影、图像/点云统计探针、参数扫描对比表与失败自动回滚）。
  - 支持作用域记忆管理、多会话归档/切换、上下文压缩、`@`/`#`/`$` 补全与 `↑`/`↓` 输入历史。
- **SAM 快速标注**
  - 支持正/负点与框选提示、候选切换、掩膜编辑、会话保存及 LabelMe / YOLO / COCO 导出。
  - 兼容 Python FastAPI 服务与本机 ONNX Runtime（CPU / CUDA）原生推理。

## 快速开始

### 环境要求

| 依赖 | 说明 |
| --- | --- |
| 构建工具 | CMake 3.16+、C++17 编译器（推荐 Ninja + ccache） |
| Qt | 6.6+ 或 5.15.3+（`Core Gui Widgets Network Sql Test Concurrent SerialPort`；Qt6 另需 `OpenGL OpenGLWidgets`） |
| OpenCV | **必需**（缺失时配置阶段报错） |
| Eigen | 3.4（用于 3D 几何与点云计算） |
| ONNX Runtime | 可选；原生 SAM 默认开启，未安装时加 `-DDEEPLUX_NATIVE_SAM=OFF` |
| HymsonVision3D | 可选；默认开启并自动发现 `external/HymsonVision3D`，无需时加 `-DENABLE_HYMSON3D=OFF` |

### 构建与运行

**Linux**

```bash
cmake -S . -B build -G Ninja -DBUILD_TESTS=ON \
  -DDEEPLUX_QT_PATH=/path/to/Qt/6.6.0/gcc_64 \
  -DONNXRUNTIME_DIR=/path/to/onnxruntime
cmake --build build -j$(nproc)

# 同步插件并启动 GUI（或使用 CLI：./scripts/deeplux help）
cmake --build build --target sync-plugins
./build/bin/DeepLux --gui
```

**Windows（Developer PowerShell for VS）**

```powershell
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DDEEPLUX_QT_PATH=C:/Qt/6.8.3/msvc2022_64 `
  -DOpenCV_DIR=C:/opencv/build -DEigen3_DIR=C:/deps/eigen3 `
  -DBUILD_TESTS=OFF -DDEEPLUX_NATIVE_SAM=OFF -DENABLE_HYMSON3D=OFF
cmake --build build-win --parallel

# 打包为自包含发布目录并运行
cmake --build build-win --target sync-plugins
powershell -ExecutionPolicy Bypass -File scripts\deploy-windows.ps1 `
  -BuildDir build-win -Prefix dist\DeepLux-win64 -Zip
.\dist\DeepLux-win64\bin\DeepLux.exe --gui
```

> Windows 依赖配置（vcpkg / VS 生成器）、`deeplux.cmd` CLI 用法与常见问题见 [Windows 构建与部署](docs/windows-build.md)。

### 常用 CMake 选项

| 选项 | 默认值 | 说明 |
| --- | --- | --- |
| `USE_QT6` | `ON` | 优先查找 Qt6，未找到时自动回退 Qt5 |
| `BUILD_TESTS` | `ON` | 构建 Qt Test 测试套件 |
| `DEEPLUX_NATIVE_SAM` | `ON` | 启用本机 ONNX Runtime SAM 推理（关闭后仍可使用 Python 服务） |
| `ENABLE_HYMSON3D` | `ON` | 启用 HymsonVision3D 3D 算法插件（支持 `-DHYMSON3D_ROOT=<path>`） |
| `ENABLE_CAMERA_HIKVISION` | `OFF` | 启用海康威视相机插件（需 MVS SDK） |
| `ENABLE_CAMERA_BASLER` | `OFF` | 启用 Basler 相机插件（需 Pylon SDK） |

## 典型工作流

```mermaid
flowchart LR
    GrabImage["GrabImage · 图像采集"] --> Process["PerProcessing / CropImage · 预处理与裁剪"]
    Process --> Detect["FindCircle / Measure* · 检测与测量"]
    Detect --> Display["多视窗叠加 / 检查器 / 结果输出"]
```

1. 新建工程，从工具箱添加采集、处理与检测模块并在画布中连线。
2. 在检查器中配置图像/点云源及算法参数，必要时为不同视窗绑定概览或局部裁剪区域。
3. 使用 **单步** 逐节点检视中间结果，或使用 **运行 / 循环** 执行完整流程；也可在底部 **Agent 对话** 中辅助调参与排障。

完整上手步骤见 [快速上手](docs/quick-start.md) 与 [软件操作手册](docs/user-manual.md)。

## 项目结构

```text
src/app/          # GUI / CLI 应用入口
src/core/         # 工程模型、RunEngine、FlowExecutionService、插件/设备/Agent/SAM 服务
src/ui/           # 主界面、多视窗、3D 点云视图、流程画布、检查器与对话框
src/plugins/      # 按 10 个领域组织的动态插件
external/         # 外部算法子模块（HymsonVision3D）
tools/            # SAM FastAPI 服务与基准工具
tests/            # Qt Test 单元、契约与 GUI 集成测试
docs/             # 操作手册、架构设计、插件索引与状态基线
cmake/ & scripts/ # CMake 查找模块、插件同步、部署与校验脚本
```

## 开发与测试

CTest 已按语义分层（`fast` / `slow` / `gui` / `agent` / `engine` / `plugins` / `sam`），可按需执行：

```bash
# 日常快速回归（跳过 ≥10s 慢测）
ctest --test-dir build -LE slow -j$(nproc) --output-on-failure

# 按领域回归
ctest --test-dir build -L agent -j$(nproc) --output-on-failure
ctest --test-dir build -L engine -j$(nproc) --output-on-failure
ctest --test-dir build -L gui -j$(nproc) --output-on-failure

# 合并前全量回归
ctest --test-dir build -j$(nproc) --output-on-failure
```

开发时修改或新增插件后重建目标会自动暂存至 `build/plugins/`（`sync-plugins` 可同步至 `~/.deeplux/plugins`）。代码风格、提交规范与测试约定见 [AGENTS.md](AGENTS.md) 与 [CONTRIBUTING.md](CONTRIBUTING.md)。

## 文档导航

| 分类 | 文档 | 说明 |
| --- | --- | --- |
| 使用指南 | [软件操作手册](docs/user-manual.md) | 界面操作、流程搭建、2D/3D 参数、Agent 与 SAM 使用 |
| | [快速上手](docs/quick-start.md) | 从零搭建找圆流程与单步调试 |
| | [插件手册](docs/plugins.md) | 全量插件参数、端口与结果索引 |
| | [CLI 文档](docs/cli.md) | 命令行工程、模块与运行控制 |
| | [故障排查](docs/troubleshooting.md) | 构建、插件加载与运行期常见问题 |
| 构建与扩展 | [Windows 构建与部署](docs/windows-build.md) | MSVC 依赖配置、CTest、windeployqt 打包与发布 |
| | [HymsonVision3D 集成](docs/hymson3d-integration.md) | 3D 算法库子模块接入与插件开发模板 |
| | [原生 SAM 安装说明](docs/sam_native/stage5_packaging.md) | ONNX Runtime 依赖、模型包与 CPU/CUDA 配置 |
| 架构与状态 | [架构说明](docs/architecture.md) | 模块职责边界、多视窗与执行引擎架构 |
| | [终端与 Agent 设计](docs/Terminal_Agent_Design.md) | 受控工具调用、权限、确认与审计模型 |
| | [当前项目状态](docs/STATUS.md) | 最新验证基线、工作流进度与外部验收项 |
| | [文档总索引](docs/README.md) | 全部设计、计划与历史报告入口 |

## 许可证

当前仓库未附带许可证文件。使用、分发或二次开发前，请与项目维护方确认授权范围。

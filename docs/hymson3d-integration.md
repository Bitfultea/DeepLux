# HymsonVision3D 集成与插件开发指南

本文档说明 DeepLux 与外部 C++ 3D 算法库 **HymsonVision3D** 的 Git 挂载方式、CMake 依赖解耦策略，以及如何以端到端案例插件 **HymsonPlanarDegree** 为模板接入更多 3D 算法到 DeepLux UI/视窗体系。

---

## 1. 架构分层（防腐层模式）

为避免 Qt 元对象宏（`signals` / `slots` / `emit`）与 HymsonVision3D 内部传递依赖（PCL / Boost / CGAL / spdlog / fmt）冲突，也为了保持算法库的宿主无关性，集成采用 **四层单向依赖**：

```mermaid
flowchart LR
    UI["DeepLux UI 层<br/>ModuleInspectorPanel / ViewportWidget"]
    Plugin["Qt 插件层<br/>PlanarDegreePlugin / DefectDetectionPlugin"]
    Bridge["纯 C++ 防腐桥接层 (hymson3d_bridge)<br/>Hymson3DAdapter.{h,cpp}"]
    SDK["HymsonVision3D SDK<br/>pipeline / core / geometry_3d / utility / thirdparty"]

    UI <--> Plugin
    Plugin --> Bridge
    Bridge --> SDK
```

关键边界约定：
1. **HymsonVision3D 绝不反向依赖 Qt 或 DeepLux**；
2. **`Hymson3DAdapter.h` 与插件头/源文件隔离**：插件不直接 `#include` 任何 HymsonVision3D 头文件，`Hymson3DAdapter.cpp` 不包含任何 Qt 头文件；
3. **只读零拷贝与栅格元数据对齐**：跨层传递点云优先使用 `PointCloudView`（指针+计数 + 显式 `RasterMetadata`），避免整云拷贝与跨 DLL STL/CRT ABI 风险；文件 IO 与物理尺度标定（`scaleX/Y/Z`）统一收口在 DeepLux `PlyLoader` / `TiffLoader`；
4. **大坐标精度与异常防火墙**：`HymsonVision3D` 内核转换至 PCL（`float`）前统一通过 `to_pcl_pointcloud_centered` 做 `double` 质心平移；所有算法调用包裹在 `Hymson3DAdapter.cpp` 的 `try/catch` 与非有限点/通道完备性校验中，通过 `HymsonStatus` 返回错误文本；
5. **日志统一桥接**：通过 `installHymsonLogBridge()` 将 `HymsonVision3D` 内部 `spdlog` 日志注入 `DeepLux::Logger`。

---

## 2. Git Submodule 与本地开发联调

### 2.1 子模块位置

`HymsonVision3D` 以 `git submodule` 挂载于 [external/HymsonVision3D](file:///home/charles/Data/Repo/DeepLux/external/HymsonVision3D)（见 [.gitmodules](file:///home/charles/Data/Repo/DeepLux/.gitmodules)）：

```bash
# 拉取（仅需启用 HymsonVision3D 算法插件时初始化）
git submodule update --init external/HymsonVision3D
```

### 2.2 构建 HymsonVision3D（纯 CPU 模式 vs ML 模式）

HymsonVision3D 根 `CMakeLists.txt` 已支持按需裁剪依赖：
- `-DHYMSON_ENABLE_ML=OFF`（默认）：纯 CPU 编译 `utility_lib`、`thirdparty_lib`、`geometry_2d_lib`、`geometry_3d_lib`、`core_lib`、`pipeline`（不依赖 CUDA / TensorRT）；
- `-DHYMSON_ENABLE_TORCH=OFF`（默认）：不强求 `thirdparty/libtorch`；
- 支持标准 `cmake --install` 导出 `HymsonVision3DConfig.cmake`。

示例：在 HymsonVision3D 仓库独立编译并安装纯 CPU SDK：

```bash
cmake -S /home/charles/Data/Repo/HymsonVision3D \
      -B /home/charles/Data/Repo/HymsonVision3D/build_cpu \
      -DCMAKE_BUILD_TYPE=Release \
      -DHYMSON_ENABLE_ML=OFF \
      -DHYMSON_ENABLE_TORCH=OFF \
      -DHYMSON_BUILD_TESTS=OFF \
      -DCMAKE_INSTALL_PREFIX=/home/charles/Data/Repo/HymsonVision3D/install_cpu
cmake --build /home/charles/Data/Repo/HymsonVision3D/build_cpu -j$(nproc)
cmake --install /home/charles/Data/Repo/HymsonVision3D/build_cpu
```

### 2.3 在 DeepLux 中启用

DeepLux 通过 [cmake/FindHymsonVision3D.cmake](file:///home/charles/Data/Repo/DeepLux/cmake/FindHymsonVision3D.cmake) 查找 SDK，优先级如下：
1. 标准 CMake Config 包（`${HYMSON3D_ROOT}/install_cpu`、`${HYMSON3D_ROOT}/install`、`external/HymsonVision3D/install*`、`../HymsonVision3D/install*` 或 `CMAKE_PREFIX_PATH`）；
2. 回退探测 `${HYMSON3D_ROOT}`、`external/HymsonVision3D` 或 `../HymsonVision3D` 的源码与构建目录。

常用配置：

```bash
# 默认启用 HymsonVision3D（ENABLE_HYMSON3D=ON）；如本机未配置 SDK 可传 -DHYMSON3D_ROOT=<path>
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON -DONNXRUNTIME_DIR=/path/to/onnxruntime

# 可选关闭 HymsonVision3D（插件仍可加载并在执行时提示 SDK 未启用）
cmake -S . -B build -DBUILD_TESTS=ON -DENABLE_HYMSON3D=OFF -DONNXRUNTIME_DIR=/path/to/onnxruntime
```

---

## 3. 案例插件解剖：`HymsonPlanarDegree`

参考实现位于 [src/plugins/hymson3d/PlanarDegree/](file:///home/charles/Data/Repo/DeepLux/src/plugins/hymson3d/PlanarDegree)：

1. **算法封装（[Hymson3DAdapter.cpp](file:///home/charles/Data/Repo/DeepLux/src/plugins/hymson3d/common/Hymson3DAdapter.cpp)）**：
   - 接收非拥有只读零拷贝视图 `const PointCloudView&` 与 `PlanarDegreeOptions`，过滤非有限点；
   - 调用 `hymson3d::core::PlaneDetection::fit_a_plane` / `fit_a_plane_ransc` 与 `point_to_plane_signed_distance`；
   - 将点到平面有符号偏差映射为蓝→绿→红 RGB 偏差热力图点云，并导出平面度 `PV`、`RMS`、合格判定及符合 DeepLux `Plane3D`（3 点 9 数值）契约的平面采样点。
2. **数据与端口流转（[PlanarDegreePlugin.cpp](file:///home/charles/Data/Repo/DeepLux/src/plugins/hymson3d/PlanarDegree/PlanarDegreePlugin.cpp)）**：
   - 使用 `MeasurementData::pointCloudRef(input, &error)` 零拷贝读取上游点云；
   - 通过 `MeasurementData::setPointCloud(output, ...)` 与 `IDisplayPort::getDisplayData()` 直接驱动 DeepLux 3D 视窗渲染热力图；
   - 通过 `output.setData(...)` 输出 `planar_degree`、`pass`、`plane`、`max_positive_dev`、`max_negative_dev`、`rms_dev`、`point_count`。
3. **UI 与参数自动驱动（[metadata.json](file:///home/charles/Data/Repo/DeepLux/src/plugins/hymson3d/PlanarDegree/metadata.json)）**：
   - `createConfigWidget()` 返回 `nullptr`，由 `metadata.json` 中的 `ui.parameters` 与 `ui.results` 自动驱动 `ModuleInspectorPanel` 参数编辑表单与结果卡片。

---

## 4. 接入新算法插件的步骤清单

1. 在 `HymsonVision3D` 侧确保对应算法头文件带 `#pragma once`，且无默认写盘副作用或裸指针越界；
2. 在 `Hymson3DAdapter.{h,cpp}` 中新增纯 C++ `Options` / `Result` 与入口函数；
3. 在 `src/plugins/hymson3d/<PluginName>/` 下复制 `PlanarDegree` 骨架（`CMakeLists.txt`、`metadata.json`、`*Plugin.{h,cpp}`），并在 [src/plugins/hymson3d/CMakeLists.txt](file:///home/charles/Data/Repo/DeepLux/src/plugins/hymson3d/CMakeLists.txt) 注册子目录；
4. 在 `tests/` 验证 `test_pluginparametercontracts` 与双模式功能单测（`ENABLE_HYMSON3D=OFF` 与 `ON`）。

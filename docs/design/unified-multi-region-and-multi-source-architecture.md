# 多区域处理、统一结果显示与多输入源/多流程架构设计

> - **状态**：**Phase 1–3 核心架构与契约已落地并通过回归测试**（2026-12-15）
> - **日期**：2026-12-15
> - **说明**：按照 [文档状态规则](../README.md#status-rules)，Phase 1–3 核心能力（`RunSnapshot`/`CoordinateFrame`/`SceneItem`/`MeasurementItem`、底部全局测量总表与三向联动、`CropImage` `regionSpecs` 动态区域端口、`ViewportBinding` 声明式 1/2/4 分屏与多视口合并、`FlowRunner`/`FlowScheduler` 多工位隔离、引擎级 `List[T]` Auto-Map Lift 与 `TriggerGroupCoordinator`）已在代码库落地并通过 11 个 CTest 回归测试套；部分纯着色器增强（如 `FlowOverview` 的 GPU 底图降饱和灰化与跨区统一热力色标着色器）目前保留契约字段并以半透明彩色 3D 面片叠加呈现，后续可按需独立叠加。当前整体边界同步见 [架构说明](../architecture.md)。

---

## 1. 背景与待解决的核心问题

在实际工业 2D/3D 检测与量测中，以下三类需求高频并发出现，需要一套正交、无特殊特判的底层模型统一承接：

1. **单输入源多区域（Multi-Region）裁剪与结果汇总**：
   - **异构多区域**：例如在一张 2.5D/3D 高度图或 2D 图像上裁剪出 `Region A` 与 `Region B`，分别执行不同的平面拟合/缺陷检测/几何测量，再跨区域计算段差、平行度或夹角；
   - **同构 N 区域批处理**：例如一次裁剪 8~64 个同类焊点/引脚区域，用相同算子链批量处理并产出统一统计表；
   - **空间与视觉呈现要求**：所有区域的结果不仅要在局部坐标系下算准，还要能够在主视窗共享底图/点云上以各自局部边界与彩色面片同屏叠显，并在统一结果表中查看总判 `OK/NG` 与分项公差。
2. **单流程多输入源融合（Multi-Source Fusion）**：
   - 双目/多相机或多传感器（如 2D 灰度相机 + 3D 线激光，或左/右两工位相机标定到同一工件系）在同一流程内协同采集、坐标对齐并联合测量。
3. **多工位/多相机独立多流程（Multi-Flow）**：
   - 同一工程中包含多个独立工位或独立触发周期的检测流程，需支持独立编辑、独立运行状态、互不抢占视口的多分屏绑定与各自独立的结果汇总。

---

## 2. 初始基线（改造前）与解决的问题

> 以下对比表记录 Phase 1–3 实施前的结构性基线与痛点；各项差距对应的落地状态请见第 5 节“分阶段实施状态与验证记录”。

| 维度 | 当前实现现状 | 源码位置 | 距离目标架构的主要差距 |
| --- | --- | --- | --- |
| 多区域裁剪扇出 | 支持 `0..64` 个旋转矩形、空配置运行暂停引导框选、`auto/2d/3d` 2.5D 图+点云同步裁剪 | [CropImagePlugin.cpp](../../src/plugins/image_processing/CropImage/CropImagePlugin.cpp)、[metadata.json](../../src/plugins/image_processing/CropImage/metadata.json) | 仅能通过 `outputFirstAsImage=true` 在 `image` 端口吐出**首个**有效裁剪图；全量列表封装在 `crop_images` Table，下游节点无法直接按稳定区域连线或自动批量映射 |
| 空间坐标溯源 | 仅针对 2D 像素坐标系提供了仿射矩阵溯源 `ImageCoordinateProvenance` | [ImageData.h](../../src/core/model/ImageData.h)、[FitPlanePlugin.cpp](../../src/plugins/geometry/FitPlane/FitPlanePlugin.cpp) | 未与 3D 局部裁剪范围、Fixture 定位跟随（`Pose2D`/`Pose3D`）及多相机外参模型统一 |
| 流程与执行引擎 | `ProjectFlow` 结构体与 `m_flows` 已在 3.0 工程模型预留；后台由常驻工作线程服务驱动 | [Project.h](../../src/core/model/Project.h)、[RunEngine.h](../../src/core/engine/RunEngine.h)、[FlowExecutionService.h](../../src/core/engine/FlowExecutionService.h) | `RunEngine::instance()` 与 `FlowExecutionService::instance()` 仍为进程级单例，UI/执行/刷新仅服务单一活动流程，且缺少多源硬件/数据集触发组帧同步 |
| 显示帧、叠加与结果表 | 引入了不可变 `DisplayFrame`、帧身份校验及 `DisplayManager` 视口管理 | [DisplayFrame.h](../../src/core/engine/DisplayFrame.h)、[DisplayManager.h](../../src/ui/display/DisplayManager.h)、[MainWindow.h](../../src/ui/views/MainWindow.h)、[MainWindowMeasurement.cpp](../../src/ui/views/MainWindowMeasurement.cpp) | `MainWindowMeasurement` 通过 `isFitPlane` / `isCropImageInstance` 等插件特判回溯绘制单分支覆盖物；`MainWindow::m_latestDisplayFrame` 按单主视口收口，缺少声明式视口绑定、共享底图多区叠加与全局统一测量结果表 |

### 历史参考与行业成熟范式对比

| 参考系统 | 可借鉴范式 | 需要规避的设计缺陷 |
| --- | --- | --- |
| 原始 C# `DeepLux_original` | `Solution` 容纳多 `Project`、`RunProject` 子流程复用、`TableOutPut` 工程级结果输出 | 全局字符串键/整型窗口索引耦合、缺少统一坐标系树与不可变快照 |
| HALCON / Cognex VisionPro | 显式 Fixture / `Pose` 坐标系树；算法产出强类型几何/显示原语 | 避免将显示逻辑散落在调用侧胶水代码 |
| VisionMaster / MVTec MERLIC | 流程画布 + 全局结果总表 + 表格/视口/节点树三向联动选中；多流程分页与工位多视口绑定 | 避免强绑死黑盒窗口，保留插件开放扩展性 |
| ZEISS INSPECT / PolyWorks | 3D 测量时基准底云降饱和灰化 + 多区域局部拟合面片与偏差热力图同屏、共享全局色标 | 避免每次切换区域重传整份大点云 |
| Houdini / LabVIEW | 集合类型端口自动映射（Auto-Map Lift）与稳定命名动态端口 | 避免因列表顺序增删导致下游静态序号连线静默错位 |

---

## 3. 核心架构：4 个正交原语（Unified 4-Primitive Architecture）

本设计不再为"2 个裁剪框"、"2 个相机"或"结果表"分别打补丁，而是统一收敛为 **4 个正交核心原语**，形成单向清晰的数据与控制边界：

```mermaid
flowchart TD
    subgraph P2["原语 2：图与执行模型 (FlowRunner + Port/Lift)"]
        Runner["FlowRunner 实例 (按 flowId 隔离)"]
        Ports["动态命名端口 (region:id)"]
        AutoMap["集合自动映射 List[T] -> T"]
        Trigger["多源同步 TriggerGroup"]
    end

    subgraph P1["原语 1：空间数据与坐标系树 (SpatialData + FrameTree)"]
        FrameTree["CoordinateFrame 树 (2D 仿射 / 3D SE(3))"]
        Payload["SpatialData (Image2D / PointCloud3D / Region / Plane3D)"]
    end

    subgraph P3["原语 3：运行快照 (Immutable RunSnapshot)"]
        Snap["RunSnapshot (flowId + jobId + runId)"]
        Scene["SceneItem 列表 (底图 / 局部面片 / 热力图 / ROI / 标注)"]
        Meas["MeasurementItem 列表 (测量值 / 单位 / 公差 / OK-NG)"]
    end

    subgraph P4["原语 4：声明式视口与联动视图 (Projection)"]
        VP["Viewport 1..N (1/2/4 分屏布局)"]
        Table["全局测量结果表 (OK/NG 汇总)"]
        Insp["模块检查器 (按 moduleId 过滤)"]
    end

    Runner --> Ports
    Runner --> AutoMap
    Trigger --> Runner
    Ports --> Payload
    AutoMap --> Payload
    Payload --> FrameTree
    FrameTree --> Snap
    Runner --> Snap
    Snap --> Scene
    Snap --> Meas
    Scene -->|"Declarative Binding (FollowSelection / Pinned / FlowOverview)"| VP
    Meas --> Table
    Meas --> Insp
    Meas -->|"ScreenCallout 图元"| VP
    Table <-->|"三向联动: moduleId + regionId"| VP
    Table <-->|"三向联动: moduleId"| Runner
```

---

### 3.1 原语 1：`SpatialData + CoordinateFrame` 坐标系树

#### 设计原则
任何带有空间位置的数据（2D 图像、3D 点云、ROI、拟合直线/圆/平面、缺陷区域）均不得在隐式局部像素坐标下孤立流转，必须绑定在一个显式的 **`CoordinateFrame`** 节点上，由引擎维护本轮运行的 `FrameTree`。

#### 目标数据结构草案（规划）
```cpp
namespace DeepLux {

enum class TransformKind {
    Identity,
    Affine2D,   // 3x3 2D 像素/平面仿射矩阵（兼容并取代现有 ImageCoordinateProvenance）
    Rigid3D     // 4x4 SE(3) 3D 刚体变换（旋转 + 平移）
};

struct SpatialBounds {
    bool valid = false;
    QRectF rect2D;          // 2D 局部矩形范围（或栅格索引范围）
    double minXYZ[3] = {};  // 3D 局部包围盒下界
    double maxXYZ[3] = {};  // 3D 局部包围盒上界
};

struct CoordinateFrame {
    QString frameId;                 // 唯一帧标识（如 "root", "cam_left", "crop:<regionId>"）
    QString parentFrameId;           // 父坐标系标识；空字符串表示本传感器/世界根系
    TransformKind kind = TransformKind::Identity;
    std::array<double, 16> matrix{}; // 行主序 3x3（前9项）或 4x4 变换矩阵（local -> parent）
    SpatialBounds localBounds;       // 该数据在自身局部系下的有效裁剪/观测范围
    QString unit = "mm";             // "px" 或物理单位 "mm"
};

struct SpatialDataMeta {
    QString sourceId;   // 原始采集源标识（如 "cam1", "tiff_main"）
    QString frameId;    // 绑定到 RunSnapshot::frameTree 中的节点
    QString regionId;   // 若由多区域算子产生，携带稳定的区域 ID
};

} // namespace DeepLux
```

#### 统一覆盖的四类工程问题
1. **2D 裁剪与重采样**：`CropImage` 产出裁剪图时创建子帧 `crop:<regionId>`，挂接在输入帧下并记录像素偏移与旋转矩阵，替代现有的专用 `ImageCoordinateProvenance` 字段；
2. **3D 局部裁剪与平面拟合**：`FitPlane` / `HymsonPlanarDegree` 输出的平面不仅有无限平面方程/三点法参数，还从输入 `CoordinateFrame::localBounds` 自动继承精确的 **局部有界网格/面片范围（Finite Patch Bounds）**，在主视图上精准绘制在裁剪区域表面而非横跨全图；
3. **2D/3D 定位跟随（Fixture）**：模板匹配/特征对齐插件只需向 `FrameTree` 提交新的局部对齐变换（`Pose2D`/`Pose3D`），下游所有 ROI 无需手写偏移加法即可自动跟随转换回底图坐标系叠显；
4. **多相机标定外参对齐**：`cam_left` 与 `cam_right` 通过标定外参（`Rigid3D`）挂接到同一工件根系 `workpiece_world`，双源点云与几何特征可直接同系求距离或段差。

---

### 3.2 原语 2：可实例化 `FlowRunner` 与两类图扩展原语

#### A. 执行器去单例化：`FlowRunner` 替代 `RunEngine::instance()`
- 拆出可实例化的 `FlowRunner` 类，每个 `ProjectFlow`（工位/流程）或独立子流程 `Group` 拥有各自隔离的：
  - 模块实例池、连接拓扑与 `FlowOrderPlan`；
  - 独立状态机（`Idle / Running / Paused / Stopping`）、取消令牌（`CancellationToken`）、`JobToken` 租约；
  - 独立的结果收集器（产出的 `RunSnapshot` 均带 `flowId`）。
- **调度层关系**：由应用级调度服务（演进自 `FlowExecutionService`）统一托管 `flowId -> FlowRunner*` 调度池，支持多工位并发执行（各自亲和性依然受 `execution.affinity` 约束，`gui` 亲和算子通过跨线程安全串行回投）。

#### B. 多输入源时间/触发对齐：`TriggerGroup`
在单流程多相机融合场景中，严禁直接从各源取“各自最新缓存帧”导致高低速相机时间错配：
- 新增 **数据源同步组（`TriggerGroup`）** 概念（既支持实机硬/软触发帧号/时间戳容差配对，也支持离线回放时按同名/序列索引配对的本地数据集）；
- `FlowRunner` 启动一次多源轮次前，向 `TriggerGroup` 一次性申请齐备的 `(sourceId -> FrameBundle)` 输入包，失败则明确报错挂起，不混合跨周期脏数据。

#### C. 异构多区域分流：稳定 `regionId` + 动态命名输出端口
针对"裁剪出 2 个区域，分别连到不同下游分支"的场景，消除数组下标漂移和额外拆包节点：
- `CropImage` 中的每个裁剪框不再只是匿名数组元素，而携带持久 UUID/命名标识 `regionId`（例如 `rect_a` / `rect_b`，UI 默认可读别名 `"区域 1"`、`"区域 2"`，允许重命名）；
- 插件向端口契约动态宣告对应输出端口：
  - `region:<regionId>`（类型同输入，`Image2D` / `PointCloud3D` / 混合携带，可直接拉线连至 `FitPlane`、`HymsonPlanarDegree` 或 `Matching`）；
  - 保留统一聚合输出端口 `regions`（类型 `List[SpatialData]`）供同构批处理消费；
- **删除/移动稳定性**：删除 `区域 1` 时，`region:rect_b` 端口 ID 保持不变，下游已连接分支不会意外错位接到旧下标。

#### D. 同构 N 区域批处理：引擎级 `List[T]` Auto-Map Lift
针对"同一份算子处理 8~64 个相同类型区域"的场景，避免在画布上复制出 N 条平行连线：
- **规则**：当上游输出端口类型为 `List[T]`（如 `regions: List[SpatialData]`），连接到一个接收标量 `T` 的普通下游节点端口时，引擎**自动将该节点及其纯数据链提升（Lift）为批处理映射执行**；
- 每个元素保留独立的 `regionId` 上下文标签，`worker` 亲和且 `threadSafe` 的算子可自动并行分发到线程池执行；
- **收敛（Reduce）**：任何声明接收 `List[T]` 的汇聚节点（如统计汇总、跨元素极差 `GapMeasure3D`、`TableOutPut`）天然消费整份结果列表并退出 Auto-Map 作用域。

---

### 3.3 原语 3：不可变 `RunSnapshot`（单一事实源）

每一轮执行结束（或在单步/断点到达时按需构建中间提交），引擎封存并发布一份不可变的 **`RunSnapshot`**，取代分散在各插件 `allData()` 字典与 `MainWindowMeasurement` 中的隐式拼装逻辑。

#### 结构草案（规划）
```cpp
namespace DeepLux {

enum class SceneLayer {
    BaseMedia,       // 原始 2D 底图 / 原始底云
    RegionOverlay,   // ROI 边框、分割掩膜轮廓
    GeometryFit,     // 拟合直线、拟合圆、有界局部拟合平面 (PlanePatch)
    DeviationMap,    // 偏差热力图点云
    Callout          // 随模块/区域绑定的视口尺寸文字标注与公差状态角标
};

enum class SceneItemKind {
    ImageLayer,
    PointCloudLayer,
    RoiPolygon2D,
    Line2D,
    Circle2D,
    PlanePatch3D,    // 明确携带局部 bounds 与网格采样
    HeatmapCloud3D,  // 明确携带 scalarRange 与 colorMapId
    TextCallout
};

struct SceneItem {
    QString itemId;       // 全局稳定键，用于三向联动与选中高亮
    QString flowId;
    QString moduleId;
    QString regionId;     // 空表示整图/整云级别
    QString frameId;      // 引用 FrameTree 中的坐标系
    SceneLayer layer = SceneLayer::GeometryFit;
    SceneItemKind kind = SceneItemKind::ImageLayer;
    QVariantMap payload;  // 强类型几何参数、栅格引用或渲染样式分组
    bool defaultVisible = true;
};

struct MeasurementItem {
    QString id;           // e.g. "<moduleId>:<regionId>:<metricKey>"
    QString flowId;
    QString moduleId;
    QString moduleName;
    QString regionId;
    QString regionLabel;
    QString label;        // e.g. "平面度 (PV)", "段差 A-B"
    QVariant value;
    QString unit;
    std::optional<double> nominal;
    std::optional<double> tolMin;
    std::optional<double> tolMax;
    std::optional<bool> pass; // nullopt 表示仅信息输出，不参与 OK/NG 判定
};

struct RunSnapshot {
    QString flowId;
    quint64 jobId = 0;
    QString runId;
    QDateTime timestamp;
    QMap<QString, CoordinateFrame> frameTree; // frameId -> CoordinateFrame
    QList<SceneItem> sceneItems;
    QList<MeasurementItem> measurements;
    bool overallPass = true;
};

} // namespace DeepLux
```

#### 单一事实源带来的架构收口
1. **彻底消除主窗口插件硬编码**：`MainWindowMeasurement` 不再写 `isFitPlane` / `isCropImageInstance` 特判；渲染器只根据 `SceneItemKind` 与 `FrameTree` 统一投影；
2. **多视角数据同源，零口径漂移**：
   - **右侧检查器结果页**：等价于 `snapshot.measurements` 按 `moduleId == selectedNodeId` 过滤视图；
   - **底部全局测量结果总表**：完整展示本流（或跨工位）`MeasurementItem`，带总判 `OK/NG`、公差带指示与区域分组；
   - **对外输出与导出**：CSV 报告、PLC 写入协议、视口 `TextCallout` 角标均直读 `MeasurementItem`；
3. **三向同步联动**：用户在**全局测量结果表**点击一行（`moduleId + regionId`）→ 流程画布/树自动定位并高亮 `moduleId`，主视窗自动切换或闪烁高亮对应 `regionId` 的 `SceneItem` 图元；反之亦然。

---

### 3.4 原语 4：声明式 `Viewport` 投影

#### 视口持久化与分屏布局
- `DisplayManager` 支持 **1 / 2 / 4 分屏**持久化工作区布局（随 `.dproj` 工程保存，不再在每次运行或切换节点时丢失排版）；
- 每个 `ViewportWidget` 不再被动等待谁最后调用 `displayImage()` 覆盖屏幕，而是保存一份声明式绑定配置：

```cpp
enum class ViewportSourceMode {
    FollowSelection, // 跟随当前画布/流程树选中节点（单步调试最常用）
    PinnedNode,      // 固定只看指定 (flowId, nodeId[, regionId])，例如左相机/右相机分屏
    FlowOverview     // 工位全局总览：底图/底云共享 + 同屏叠加该流所有关注图元
};

struct ViewportBinding {
    QString viewportId;
    QString flowId;
    ViewportSourceMode sourceMode = ViewportSourceMode::FollowSelection;
    QString pinnedNodeId;
    QString pinnedRegionId;
    QSet<SceneLayer> visibleLayers;
    bool desaturateBaseMediaInOverview = true; // FlowOverview 默认底图降饱和灰化
    bool shareHeatmapColorScale = true;        // 多区域偏差热力图使用统一物理色标范围
};
```

#### 多源/多流刷新不互串
- 现有的 `ImageRefreshCoalescer` 合并键从全局单一槽位升级为 **`(flowId, viewportId)`**：
  - 主视口 1（绑定工位 A）与视口 2（绑定工位 B）各自独立 latest-wins 限频刷新，不会出现双工位运行互相闪烁覆盖；
- **`FlowOverview` 共享底图机制**：
  - 同一底图/底云只向 GPU 上传 **1 份** `BaseMedia`（按需降饱和灰化或调低不透明度作为空间参照背景）；
  - 不同裁剪区域的 `PlanePatch3D`、`HeatmapCloud3D`、`RoiPolygon2D` 通过 `FrameTree` 变换齐聚到该底图坐标系下同屏渲染，并可开启 **全局统一色标（Shared Colorbar）**，使区域 A 与区域 B 的 `±0.05 mm` 偏差颜色具备跨区域可比性。

---

## 4. 四类典型工业场景端到端走查

### 场景 A：单源 2 区域异构测量（如左侧平面度 + 右侧局部基准拟合 + 跨区段差）
1. 用户在 `CropImage` 上框选两个矩形，生成稳定标识 `region:left`（别名 `"左基准面"`）与 `region:right`（别名 `"右台阶面"`）；
2. 画布上将 `CropImage.region:left` 连至 `HymsonPlanarDegree_1`，将 `CropImage.region:right` 连至 `FitPlane_1`；两路拟合结果与中间 `CoordinateFrame` 一起接入 `GapMeasure3D`；
3. 执行后产出单一 `RunSnapshot`：
   - 视口（`FlowOverview` 模式）底云仅保留一份灰化背景，左区域叠加热力图点云，右区域叠加半透明有界平面面片，两处旁悬浮清晰角标；
   - 底部结果总表清晰列出：`左基准面 - 平面度 (PV)`、`右台阶面 - 平面度`、`左-右高度段差`，每行可点击反查节点与 3D 图元。

### 场景 B：单源 N 区域同构批量检测（如 24 颗焊点轮廓/高度检测）
1. `CropImage` 输出 `regions: List[SpatialData]`（24 个子区域各自保留 `regionId`）；
2. 连线到单个普通节点（如 `MeasureCircle` 或 `DefectDetection`）；
3. `FlowRunner` 识别端口类型降维触发 **Auto-Map Lift**，`worker` 亲和算子自动分批并发执行 24 次，输出 `List[MeasurementItem]`；
4. 下游聚合或结果总表直接展开 24 行分项记录，任一焊点超差即标红总判 `NG`，点击该行视口自动聚焦该焊点所在 ROI。

### 场景 C：单流程双相机外参融合检测
1. 在数据源面板将 `CamLeft` 与 `CamRight` 绑定到同一 `TriggerGroup`（实机触发序号同步 / 离线双目录同序配对）；
2. 两路相机各自经标定矩阵注册 `CoordinateFrame` 到 `workpiece_world` 根系；
3. 主视口可设 2 分屏监控各相机原图（`PinnedNode`），第 3 视口（`FlowOverview`）在统一 `workpiece_world` 下同时显示拼接后的双视角特征与跨相机中心距测量结果。

### 场景 D：多工位独立多流程并行
1. 工程顶部流程标签页启用多个 `ProjectFlow`（`工位 A - 上壳`、`工位 B - 支架`）；
2. 调度服务为每个活跃流维护独立 `FlowRunner`；
3. 视口布局为 2 分屏：`Viewport-1` 绑定 `flow_a` 的 `FlowOverview`，`Viewport-2` 绑定 `flow_b` 的 `FlowOverview`，各自独立触发、独立出快照、互不抢占。

---

## 5. 分阶段演进路线、实施状态与兼容策略

本方案按以下 **3 个可独立验收的里程碑** 推进，均已在保持 ABI v2 与 `.dproj` 3.0 向后兼容的前提下完成核心落地：

| 阶段 | 核心交付 | 实施状态与源码落点 | 兼容策略与关键验证 |
| --- | --- | --- | --- |
| **Phase 1：契约与单一事实源** | ① 引入 `CoordinateFrame`、`SceneItem`、`MeasurementItem`、`RunSnapshot`；<br>② 插件默认桥接适配器（未改造插件自动转默认项）；<br>③ 清除 `MainWindowMeasurement` 中的 `isFitPlane` 特判；<br>④ 底部全局测量结果总表 + 三向联动 | **已落地**：<br>· [RunSnapshot.h](../../src/core/engine/RunSnapshot.h)、[RunSnapshot.cpp](../../src/core/engine/RunSnapshot.cpp)<br>· [DisplayFrame.h](../../src/core/engine/DisplayFrame.h)、[RunEngineTopology.cpp](../../src/core/engine/RunEngineTopology.cpp)<br>· [FitResultOverlay.h](../../src/ui/display/3d/FitResultOverlay.h)、[FitResultOverlay.cpp](../../src/ui/display/3d/FitResultOverlay.cpp)<br>· [MainWindowMeasurement.cpp](../../src/ui/views/MainWindowMeasurement.cpp)<br>· [MeasurementResultsPanel.h](../../src/ui/panels/MeasurementResultsPanel.h)、[MeasurementResultsPanel.cpp](../../src/ui/panels/MeasurementResultsPanel.cpp)、[MainWindowLayout.cpp](../../src/ui/views/MainWindowLayout.cpp) | ABI v2 零改动；保留 `"平面拟合"` 叠层首行标题兼容性；<br>验证：[test_runsnapshot.cpp](../../tests/test_runsnapshot.cpp)、[test_measurementoverlay.cpp](../../tests/test_measurementoverlay.cpp)、[test_mainwindow.cpp](../../tests/test_mainwindow.cpp)、[test_runengine.cpp](../../tests/test_runengine.cpp) |
| **Phase 2：多区域分流与声明式多视口** | ① `CropImage` 支持 `regionSpecs`（`id`/`label`）、动态端口 `region:<id>` 与集合端口 `regions`；<br>② `DisplayManager` 支持 1/2/4 分屏持久化、声明式 `ViewportBinding` 与 `(flowId, viewportId)` 刷新合并；<br>③ `FlowOverview` 共享底图叠加彩色面片与 `PinnedNode` 过滤 | **已落地（核心完成）**：<br>· [CropImagePlugin.h](../../src/plugins/image_processing/CropImage/CropImagePlugin.h)、[CropImagePlugin.cpp](../../src/plugins/image_processing/CropImage/CropImagePlugin.cpp)、[metadata.json](../../src/plugins/image_processing/CropImage/metadata.json)<br>· [ModuleBase.cpp](../../src/core/base/ModuleBase.cpp)、[ProjectMigrator.cpp](../../src/core/model/ProjectMigrator.cpp)<br>· [ViewportBinding.h](../../src/core/display/ViewportBinding.h)、[ViewportBinding.cpp](../../src/core/display/ViewportBinding.cpp)<br>· [DisplayManager.h](../../src/ui/display/DisplayManager.h)、[DisplayManager.cpp](../../src/ui/display/DisplayManager.cpp)、[ImageRefreshCoalescer.cpp](../../src/ui/display/ImageRefreshCoalescer.cpp)、[FlowCanvas.cpp](../../src/ui/widgets/FlowCanvas.cpp) | `ProjectMigrator::ensureCropRegionSpecs` 为旧工程确定性补齐 `rect_0`..`rect_N`；保留 `outputFirstAsImage` 与 `crop_images`；注：`FlowOverview` 当前以彩色半透明 3D 面片叠加呈现，OpenGL 着色器级灰化/统一色标为可选增强；<br>验证：[test_multiregion_viewport.cpp](../../tests/test_multiregion_viewport.cpp)、[test_imagerefreshcoalescer.cpp](../../tests/test_imagerefreshcoalescer.cpp)、[test_project.cpp](../../tests/test_project.cpp)、[test_projectmigration.cpp](../../tests/test_projectmigration.cpp)、[test_imageplugins.cpp](../../tests/test_imageplugins.cpp)、[test_pluginparametercontracts.cpp](../../tests/test_pluginparametercontracts.cpp) |
| **Phase 3：多流引擎与 Auto-Map** | ① `RunEngine::createInstance(flowId)` 与 `FlowRunner` / `FlowScheduler`；<br>② 激活 `Project::m_flows` 多流程切换 UI（`FlowSelectorBar`）与引用计数执行租约；<br>③ 引擎级 `List[T]` Auto-Map Lift 与 `auto_map_results` 快照展开；<br>④ 多源 `TriggerGroup` / `TriggerGroupCoordinator` | **已落地**：<br>· [FlowRunner.h](../../src/core/engine/FlowRunner.h)、[FlowRunner.cpp](../../src/core/engine/FlowRunner.cpp)、[TriggerGroup.h](../../src/core/engine/TriggerGroup.h)、[TriggerGroup.cpp](../../src/core/engine/TriggerGroup.cpp)<br>· [RunEngine.h](../../src/core/engine/RunEngine.h)、[RunEngine.cpp](../../src/core/engine/RunEngine.cpp)、[RunEngineExecution.cpp](../../src/core/engine/RunEngineExecution.cpp)<br>· [GlobalVarManager.cpp](../../src/core/manager/GlobalVarManager.cpp)、[Project.h](../../src/core/model/Project.h)、[Project.cpp](../../src/core/model/Project.cpp)<br>· [MainWindow.cpp](../../src/ui/views/MainWindow.cpp)、[MainWindowLayout.cpp](../../src/ui/views/MainWindowLayout.cpp) | 保留 `RunEngine::instance()` 默认外观兼容既有调用方；为保障有状态插件线程安全，Auto-Map Lift 对单一 `ModuleBase*` 实例按元素顺序依次执行并展平向下游 `multiple: true` 端口；单流工程默认隐藏 `FlowSelectorBar`；<br>验证：[test_multiflow_automap.cpp](../../tests/test_multiflow_automap.cpp) 及全量 11 个 CTest 回归套件 |

### 向后兼容底线
1. **`.dproj` 工程升级只增不破**：新增 `viewportLayout`、`viewportBindings`、`triggerGroups` 与 `CropImage` 区域 `regionSpecs` 均具备确定性缺省推导（见 `ProjectMigrator::ensureCropRegionSpecs` 与 `Project` 反序列化），旧版 3.0 工程无需手工改写即可继续运行；
2. **ABI v2 插件平滑共存**：不因为引入 `SceneItem`/`MeasurementItem` 强制全量插件一次性同步改接口，由 `RunSnapshotBuilder` 默认桥接层兜底，高频核心 3D/几何插件按需优先产出精细局部条目与 `HymsonPlanarDegree` 指标字段。

### 明确非目标（Out of Scope）
- 本架构**不包含**跨多台物理工控机的分布式流程调度；
- 本架构**不重写**底层相机硬件触发驱动或实时 PLC 总线实时内核；多源 `TriggerGroup` 面向软件侧同步配对与数据集对齐；
- OpenGL 渲染器内置底图降饱和灰化着色器与跨区动态热力图统一色标滑块不在本轮必需交付范围内，可通过后续视觉迭代接入既有 `ViewportBinding` 字段。

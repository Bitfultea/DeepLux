# DeepLux 插件手册

本手册覆盖 `src/plugins` 中全部 70 份插件 `metadata.json`，包括平台替代项和可选插件；受目标平台与构建开关（如 `ENABLE_HYMSON3D` / Halcon / 相机 SDK）影响，单次构建的产物数量会随之变化。参数名称和可编辑范围以各插件的元数据为准；本文补充其在流程中的接入位置、实际使用步骤和结果检查方式。

构建应用时会自动将本次构建的插件暂存到构建目录 `plugins/`，开发运行建议使用 `cmake --build build --target run-local`。该路径带有构建期 SHA-256 清单，同名插件以本次构建为准；`~/.deeplux/plugins` 不会被构建脚本修改。相机、PLC、串口和 3D 模块还受操作系统、硬件、SDK、网络和现场权限影响，配置前应确认相应资源可用。

## 通用使用方式

```mermaid
flowchart LR
    A[工具栏选择插件] --> B[添加到流程画布]
    B --> C[连接上游数据或控制流]
    C --> D[检查器设置参数]
    D --> E[单步运行]
    E --> F[主视图、结果页与运行日志验收]
```

- 选中流程节点后，右侧**检查器**显示参数和结果；高级配置页和检查器编辑的是同一模块实例。
- 图像、点云和计算结果通过流程管道传递。多数视觉插件保留输入数据并附加结果键，选择节点后可在检查器和主视图查看。
- “单步”适合定位输入、参数或连接问题；“循环”适合已稳定的在线流程，不应把它作为逐步调参手段。
- 需要文件、相机、网络或变量的插件，在保存工程前可能允许暂不填写，但运行时会明确报错。

## 控制流层级、流程树拖动与结构编辑来源

> 本节说明 B1–B5 引入的执行顺序布局规则，适用于「逻辑控制」分类下的 If / Loop / While / Parallel 等插件及其下游模块。

### 控制流层级与画布视觉

- `IModule::flowControlType()` 声明 `Sequential` / `Conditional` / `Loop` / `While` / `Parallel` 等层级；`FlowGraphAnalyzer` 用它与 `inputPorts()` / `outputPorts()` 构造 `FlowGraphCatalog`。所有调用方（RunEngine、UI 协调器、Agent、拖动候选校验）共用同一契约，不在调用方重复推断 `next`/`control` 隐式边或 `PortSpec.control`。
- 计划中的 `rank` 是前向依赖层级，`lane` 是同层分支的分组：If 的 `true`/`false` 分支同 rank、不同 lane；Loop/While 的 `body` 分支 rank 大于循环节点；嵌套控制的子分支 rank 递增。
- 画布上 `branchLabel`（`true` / `false` / `body` / `done` / `branch`）绘制为节点上方徽标；`FlowOrderPlan::loopBackEdges` 命中的连线使用虚线 + 箭头 + `LOOP` 标记。徽标只扩大绘制包围盒，节点 `shape()` 恒为原始矩形，**命中测试、选择与碰撞不受影响**。
- 流程树按 `displayOrder` 展示、画布按 `rank`/`lane` 排列、引擎按 `dataOrder` 运行；三者来自同一份 `FlowOrderPlan` 但语义不同，控制流的展示顺序不等于动态执行轨迹。

### 流程树拖动与重连规则

| 工程形态 | 拖动结果 |
| --- | --- |
| 无连接顺序列表 | 允许任意重排，只调整模块顺序，不创建连接 |
| 已连接简单线性链（全部为数据边、端口模式唯一、入/出度 ≤ 1、单连通分量、无环） | 按新顺序以同一端口模式重连 |
| 控制分支 / 汇合 / 多端口模式 / 成环 | 拒绝并复位；工程数据、`isModified()`、结构信号与撤销栈均不变 |

- 提交路径：`FlowGraphAnalyzer::validateCandidate` 只读校验 → `ReorderLinearChainCommand` 保存 before/after 指纹与位置 → `QUndoStack::push()` 触发的**首次 `redo()`** 是唯一一次 `applyStructureTransaction`；一次拖动只产生一条有效撤销记录。
- 失败或指纹不匹配时命令只 `setObsolete(true)`，不修改工程；连续两次重排可两次 Undo/Redo。
- 仅交换两条连接的**声明顺序**也会改变 `structureFingerprint`（SHA-1 含声明下标，不排序连接），因此能检出外部静默改动。

### Agent 结构编辑的 origin 语义

- `Project::structureChanged(origin)` 的 `origin` 取 `Gui` / `Agent` / `System`。Agent 通过 `add_module` / `connect_modules` / `disconnect_modules` 等工具编辑工程时以 `StructureEditOrigin::Agent` 发信号；GUI 拖动以 `Gui` 发信号。
- Gui 与 Agent 的撤销栈对**非自身来源**的结构变更做对称失效：按 `sessionToken` + `structureFingerprint` 判定，失效命令 `setObsolete(true)`；交错 Undo/Redo 不覆盖对方后续编辑。
- Agent 不计算坐标、不直接改画布或流程树；布局由 `FlowLayoutCoordinator` 通过 `Project` 结构信号合并后完成。`get_flow_state` 只读追加 `executionRank` / `lane` / `displayIndex`，既有字段与 `connections[from,to]` 保持不变。
- 无法解析的 `moduleId` 记入结构化 `errors`/`warnings` 并跳过，不猜测控制类型、不伪造 rank。

详见 [架构说明](architecture.md) 与 [执行顺序布局验收报告](reports/execution-order-layout-acceptance.md)。

## 执行亲和性（execution.affinity）与审计状态

`metadata.json` 的 `execution` 字段声明执行属性，后台执行服务与 UI 都按它分流：

- `affinity`：`gui`（默认）或 `worker`。`gui` 模块在 GUI 线程执行，后台工作者通过 `BlockingQueuedConnection` 回投；`worker` 模块直接在后台服务工作线程内联执行。未审计插件一律保持 `gui`。
- `threadSafe` / `blocking`：保留的并行资格条件（`worker` 亲和 + `threadSafe` + 非 `blocking` + 无断点才可进入并行池；其他模块按序串行执行，GUI 亲和模块仍在 GUI 线程运行）。
- 审计规则（design §6.4 + B9/t21 复盘）：① `process()` 及可达调用链不得创建/启动 QTimer、QEventLoop、QTcpSocket、QSerialPort、QProcess；② 不触碰 QWidget/QPixmap/QPainter/OpenGL/视口/相机 SDK；③ 不调用 `QCoreApplication::processEvents()`；④ 不依赖 CameraManager/相机线程亲和性；⑤ 无未加锁的全局可变状态；⑥ 两个实例在 worker 线程执行与 GUI 线程输出一致。补充：`process()` 不得创建 QObject（如 `VarModel`）或把它移交/删除到 GUI 线程；CI 的 `check_plugin_affinity.py` 对配置的 GUI/线程 API、单例写入及词法可识别的文件级可变状态执行静态检查。该检查不是完整 C++ 语义分析，模板/宏/复杂别名或间接别名仍须人工审计；静态通过不替代双线程行为测试。

**已完成 worker 并发一致性审计并具备并行资格的插件（30 个，2026-11-01）**

| 分类 | 插件 |
| --- | --- |
| 图像处理（5） | Blob、CropImage、JigsawPuzzle、LoadPointCloud、PerProcessing |
| 检测识别（6） | EdgeDefectDetection、FindCircle、JiErHanDefectsDet、Matching、MeasureLine、MeasureRect |
| 几何测量（7） | DistancePL、DistancePP、FitCircle、FitEllipse、FitLine、LinesDistance、RegionStats |
| 逻辑控制（4） | If/条件分支、Loop/循环、StopWhile/停止循环、While/条件循环 |
| 系统工具（6） | DataCheck、Folder、SaveData、SystemTime、TimeSlice、WriteText |
| 变量（2） | CreateString/创建字符串、MathPlugin/数学运算 |

**保持 `gui` 的插件与限制**

- plan B9 明确排除并行池：Delay（同步等待，`threadSafe=false`，仍可在 worker 线程执行）、Parallel、QueueIn、QueueOut、TableOutPut（共享状态/线程池/表格 UI）。
- 保持 `gui`：GrabImage、DisplayData、ShowImage、ImageScript（事件循环/脚本状态）。
- Delay 保留 `affinity=worker`，但 `threadSafe=false`，因此可在后台执行、不会进入并行池；上表只统计已完成并行一致性审计的插件，不含 Delay。
- 按设计保持 `gui`：MeasurementInput、ShowPoint、SamPredict、全部相机/PLC/串口/TCP 插件（设备与通讯的 QObject/线程亲和性）。
- 一致性冒烟未通过（需真实数据/工程参数）：SaveImage、3DPreProcessing、ColorRecognition、QRCode、MeasureCircle、MeasureGap、FitPlane、PointSurfaceDistance、N点标定、GapMeasure3D、FreeformSurface、SplitString、VarDefinePlugin、VarSetPlugin、Condition。
- `DefectDetection`：在 2026-11-01 B9 审计构建时因 `ENABLE_HYMSON3D=OFF` 未执行一致性冒烟，目前仍保持 `gui`（当前默认构建已启用 `ENABLE_HYMSON3D=ON` 接入 HymsonVision3D SDK）；后续新增的 `HymsonPlanarDegree` 已在元数据中声明 `execution.affinity=worker`（尚未纳入 2026-11-01 首批 30 个 B9 并行一致性审计基线表，进入并行池前仍需补齐双线程一致性冒烟）。
- **StrFormatPlugin**（t21 复核移出 worker）：`process()` 在 worker 线程写全局 `GlobalVarManager` 并 `new VarModel`（QObject），GUI 侧 `GlobalVarView` 会读写并 `delete` 这些 QObject，且 `count()/isEmpty()` 为无锁读者——属 UI 绑定未拆分，保持 `gui`，与 QueueIn/QueueOut 按共享状态延后同类。
- **Matching** 为 design §6.4 的补审项（plan B9 候选清单未列），经一致性冒烟通过后标记 `worker`。

复跑一致性冒烟：

```bash
cmake --build build --target test_workerpluginconsistency
ctest --test-dir build -R test_workerpluginconsistency --output-on-failure
```

## 分类索引

| 分类 | 数量 | 模块 |
| --- | ---: | --- |
| [图像处理](#图像处理11) | 11 | 3DPreProcessing、Blob、CropImage、DisplayData、GrabImage、ImageScript、JigsawPuzzle、LoadPointCloud、PerProcessing、SaveImage、ShowImage |
| [检测识别](#检测识别10) | 10 | ColorRecognition、EdgeDefectDetection、FindCircle、JiErHanDefectsDet、Matching、MeasureCircle、MeasureLine、MeasureRect、QRCode、SamPredict |
| [几何测量](#几何测量13) | 13 | DistancePL、DistancePP、FitCircle、FitEllipse、FitLine、FitPlane、FreeformSurface、GapMeasure3D、LinesDistance、MeasureGap、MeasurementInput、PointSurfaceDistance、RegionStats |
| [坐标标定](#坐标标定2) | 2 | CalculateOffset、N点标定 |
| [相机驱动](#相机驱动3) | 3 | DirectShow Camera、Hikvision Camera、Video4Linux2 Camera |
| [通信](#通信6) | 6 | PLC通信测试、PLC读取、PLC写入、串口通信、TCP客户端、TCP服务器 |
| [逻辑控制](#逻辑控制9) | 9 | 条件判断、延时、条件分支、循环、并行执行、队列输入、队列输出、停止循环、条件循环 |
| [系统工具](#系统工具8) | 8 | DataCheck、Folder、SaveData、ShowPoint、SystemTime、TableOutPut、TimeSlice、WriteText |
| [变量](#变量6) | 6 | 创建字符串、数学运算、分割字符串、字符串格式化、变量定义、变量赋值 |
| [Hymson 3D](#hymson-3d2) | 2 | DefectDetection、HymsonPlanarDegree |

## 图像处理（11）

### `3DPreProcessing` - 高度图 3D 预处理

- **用途**：深度/高度图测量前预处理：2 通道输入提取深度通道，自动 NoData 哨兵检测（TiffLoader 重复极值判据），高度筛选、逐轴 ROI、XYZ 缩放和步长下采样。
- **使用**：接在高度图源（如 `GrabImage` 的 32 位 TIFF）后；高度筛选上下限按输入单位计算；ROI 宽或高为 0 时该轴使用全幅，宽高可逐项设置；下采样按步长保留样本。输出 CV_32F 高度图和对应点云。
- **关键配置**：heightFilterEnabled、heightFilterMin/Max、fillValue、autoNoData、ROI 中心/宽/高、scaleX/Y/Z、downsampleStep。元数据：[metadata.json](../src/plugins/image_processing/PreProcessing3D/metadata.json)。
- **检查**：核验 valid/filtered 像素数与存活值域；filtered>0 时写出 height_invalid_value 契约键供 `FitPlane`/`GapMeasure3D` 优先消费；填充值与存活高度碰撞、契约键类型错误均失败关闭。

### `CropImage` - 旋转矩形批量裁剪

- **用途**：按 `rectangles` 数组参数批量裁剪 0–64 个旋转矩形（支持 2D 图像及 TIFF 等 2.5D 高度图与栅格点云的同步裁剪），用于局部检测或多区域测量前的 ROI 提取与多路扇出。
- **使用**：接在 `GrabImage` 或预处理节点后；`rectangles` 默认为空，执行时若仍为空会暂停流程并引导用户在主视窗框选；数组元素为 `[cx,cy,半长1,半长2,deg]`（半长为 HALCON Length1/Length2 口径，整边长=2×半长），可在检查器参数区逐项直接编辑（`numberMatrix`）、在主视窗框选添加/调整，或经"高级配置"页批量编辑。支持 `regionSpecs`（为每个区域分配稳定 `id` 与显示 `label`），自动导出动态命名端口 `region:<id>`（单区 `Image2D` 直接接入不同下游分支）以及集合端口 `regions`（`Image2D`, `multiple: true`，可触发引擎 Auto-Map 批量映射），同时将 `region_id` / `region_label` 元数据沿下游透传至 `RunSnapshot` 与全局测量结果表；`mode`（`auto`/`2d`/`3d`）控制 2.5D 栅格点云是否随图像同步裁剪；`outputFirstAsImage` 为真时兼容旧版在 `image` 端口输出首个有效裁剪图（详情见 [多区域与多输入源架构设计](design/unified-multi-region-and-multi-source-architecture.md)）。
- **关键配置**：`rectangles`（0–64 旋转矩形，包含式包围盒 `floor`/`ceil`）、`regionSpecs`（`id`/`label` 区域规格）、`mode`（`auto`/`2d`/`3d`）、`outputFirstAsImage`。元数据：[metadata.json](../src/plugins/image_processing/CropImage/metadata.json)。
- **检查**：核验 `crop_mode`、`crop_count`、`crop_images` Table（`index`/`valid`/矩形回显/裁剪框/裁剪子图、`region_id`/`region_label`）、动态端口 `region:<id>` 与 `regions` 列表输出；与图像无交集的矩形记 `valid=false` 不静默丢弃，全部无交集时节点失败报错。

### `Blob` - 连通域分析

- **用途**：根据阈值分割图像并统计连通区域，适合颗粒、孔洞、缺件和面积类筛选。
- **使用**：接在 `GrabImage` 或预处理节点后；先在单步中确认二值效果，再限制面积和圆度以排除噪声。
- **关键配置**：最小/最大面积、最小圆度、阈值类型、固定阈值或自适应块大小与常数。元数据：[metadata.json](../src/plugins/image_processing/Blob/metadata.json)。
- **检查**：在主视图确认区域叠加，在检查器和下游数据中核验 Blob 数量、面积或位置。

### `DisplayData` - 图像文字叠加

- **用途**：在图像上写入状态、批次号、测量值等文字，作为显示或存档前的可视化标记。
- **使用**：接在需要展示的图像节点之后，填写显示文本和坐标；文字应避开被检区域。
- **关键配置**：显示文本、字体大小、X/Y 位置。元数据：[metadata.json](../src/plugins/image_processing/DisplayData/metadata.json)。
- **检查**：运行后在主视图确认文字位置、字号和可读性；随后可接 `ShowImage` 或 `SaveImage`。

### `GrabImage` - 图像采集

- **用途**：从文件、已连接相机或演示输入创建流程中的图像起点。
- **使用**：通常置于流程首节点。文件源可选择单张图像；文件夹源按文件名排序逐张读取，`folderLoop` 默认开启，读到末尾后会从第一张重新开始，关闭后读完即报告文件夹图像已读取完毕。相机源需从已发现的设备中选择相机 ID。
- **关键配置**：图像源、文件/文件夹路径、文件夹末尾循环、相机、曝光时间、增益、采集超时。元数据：[metadata.json](../src/plugins/image_processing/GrabImage/metadata.json)。
- **检查**：先单步执行并确认主视图出现正确图像；文件或文件夹路径无效、文件夹没有支持的图像、相机未连接和采集超时都会导致采集失败并写入运行日志。

### `ImageScript` - 内置图像操作

- **用途**：快速对输入图像执行反转、灰度、模糊或锐化等内置处理（不提供脚本解释执行）。
- **使用**：接在图像输入后，在“内置图像操作”下拉中选择一种操作并单步查看输出；复杂预处理优先使用专用插件或新增明确模块。
- **关键配置**：内置图像操作（图像反转 / 转灰度 / 模糊 / 锐化）。灰度操作支持 1/3/4 通道输入并保留 alpha 通道。元数据：[metadata.json](../src/plugins/image_processing/ImageScript/metadata.json)。
- **检查**：确认主视图输出与所选操作一致；操作类型必须为 0–3 的整数，非法类型在参数校验阶段即被拒绝。（OpenCV 为必需依赖，配置阶段缺失即失败，不存在无 OpenCV 的运行期降级路径。）

### `JigsawPuzzle` - 图像拼接

- **用途**：将单张输入图像按固定行列均分为网格块，再按行优先顺序原位重组；当前不识别或重排独立的乱序拼图碎片。
- **使用**：连接单张图像并设置正整数行数、列数。每块尺寸使用整数除法，不能整除的右侧/底部余量会丢弃。
- **关键配置**：行数、列数。元数据：[metadata.json](../src/plugins/image_processing/JigsawPuzzle/metadata.json)。
- **检查**：确认输出大小为 `(输入宽度/列数×列数, 输入高度/行数×行数)`；网格块尺寸为零时运行失败并报告图像尺寸不足。

### `LoadPointCloud` - 点云文件加载

- **用途**：将 `.ply`、`.tif` 或 `.tiff` 点云加载进流程，供 3D 显示、自由曲面和缺陷检测使用。
- **使用**：置于 3D 流程首节点，选择文件；TIFF 点云可通过采样步长降低密度，再按实际单位设置 XYZ 缩放。
- **关键配置**：文件路径、TIFF 步长、X/Y/Z 缩放。元数据：[metadata.json](../src/plugins/image_processing/LoadPointCloud/metadata.json)。
- **检查**：主视图应切换到点云结果；检查器或下游可读取点数与源路径。文件格式不匹配会直接报错。

### `PerProcessing` - 图像预处理

- **用途**：对图像执行滤波、锐化和形态学等基础操作，为检测模块改善对比度、噪声和边缘质量。
- **使用**：置于 `GrabImage` 与检测模块之间；一次只改变一种处理和少量参数，用单步对比输出后再组合。
- **关键配置**：处理类型、核大小、Sigma X、迭代次数。元数据：[metadata.json](../src/plugins/image_processing/PerProcessing/metadata.json)。
- **检查**：比较处理前后的目标边缘和噪声，避免过度滤波导致特征丢失。

### `SaveImage` - 图像保存

- **用途**：将流程中的当前图像保存到文件，用于留档、异常样本采集或离线复现。
- **使用**：接在需要保存的图像节点后，填写输出路径和格式；在线流程应使用不会相互覆盖的命名策略。
- **关键配置**：文件路径、格式模板、质量。元数据：[metadata.json](../src/plugins/image_processing/SaveImage/metadata.json)。
- **检查**：运行后确认目标文件存在、格式正确且图像内容与主视图一致。

### `ShowImage` - 图像显示

- **用途**：显示输入图像，适合在流程中明确设置一个可视化检查点。
- **使用**：接在希望观察的节点之后，设置窗口标题与可选 `targetViewport`（`""` 自动 / `viewport_1`–`viewport_4` 直投指定视口）；生产流程应避免过长的显示延迟。
- **关键配置**：窗口标题、`targetViewport`、延迟。元数据：[metadata.json](../src/plugins/image_processing/ShowImage/metadata.json)。
- **检查**：确认显示内容为本节点输入，必要时在同位置用主视图和检查器交叉检查。

## 检测识别（10）

### `MeasureCircle` - 卡钳圆测量

- **用途**：在初始圆上径向卡钳提取边缘点并最小二乘拟合圆，输出圆心、半径、直径与圆度。
- **使用**：接在 `GrabImage` 后；提供初始圆心与半径；梯度阈值与卡钳数决定边缘点质量；exclusionRadius 剔除残差过大的离群点后重拟合（剩余点不足失败关闭）。
- **关键配置**：initialCenterX/Y、initialRadius、threshold、measureCount、searchLength、exclusionRadius。元数据：[metadata.json](../src/plugins/detection/MeasureCircle/metadata.json)。
- **检查**：结果包含 circle_center_x/y、circle_radius、circle_diameter、circle_roundness、edge_point_count；纯色图（零梯度不伪造边缘）与 2 通道输入失败关闭；本插件无 NoData/哨兵契约（高度图哨兵处理见 `3DPreProcessing`）。

### `EdgeDefectDetection` - 边缘缺陷检测

- **用途**：对参考边缘（PointSet2D）拟合基准圆，按角序卡钳实测边缘，按偏差阈值检测凸出/凹陷缺陷区域。
- **使用**：image 接灰度/高度图，reference_edge 接上游点集（如 `MeasurementInput` point_set 或拟合输出）；参考点按角序排序逐条测量，失败射线与角度空洞作为区域分隔。
- **关键配置**：threshold（缺陷阈值）、searchLength（搜索半长）、isConvex（计凸出为缺陷）。元数据：[metadata.json](../src/plugins/detection/EdgeDefectDetection/metadata.json)。
- **检查**：has_defect 与 defect_count（选定极性区域数）恒一致；convex/concave_count 为区域数；defect_regions Table 含极性/原始索引/角度/wraps_zero/射线数/偏差；参考点不足/退化点集基准圆拟合失败/有效射线数与角度覆盖率不足均失败关闭（本插件无 autoNoData/哨兵契约，哨兵处理见 `3DPreProcessing`）。

### `ColorRecognition` - 颜色区域识别

- **用途**：识别图像中的指定颜色区域，用于标签、指示灯、色块或颜色缺陷判断。
- **使用**：接在光照稳定的图像或预处理输出之后，选择目标颜色并单步核对区域结果。
- **关键配置**：目标颜色。元数据：[metadata.json](../src/plugins/detection/ColorRecognition/metadata.json)。
- **检查**：通过主视图观察识别区域；遇到颜色漂移时先校正光源、白平衡和上游图像质量。

### `FindCircle` - 霍夫找圆

- **用途**：使用霍夫变换检测圆形或圆孔，输出圆心、半径和得分。
- **使用**：接在图像或边缘增强输出之后，先把半径范围收窄到目标尺寸，再逐步调整阈值。
- **关键配置**：最小/最大半径、Canny 高阈值、累加器阈值。元数据：[metadata.json](../src/plugins/detection/FindCircle/metadata.json)。
- **检查**：结果页显示 `circle_center_x`、`circle_center_y`、`circle_radius`、`circle_score`；主视图应看到圆形叠加。

### `JiErHanDefectsDet` - 焊接缺陷候选检测（实验性）

- **用途**：**实验性候选检测**——基于边缘+轮廓启发式定位焊接缺陷候选区域，**非真实工业模型**；输出仅供人工复核或下游二次筛选，不得直接作为放行结论。
- **使用**：接在符合该场景成像条件的图像预处理后，先用已标注的正常/异常样本评估候选质量，再接报警或结果输出模块；生产放行须叠加人工或模型复核。
- **关键配置**：阈值。元数据：[metadata.json](../src/plugins/detection/JiErHanDefectsDet/metadata.json)。
- **检查**：将候选结果与样本标签逐一比对，明确漏检/误检率后方可进入后续链路；阈值调整应同时关注漏检和误检。

### `Matching` - 模板匹配

- **用途**：在图像中查找与模板相似的区域，适合定位固定特征、基准或重复工件。
- **使用**：将待检图像接入模块，并在模块配置中准备与现场尺度一致的模板；先调匹配阈值，再限制最大匹配数。
- **关键配置**：匹配阈值、最大匹配数。元数据：[metadata.json](../src/plugins/detection/Matching/metadata.json)。
- **检查**：确认每个匹配位置均落在真实目标上；模板发生旋转、尺寸或光照变化时应重新验证。

### `MeasureLine` - 直线检测与测量

- **用途**：检测图像中的线段并按长度、角度和阈值过滤。
- **使用**：接在边缘清晰的图像之后；用最小/最大长度排除干扰，再用角度范围筛选目标方向。
- **关键配置**：最小/最大长度、阈值、最小/最大角度。元数据：[metadata.json](../src/plugins/detection/MeasureLine/metadata.json)。
- **检查**：在主视图核验线段位置和方向，确认长度与角度筛选未排除有效边缘。

### `MeasureRect` - 矩形检测与测量

- **用途**：检测矩形结构并按面积与阈值筛选，用于外形、窗口和标签区域测量。
- **使用**：接在对比度足够的图像或预处理之后；先限定面积区间，再微调两个检测阈值。
- **关键配置**：最小/最大面积、阈值 1、阈值 2。元数据：[metadata.json](../src/plugins/detection/MeasureRect/metadata.json)。
- **检查**：核对主视图叠加矩形和实际轮廓，关注反光和破边造成的误检。

### `QRCode` - 二维码识别

- **用途**：读取 QR 码，用于追溯、工单绑定和产品分流。
- **使用**：接在清晰、对焦正确的图像之后；必要时先做灰度或增强处理。
- **关键配置**：码类型（当前仅支持二维码 QR_Code；Code_128/Code_39/EAN 等条码需额外库支持，暂未开放）。元数据：[metadata.json](../src/plugins/detection/QRCode/metadata.json)。
- **检查**：在检查器和日志确认解析文本；对失败样本先检查码的像素尺寸、模糊和反光。

### `SamPredict` - SAM 点/框 prompt 分割

- **用途**：调用 sam_server 完成 set_image+predict，输出强类型 Region2D（polygon/bbox/maskRle/score/label），供交互式分割与下游区域消费。
- **使用**：接 `GrabImage` 等 Image2D 图像源；points（正点 `[[x,y],...]`）与 box（`[x,y,w,h]`，w/h>0）至少提供一个 prompt，negativePoints 可排除区域；serverUrl 指向 SAM 服务（默认 `http://127.0.0.1:8990`）。
- **关键配置**：serverUrl、label、points、negativePoints、box、timeoutMs（100–120000）。元数据：[metadata.json](../src/plugins/detection/SamPredict/metadata.json)。
- **检查**：成功写出 region（Region2D 契约端口）与 score；prompt 原样透传后端（points_pos/points_neg/box）；超时、后端错误、引擎取消（stop，等待期间轮询取消令牌）或返回区域无效均失败关闭，不伪造区域。

## 几何测量（13）

### `FitEllipse` - 点集椭圆拟合

- **用途**：对 PointSet2D 点集做最小二乘椭圆拟合（RANSAC 剔离群），输出中心、长短半轴、角度与椭圆度。
- **使用**：fit_points 接上游点集（如 `MeasurementInput` point_set）；插件判定与核心 portValueMatchesType(PointSet2D) 契约严格一致，非法载荷（字符串/扁平列表/非有限坐标）失败关闭。
- **关键配置**：threshold（内点阈值）、iterations（RANSAC 迭代）、minAxis/maxAxis（半轴范围）。元数据：[metadata.json](../src/plugins/geometry/FitEllipse/metadata.json)。
- **检查**：结果包含 ellipse_center_x/y、ellipse_major_r/minor_r、ellipse_phi（度、[0,180) 归一）、ellipse_ellipticity、ellipse_error；退化/共线/重复点集失败关闭。

### `FitPlane` - 高度图平面拟合

- **用途**：高度图旋转矩形 ROI 内对有效像素最小二乘拟合平面，输出法向量、平面距离与平面度。
- **使用**：接高度图源（或 `3DPreProcessing` 输出）；ROI 长边/短边为半长（HALCON 口径），同 0 为全图；invalidValue/autoNoData 控制无效像素与哨兵处理。
- **关键配置**：roiCenterX/Y、roiLength1/2、roiAngle、pixelSizeX/Y、zScale、invalidValue、autoNoData。元数据：[metadata.json](../src/plugins/geometry/FitPlane/metadata.json)。
- **检查**：plane 为 Plane3D 契约（可与 `PointSurfaceDistance` 组合），另有 plane_nx/ny/nz、plane_d、flatness、max/min_deviation、rms、valid_pixel_count；共线/秩亏/歧义/全无效失败关闭。

### `GapMeasure3D` - 高度图截面间隙测量

- **用途**：ROI 内提取单截面轮廓（行均值），导数寻峰拟合拐角，计算间隙宽度与规格判定（对位偏移测量）。
- **使用**：接高度图源；ROI 截面长度/行取宽决定轮廓；导数阈值与峰最小间距过滤伪拐角；无效值与缺失条带不伪造边缘（平滑对无效位置保留 NaN）。
- **关键配置**：roiCenterX/Y、roiLength、roiHeight、pixelSizeX、zScale、smoothSigma、medianSize、derivativeThreshold、edgeTrim、minPeakDistance、invalidValue、offsetMm、specUpperLimit、measureFailValue、autoNoData。元数据：[metadata.json](../src/plugins/geometry/GapMeasure3D/metadata.json)。
- **检查**：gap_width、gap_offset_width、corner_dx/dz/dist_mm、is_pass、gap_found、gap_algorithm；未检出时按契约输出 measureFailValue 且 gap_found=false（非伪成功）。

### `MeasurementInput` - 测量输入适配器

- **用途**：把拾取或填写的点、线、面写入流程数据，是几何测量模块的标准上游。
- **使用**：根据下游测量选择模式：`point_pair` 用于两点，`point_line` 用于点到线，`line_pair` 用于两线，`point_plane` 用于点到平面；在主视图拾取或在配置页录入坐标。
- **关键配置**：模式、点 1/点 2、点、线、线 1/线 2、平面。`point_pair` 接受两个同维度的二维图像像素点或三维 `World3D` 点；二维可保留图像来源映射，三维不映射到来源图像。2D 线段为 `x1,y1,x2,y2`；平面由三个 3D 点组成。元数据：[metadata.json](../src/plugins/geometry/MeasurementInput/metadata.json)。
- **检查**：主视图应显示拾取的点/线/面；输出会携带相应键与 `measurement_input_mode`。点线与线线距离为 2D 概念，线端点不使用 Z 值。

### `DistancePP` - 两点距离

- **用途**：计算两点的二维欧氏距离及 `ΔX`、`ΔY`。
- **使用**：将 `MeasurementInput` 设为 `point_pair`，连接到本模块；在 2D 主视图拾取两个点或填写坐标后运行。
- **关键配置**：无额外参数。元数据：[metadata.json](../src/plugins/geometry/DistancePP/metadata.json)。
- **检查**：结果包含 `distance`、`delta_x`、`delta_y`；主视图应能对应到两点之间的测量关系。

### `DistancePL` - 点到线距离

- **用途**：计算一个二维点到一条二维直线的垂距及垂足位置。
- **使用**：将 `MeasurementInput` 设为 `point_line`，先提供点和线段后再连接本模块。
- **关键配置**：无额外参数。元数据：[metadata.json](../src/plugins/geometry/DistancePL/metadata.json)。
- **检查**：结果包含 `distance`、`foot_x`、`foot_y`；确认垂足落在预期的几何关系上。

### `LinesDistance` - 两线距离

- **用途**：计算两条二维直线的距离。
- **使用**：将 `MeasurementInput` 设为 `line_pair`，定义两条线后连接到本模块；适合平行边、间隙和偏移量检查。
- **关键配置**：无额外参数。元数据：[metadata.json](../src/plugins/geometry/LinesDistance/metadata.json)。
- **检查**：结果数据为 `distance`；非平行或线段定义错误时应先回到主视图检查端点。

### `MeasureGap` - 2D/3D 间隙测量

- **用途**：计算两点之间的间隙距离，并输出 XYZ 三个方向的差值。
- **使用**：将 `MeasurementInput` 设为 `point_pair` 并连接两个同维度点。二维点按图像像素坐标处理，Z 按 0；三坐标点按 `World3D` 处理。`Any` 端口允许先建立连线，具体消费者会在运行时按自身输入类型校验；例如 FitCircle 的 `fit_points` 只接受二维点集。外部基准和物理单位由工程提供。
- **关键配置**：无额外参数。元数据：[metadata.json](../src/plugins/geometry/MeasureGap/metadata.json)。
- **检查**：结果包含 `gap_distance`、`gap_delta_x`、`gap_delta_y`、`gap_delta_z` 和维度标记。

### `PointSurfaceDistance` - 点到平面距离

- **用途**：计算 3D 点到由三个 3D 点定义的平面的距离和垂足。
- **使用**：将 `MeasurementInput` 设为 `point_plane`，在点云中拾取一个测量点和三个平面点后连接本模块。
- **关键配置**：无额外参数。元数据：[metadata.json](../src/plugins/geometry/PointSurfaceDistance/metadata.json)。
- **检查**：结果包含 `distance`、`foot_x`、`foot_y`、`foot_z`；平面三点共线会导致计算失败。

### `FitCircle` - 点集圆拟合

- **用途**：对点集拟合圆，适合由 ROI、边缘或特征提取得到的离散圆周点。
- **使用**：上游必须提供 `fit_points` 点集；设置合理的半径范围和迭代次数，再单步检查拟合误差与圆形叠加。
- **关键配置**：阈值、迭代次数、最小/最大半径。元数据：[metadata.json](../src/plugins/geometry/FitCircle/metadata.json)。
- **检查**：确认拟合圆覆盖目标边缘且误差可接受；点集质量不足时应先优化上游 ROI 或特征提取。

### `FitLine` - 点集直线拟合

- **用途**：对点集拟合直线，输出直线端点、方向、距离参数和拟合误差。
- **使用**：上游必须提供 `fit_points`；选择拟合方法，设置阈值和迭代次数后运行。
- **关键配置**：拟合方法、阈值、迭代次数。元数据：[metadata.json](../src/plugins/geometry/FitLine/metadata.json)。
- **检查**：结果数据包括 `line_row1`、`line_col1`、`line_row2`、`line_col2`、`line_phi`、`line_rho`、`line_error`。

### `FreeformSurface` - 自由曲面点云分析

- **用途**：对自由曲面点云进行处理和分析，适合非规则工件的采样与曲面特征准备。
- **使用**：接在 `LoadPointCloud` 后；模块对输入中的全部点进行 SVD 平面拟合、点到平面的 RMS 粗糙度计算和投影凸包面积计算。
- **关键配置**：无。旧工程中的 `samplingInterval` 字段会被忽略，不参与计算。元数据：[metadata.json](../src/plugins/geometry/FreeformSurface/metadata.json)。
- **检查**：确认 `point_count`、`surface_area`、`surface_roughness` 与输入点云一致；粗糙度单位沿用输入坐标单位，面积单位为该坐标单位的平方。工程未声明坐标单位时不要假定为毫米。

### `RegionStats` - Region2D 区域统计

- **用途**：消费 Region2D 区域载荷，输出面积、外接矩形、质心、点数、置信度与标签，用于分割区域筛选与结果核验。
- **使用**：region 端口接 `SamPredict` 的 region 输出，或符合 Region2D 契约的载荷：强类型 Region2D；map 形态**必须同时含 polygon 与 bbox 字段**（bbox 为 `[x,y,w,h]` 4 个有限数值，polygon<3 点时 w/h 须 >0），polygon 元素为 QPointF 或 `[x,y]` 数值列表。polygon≥3 点按 shoelace 计算面积与面积质心，<3 点回退外接矩形面积与中心。
- **关键配置**：无可配置参数。元数据：[metadata.json](../src/plugins/geometry/RegionStats/metadata.json)。
- **检查**：region_area、bbox_x/y/w/h、point_count、centroid_x/y、score、label；不符合契约的载荷（含 NaN/Inf 等非有限数值分量、score 越界）失败关闭；polygon-only 强类型的外接矩形由多边形推导，退化多边形质心回退外接矩形中心。

## 坐标标定（2）

### `CalculateOffset` - 对位偏移计算

- **用途**：offset = 实测(current) − 参考(target)，角度差归一化到 (-180,180]，供对位补正输出平移+角度偏移（与旧版 MathCoord−ModeCoord 方向一致）。
- **使用**：当前坐标/角度可经端口 current_point（Point3D，取 x,y 忽略 z）与 current_angle（Number）逐帧覆盖（可与 `Matching`、`MeasurementInput` 输出组合），无端口时回退参数；端口类型错误/非有限值失败关闭。
- **关键配置**：currentX/Y/Angle、targetX/Y/Angle。元数据：[metadata.json](../src/plugins/calibration/CalculateOffset/metadata.json)。
- **检查**：结果包含 offset_x/offset_y/offset_a；旧版 Hommat2DTrans 仿射与旋转中心补正未实现（台账 partial），坐标按参数单位直接作差。

### `N点标定` - 平面坐标转换

- **用途**：通过至少四组图像坐标与世界坐标点建立仿射或透视标定，用于像素坐标与现场坐标转换。
- **使用**：接在有效图像后，在高级配置中录入或采集标定点对；选择仿射或透视模型，计算后检查重投影误差，再决定是否输出变换后的图像。
- **关键配置**：标定类型、输出宽度/高度、逆变换、运行时清除点。元数据：[metadata.json](../src/plugins/calibration/NPointCalibration/metadata.json)。
- **检查**：输出包含 `calibration_valid`、`reprojection_error`、`point_count`。手工逐点采集后若要跨运行保留点，应关闭“运行时清除点”。

## 相机驱动（3）

> 相机插件是设备驱动，不作为普通图像处理节点串联。先在硬件配置中确认设备被发现，再在 `GrabImage` 的“相机”字段选择对应 ID。

### `DirectShow Camera` - Windows 通用相机

- **用途**：通过 Windows DirectShow 接入兼容的 USB、工业或虚拟视频设备。
- **使用**：在 Windows 上连接设备并刷新硬件配置，确认设备名称后，在 `GrabImage` 中选择该相机。
- **关键配置**：驱动本身无流程参数。元数据：[metadata.json](../src/plugins/camera/DirectShowCamera/metadata.json)。
- **检查**：先用单帧采集验证图像、曝光和设备占用状态；设备被其他程序独占时采集会失败。

### `Hikvision Camera` - 海康 MVS 相机

- **用途**：通过海康 MVS SDK 接入 GigE 或 USB3 工业相机。
- **使用**：安装与系统匹配的 MVS SDK，连接相机并在硬件配置确认发现结果，再由 `GrabImage` 使用。
- **关键配置**：驱动本身无流程参数。元数据：[metadata.json](../src/plugins/camera/HikvisionCamera/metadata.json)。
- **检查**：确认网卡、相机 IP、SDK 版本和独占访问权；再测试曝光、增益和采集超时。

### `Video4Linux2 Camera` - Linux V4L2 相机

- **用途**：在 Linux 中通过 V4L2 接入标准视频设备。
- **使用**：确认设备节点与当前用户访问权限，在硬件配置发现设备后由 `GrabImage` 选择。
- **关键配置**：驱动本身无流程参数。元数据：[metadata.json](../src/plugins/camera/V4L2Camera/metadata.json)。
- **检查**：验证设备节点、权限和像素格式；先完成单帧采集再加入循环流程。

## 通信（6）

### `PLC通信测试` - Modbus TCP 连通性

- **用途**：在正式读写之前测试 PLC 的 Modbus TCP 连接是否可达。
- **使用**：放在调试流程或设备自检流程中，填写 PLC IP、端口和超时；成功后再接入读写节点。
- **关键配置**：IP 地址、端口、超时。元数据：[metadata.json](../src/plugins/communication/PLCCommunicatePlugin/metadata.json)。
- **检查**：运行日志应明确连接成功或错误原因；现场部署前必须核对 VLAN、防火墙和端口 502 策略。

### `PLC读取` - Modbus 保持寄存器读取

- **用途**：通过 Modbus TCP 读取连续保持寄存器，并写入流程数据。
- **使用**：在 `PLC通信测试` 验证后设置站号、起始地址和读取数量；为输出变量命名，供下游条件、变量或输出节点引用。
- **关键配置**：IP 地址、端口、从站 ID、起始地址、读取数量、输出变量、超时。元数据：[metadata.json](../src/plugins/communication/PLCReadPlugin/metadata.json)。
- **检查**：输出变量保存寄存器数组，并提供同名 `_count` 数量；确认 PLC 地址基准与寄存器类型一致。

### `PLC写入` - Modbus 保持寄存器写入

- **用途**：通过 Modbus TCP 写入一个或多个保持寄存器。
- **使用**：先确认读写权限和地址映射；设置立即值或从上游变量取值，最后把节点放在检测结论之后。
- **关键配置**：IP 地址、端口、从站 ID、起始地址、值、数据来源、超时。元数据：[metadata.json](../src/plugins/communication/PLCWritePlugin/metadata.json)。
- **检查**：先在安全寄存器上验证写入；生产中应避免把未校验的视觉结果直接写入设备控制地址。

### `串口通信` - 串口读写

- **用途**：按串口参数向外设发送数据或读取回应。
- **使用**：选择正确的串口设备和通信参数，设置读、写或组合操作；读取值写入指定变量名后可供下游使用。
- **关键配置**：串口、波特率、数据位、校验位、停止位、流控制、超时、发送数据、读取变量名、操作模式。元数据：[metadata.json](../src/plugins/communication/SerialPort/metadata.json)。
- **检查**：先确认外设协议和换行/帧格式，再在日志检查超时、校验和返回内容。

### `TCP客户端` - TCP 主动通信

- **用途**：连接指定主机并发送或读取 TCP 数据。
- **使用**：配置服务器主机和端口，选择读写操作；将读取结果写入变量供判断、记录或转发使用。
- **关键配置**：主机地址、端口、超时、发送数据、读取变量名、操作模式。元数据：[metadata.json](../src/plugins/communication/TCPClient/metadata.json)。
- **检查**：先用测试服务验证连通性和协议，再处理生产服务的重连、超时和编码要求。

### `TCP服务器` - TCP 被动通信

- **用途**：监听端口并与 TCP 客户端收发数据。
- **使用**：先选择监听地址，再设置端口和超时并选择读写模式；将读到的数据命名为下游变量。`Any` 会监听所有网络接口，`LocalHost` 仅允许本机连接。应按部署需要选择最窄的监听范围，并确认网络隔离和防火墙规则。
- **关键配置**：监听地址（默认 `Any`，即所有网络接口；可选 `LocalHost`，仅本机）、端口、超时、发送数据、读取变量名、操作模式。元数据：[metadata.json](../src/plugins/communication/TCPServer/metadata.json)。
- **检查**：确认端口未被占用；在选择的接口范围内用独立客户端验证连接、读写时序和断开行为，并核对主机防火墙是否允许预期来源访问。

## 逻辑控制（9）

### `条件判断` - 变量比较

- **用途**：比较一个流程变量并产生真/假判断，作为后续控制流条件。
- **使用**：先由检测、通信或变量节点准备变量，再填写变量名、比较运算符和比较值。
- **关键配置**：变量名、运算符、比较值。元数据：[metadata.json](../src/plugins/logic/Condition/metadata.json)。
- **检查**：用单步确认变量存在且类型正确；变量未配置或名称不匹配会在运行时失败。

### `延时` - 固定等待

- **用途**：在流程中等待指定毫秒数，适合外设稳定、触发间隔或简单节拍控制。
- **使用**：将节点放在需要等待的位置，设置最小必要时长；循环在线流程中应评估总节拍影响。
- **关键配置**：延迟。元数据：[metadata.json](../src/plugins/logic/Delay/metadata.json)。
- **检查**：节点耗时应接近配置值；需要可中止的等待时使用流程“停止”验证取消行为。

### `条件分支` - If 控制流

- **用途**：依据布尔链接或表达式决定紧随其后的模块是否执行。
- **使用**：将判断变量或表达式准备在上游，选择条件类型；布尔模式可设置反转，表达式模式填写条件。
- **关键配置**：条件类型、布尔链接、表达式、布尔取反。元数据：[metadata.json](../src/plugins/logic/If/metadata.json)。
- **检查**：对真/假两组输入分别单步运行，确认后续节点执行关系符合预期。

### `循环` - 固定次数循环

- **用途**：按指定次数重复紧随其后的流程模块。
- **使用**：将需要重复执行的模块置于循环后，设置循环次数；如需提前退出，结合“停止循环”。
- **关键配置**：循环次数。元数据：[metadata.json](../src/plugins/logic/Loop/metadata.json)。
- **检查**：先用小次数单步验证执行顺序和累计副作用，再设置正式次数。

### `并行执行` - 多分支并行控制

- **用途**：从 `branch` 控制端口启动多个独立分支；多个分支连接回下一个并行节点的 `control` 端口时按 `all` 策略汇合。
- **使用**：设置最大并发数并连接至少两个分支。只有 `worker` 亲和、声明 `execution.threadSafe=true`、非阻塞且无断点的模块会并发执行，其余模块由引擎按序串行执行。
- **关键配置**：最大并发数。元数据：[metadata.json](../src/plugins/logic/Parallel/metadata.json)。
- **检查**：分别验证并行分支耗时、汇合后执行顺序，以及禁用节点、断点和失败取消行为。

### `队列输入` - 入队

- **用途**：把流程变量写入具名队列，解耦生产者和消费者步骤。
- **使用**：设置队列名称和上游数据变量；对应的“队列输出”必须使用同一队列名称。
- **关键配置**：队列名称、数据变量。元数据：[metadata.json](../src/plugins/logic/QueueIn/metadata.json)。
- **检查**：先确认变量存在，再观察消费者能否按预期取到数据；避免无限入队导致内存增长。

### `队列输出` - 出队

- **用途**：从具名队列读取数据并写到指定输出变量。
- **使用**：与“队列输入”使用同一队列名；调试时可启用仅查看不移除，确认无误再启用出队。
- **关键配置**：队列名称、输出变量、仅查看不移除。元数据：[metadata.json](../src/plugins/logic/QueueOut/metadata.json)。
- **检查**：确认输出变量值和队列消费顺序；空队列不是有效业务数据，应在逻辑上处理。

### `停止循环` - 提前退出

- **用途**：置于循环内部，在满足业务条件时停止当前循环。
- **使用**：将其放在需要结束的位置，并由上游条件确保只在目标情形触发。
- **关键配置**：无额外参数。元数据：[metadata.json](../src/plugins/logic/StopWhile/metadata.json)。
- **检查**：用会触发和不会触发的两组数据验证循环次数与退出位置。

### `条件循环` - While 控制流

- **用途**：在比较条件为真时重复执行紧随其后的流程模块。
- **使用**：先准备条件变量，设置比较方式、比较值和最大迭代次数；最大迭代次数必须作为防止死循环的保护。
- **关键配置**：条件变量、比较方式、比较值、最大迭代次数。元数据：[metadata.json](../src/plugins/logic/While/metadata.json)。
- **检查**：用小上限验证条件更新路径；若条件变量在循环体中不会变化，应改用固定次数循环或补充更新节点。

## 系统工具（8）

### `DataCheck` - 数据校验

- **用途**：检查数据的格式、数值范围或长度，为后续写入、通信和报警提供防线。
- **使用**：接在数据生成节点后，选择检查类型并填写与业务一致的范围或长度限制。
- **关键配置**：检查类型、最小/最大值、最小/最大长度。元数据：[metadata.json](../src/plugins/system/DataCheck/metadata.json)。
- **检查**：用边界值和非法值分别执行，确认失败会阻止后续不安全操作。

### `Folder` - 文件夹操作

- **用途**：创建、删除或遍历文件夹，用于结果归档和批量输入组织。
- **使用**：将节点放在文件操作前，选择操作模式并提供文件夹路径；删除操作应先在测试目录验证。
- **关键配置**：操作模式、文件夹路径。元数据：[metadata.json](../src/plugins/system/Folder/metadata.json)。
- **检查**：确认路径权限和实际文件系统结果；生产流程避免无条件删除共享目录。

### `SaveData` - 结果数据保存

- **用途**：把流程数据写入文件，适合测量记录、检测结论和追溯数据。
- **使用**：接在生成结果的末端，设置文件路径、格式和是否追加；先验证失败时流程会报告错误而不会伪装成功。
- **关键配置**：文件路径、文件格式、追加模式。元数据：[metadata.json](../src/plugins/system/SaveData/metadata.json)。
- **检查**：确认文件存在、格式可被目标系统读取，追加模式不会造成字段或编码不一致。

### `ShowPoint` - 点坐标显示

- **用途**：在图像上叠加点标记，便于核验拾取点、定位点或测量端点。
- **使用**：接在已经产生点坐标的节点后，设置标记大小和 RGB 颜色；应选用与图像背景对比足够的颜色。
- **关键配置**：标记大小、颜色 R/G/B。元数据：[metadata.json](../src/plugins/system/ShowPoint/metadata.json)。
- **检查**：主视图中的标记应与检查器数据一致；错误位置通常来自上游坐标系或尺度不一致。

### `SystemTime` - 系统时间

- **用途**：获取当前系统时间，供文件命名、日志和数据追溯使用。
- **使用**：在需要时间戳的位置插入模块，使用 Qt 时间格式设置输出格式，再交给字符串或写文件模块。
- **关键配置**：时间格式。元数据：[metadata.json](../src/plugins/system/SystemTime/metadata.json)。
- **检查**：确认时区、格式和下游文件名要求一致；现场系统时间应由运维统一校准。

### `TableOutPut` - 表格输出

- **用途**：以表格形式组织流程数据，适合结果查看和后续记录。
- **使用**：在需要汇总的节点后设置行数、列数，并用前置模块准备各单元数据。
- **关键配置**：行数、列数。元数据：[metadata.json](../src/plugins/system/TableOutPut/metadata.json)。
- **检查**：确认表格维度与下游导出或显示需求一致，避免行列数与实际数据不匹配。

### `TimeSlice` - 耗时测量

- **用途**：测量指定流程段的执行耗时，辅助瓶颈定位和节拍优化。
- **使用**：在被测流程段的起止位置放置同名时间切片节点，并选择对应模式；先在单次运行中测量，再评估循环场景。
- **关键配置**：切片名称、模式。元数据：[metadata.json](../src/plugins/system/TimeSlice/metadata.json)。
- **检查**：检查器和日志中的耗时应覆盖目标节点；不要把文件 I/O、相机等待与算法耗时混为一谈。

### `WriteText` - 文本写入

- **用途**：将文本写入文件，适合日志、批次记录和简单结果导出。
- **使用**：填写文件路径和文本内容，按需要选择覆盖或追加；路径目录应由上游 `Folder` 创建或确认存在。
- **关键配置**：文件路径、文本内容、追加模式。元数据：[metadata.json](../src/plugins/system/WriteText/metadata.json)。
- **检查**：确认编码、换行和追加策略符合消费端要求，避免循环运行产生不可控的大文件。

## 变量（6）

### `变量定义` - 创建全局变量

- **用途**：在全局变量管理器中创建变量，为条件、计算、格式化和通信建立明确的命名来源。
- **使用**：在流程前段定义变量名、类型和初始值；后续所有引用使用同一名称。
- **关键配置**：变量名、变量类型、初始值。元数据：[metadata.json](../src/plugins/variable/VarDefinePlugin/metadata.json)。
- **检查**：支持 `int`、`double`、`string`、`bool`；先确认类型与下游比较或通信要求一致。

### `变量赋值` - 更新变量

- **用途**：更新已存在变量，支持直接值、表达式或引用其他变量。
- **使用**：先通过“变量定义”创建目标变量，再设置变量名和新值；在循环中应明确每次迭代的更新规则。
- **关键配置**：变量名、值。元数据：[metadata.json](../src/plugins/variable/VarSetPlugin/metadata.json)。
- **检查**：单步后检查变量实际值，避免把字符串、数值和布尔表达式混用。

### `创建字符串` - 字符串初始化

- **用途**：创建并初始化字符串变量，用于文件名、设备命令、标签和日志。
- **使用**：选择字符串来源，填写固定字符串或上游来源，并指定输出变量名。
- **关键配置**：字符串来源、固定字符串、输出变量名。元数据：[metadata.json](../src/plugins/variable/CreateString/metadata.json)。
- **检查**：确认变量名唯一且内容满足下游编码与格式要求。

### `数学运算` - 基本计算

- **用途**：对两个操作数执行基础数学运算，并把结果写入变量。
- **使用**：准备操作数 A/B，选择运算类型并设置输出变量；测量值转控制量前应先统一单位。
- **关键配置**：操作模式、操作数 A、操作数 B、输出变量。元数据：[metadata.json](../src/plugins/variable/MathPlugin/metadata.json)。
- **检查**：针对除零、类型转换和边界值单步验证，避免直接将未校验结果写入 PLC。

### `分割字符串` - 字段拆分

- **用途**：按分隔符或正则表达式拆分字符串，并以统一前缀输出多个字段。
- **使用**：将输入字符串接入，设置分隔符和输出前缀；格式不固定时先在样本上验证正则表达式。
- **关键配置**：输入字符串、分隔符、使用正则、输出前缀、最大分割数。元数据：[metadata.json](../src/plugins/variable/SplitString/metadata.json)。
- **检查**：确认字段数量、顺序和空字段处理符合协议；最大分割数可防止异常长输入产生过多变量。

### `字符串格式化` - 模板拼接

- **用途**：按格式模板拼接多个变量，常用于结果行、文件名和外部协议报文。
- **使用**：设置格式模板、按顺序列出输入变量并指定输出变量；先用固定样本检查占位符和类型。
- **关键配置**：格式模板、输入变量、输出变量。元数据：[metadata.json](../src/plugins/variable/StrFormatPlugin/metadata.json)。
- **检查**：确认输出字符串无缺失字段、单位错误或非法文件名字符。

## Hymson 3D（2）

Hymson 3D 分类插件通过 `hymson3d_bridge` 防腐层调用 `external/HymsonVision3D` 子模块算法（默认构建开关 `-DENABLE_HYMSON3D=ON`），集成与扩展指南见 [HymsonVision3D 集成与插件开发指南](hymson3d-integration.md)。

### `DefectDetection` - 点云缺陷检测

- **状态**：当前仓库默认启用 `-DENABLE_HYMSON3D=ON`，在查找到 `HymsonVision3D` SDK 时经 `hymson3d_bridge` 编译并运行缺陷检测算法；若以 `-DENABLE_HYMSON3D=OFF` 构建或本机未找到 SDK，则插件回退为降级模式，运行时报错 `HymsonVision3D SDK 未启用，缺陷检测不可用`。
- **用途**：基于 HymsonVision3D 的点云特征检测缺陷，适合长边、圆角和高度相关的 3D 缺陷筛选。
- **输入**：连接 `LoadPointCloud` 或其他可提供点云的 3D 数据源；插件从 `ImageData` carrier 中零拷贝读取点云（或回退读取 `point_cloud` / `pointCloud` / `display_data` 中的点云）。
- **输出契约**：`image`（Any，透传或输出点云）、`defect_point_cloud`（PointCloud3D）、`has_defects`（Boolean）和 `defect_count`（Integer）。
- **关键配置**：长边/圆角法线角度、长边/圆角曲率阈值、高度阈值、半径、最小点数、最小缺陷尺寸、调试模式。元数据：[metadata.json](../src/plugins/hymson3d/DefectDetection/metadata.json)。
- **验收要求**：用于产线检测判定前，需先核对正常/缺陷样本的输出点数和点云位置，并用现场标注集评估检出率、误检率和耗时。

### `HymsonPlanarDegree` - 3D 点云平面度评估

- **用途**：基于 HymsonVision3D（`PlaneDetection`）对 3D 点云拟合基准平面并评估平面度（PV）、最大正/负偏差与 RMS 偏差，同时可输出按点偏差着色的热力图点云用于 3D 视窗直观检查。
- **使用**：接在 `LoadPointCloud`、`GrabImage`（2.5D TIFF + 栅格点云）或 `CropImage`（`3d`/`auto` 模式）之后；通过 `MeasurementData::pointCloudRef` 零拷贝读取点云，计算结果写入输出端口并通过 `IDisplayPort` 驱动 3D 视窗渲染。
- **关键配置**：平面度公差阈值（`toleranceThreshold`）、启用 RANSAC 鲁棒拟合（`useRansac`）、RANSAC 内点距离阈值（`ransacDistanceThreshold`）、RANSAC 迭代次数（`ransacIterations`）、输出偏差热力图点云（`colorizeByDeviation`）。元数据：[metadata.json](../src/plugins/hymson3d/PlanarDegree/metadata.json)。
- **检查**：核验输出 `planar_degree`（PV）、`pass`（合格判定）、`plane`（符合 `Plane3D` 3 点 9 数值契约的拟合平面）、`max_positive_dev`、`max_negative_dev`、`rms_dev`、`point_count` 以及 3D 视窗中的偏差热力图着色效果。

## 文档维护

- 本文按当前 `metadata.json` 覆盖 70 个插件定义；其中平台替代项或未启用的可选项不会全部出现在单次构建中。新增插件时必须同步增加本手册条目，并描述其上游数据、关键参数、结果和失败条件。
- 修改参数名称、范围、结果键或平台依赖时，应同时更新本手册与对应元数据，避免检查器与文档出现两套说法。
- 用户级流程示例见 [快速上手](quick-start.md)，运行时边界见 [架构说明](architecture.md)。

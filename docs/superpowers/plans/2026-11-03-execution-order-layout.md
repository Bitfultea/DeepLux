# 执行顺序与页面布局统一实施计划（B0–B5）

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 用同一份 `FlowOrderPlan` 驱动 RunEngine、流程树和画布，使纯数据流程的页面顺序与运行期顺序完全一致，控制流程满足前向依赖与分支分组；支持自由拖动、线性链重连和安全的跨栈撤销。

**Architecture:** 新增纯逻辑 `FlowGraphAnalyzer` 生成 `dataOrder`/`displayOrder`/rank/lane；`RunEngine` 保留既有 FIFO 数据排序；UI 新增 `FlowLayoutCoordinator` 消费计划并驱动画布/流程树/位置持久化；线性链重连通过候选图校验后事务提交，命令使用 session + 结构指纹失效。

**Tech Stack:** C++17、Qt 5.15/6、Qt Test、CMake、现有 Project/RunEngine/FlowCanvas 体系。

**Spec:** `docs/superpowers/specs/2026-11-02-execution-order-layout-design.md`

---

## 执行纪律与回退方式

- 从当前 `main` 在**隔离工作树**中新建分支，不直接改 main：
  `git worktree add ../DeepLux-execution-order -b feature/execution-order-layout`。
  后续所有批次的构建、测试、提交都在该工作树内执行，主工作区的未提交内容不参与本次实施。
- 每批开始前记录：`BATCH_BASE=$(git rev-parse HEAD)`。
- 每批一个独立提交；实现与测试同提交。
- 每批提交后立即执行 `git status --short`，必须为空；`git show --stat --oneline HEAD` 的文件清单必须与本批修改范围一致。后续验收以该提交为对象，不得以未提交的工作树状态代替。
- 竞态/UI 顺序测试使用确定性屏障（`QSignalSpy + QTRY`、`QSemaphore`、事件队列），不用 sleep 构造顺序。
- 提交前对本批 Files 列出的 C++ 文件执行 `clang-format -i`，并执行 `git diff --check`。
- **每批开始硬门禁**：`git status --short -- <本批 Files>` 必须为空（工作区与索引都干净）。若不为空，停止该批并询问；不得在脏基线上开始，也不得用 stash/补丁方案把既有改动夹带进本批。
- **失败回退（提交前）**：因为基线干净，允许对本批已跟踪文件执行 `git restore --staged --worktree -- <本批 Files>`，再删除本批新建文件；这是唯一允许的 restore 用法。禁止 `git reset --hard`，禁止把 restore 用作绕过脏基线的捷径。
- **失败回退（提交后）**：`git revert --no-edit <该批提交哈希>`；保持后续批次可审查。只有明确授权才允许在私有分支上 reset。
- 不触碰 `~/.deeplux/plugins`、真实工程和 API Key；全量测试使用临时 HOME。

---

# B0：基线与分支

**修改范围：** 无代码修改。

- [ ] **Step 1: 记录基线**

```bash
cd /home/charles/Data/Repo/DeepLux
git rev-parse HEAD
git status --short
grep -E "CMAKE_HOME_DIRECTORY|CMAKE_BUILD_TYPE|DEEPLUX_QT_PATH" build/CMakeCache.txt
```

Expected：记录 HEAD 与主工作区状态（仅作记录，不把主工作区改动带入实施）；`CMAKE_HOME_DIRECTORY` 指向本仓库。

- [ ] **Step 2: 建隔离工作树与分支**

```bash
git worktree add ../DeepLux-execution-order -b feature/execution-order-layout
cd ../DeepLux-execution-order
git status --short   # 必须为空
```

Expected：创建干净工作树；后续批次均在此目录执行。

- [ ] **Step 3: 基线构建与全量测试**

全新工作树不会继承原 `build/CMakeCache.txt`，必须显式传入已验证的 Qt 与 ONNX Runtime；不得关闭 `DEEPLUX_NATIVE_SAM` 绕过门禁。

```bash
export DEEPLUX_QT_CMAKE_DIR=/usr/lib/x86_64-linux-gnu/cmake/Qt5
export ONNXRUNTIME_DIR=/home/charles/Data/onnxruntime

test -f "$DEEPLUX_QT_CMAKE_DIR/Qt5Config.cmake"
test -f "$ONNXRUNTIME_DIR/include/onnxruntime_c_api.h"
test -e "$ONNXRUNTIME_DIR/lib/libonnxruntime.so"

cmake -S . -B build \
  -DBUILD_TESTS=ON \
  -DUSE_QT6=OFF \
  -DQt5_DIR="$DEEPLUX_QT_CMAKE_DIR" \
  -DDEEPLUX_QT_PATH= \
  -DONNXRUNTIME_DIR="$ONNXRUNTIME_DIR" \
  -DDEEPLUX_NATIVE_SAM=ON
cmake --build build -j4
ctest --test-dir build --output-on-failure -j4
```

Expected：
- 系统 Qt 必须为 5.15.3+（当前 `/usr/lib/x86_64-linux-gnu/cmake/Qt5` 为 5.15.3；低于该版本会因 OpenSSL 3 直接配置失败）；
- 配置输出包含 `Native SAM inference: enabled (onnxruntime at ...)`；
- 构建与全量测试通过。任一步失败则停止，不带病进入 B1。

若目标机器的路径不同，用该机器 `build/CMakeCache.txt` 中已验证可用的 `Qt5_DIR` 与 `ONNXRUNTIME_DIR` 替换；不得回落到 `/opt/Qt/5.15.2`（不支持 OpenSSL 3），也不得用 `-DDEEPLUX_NATIVE_SAM=OFF` 绕过缺失 SDK。

---

# B1：FlowGraphAnalyzer 与引擎排序兼容

**修改范围**
- 新增 `src/core/engine/FlowGraphAnalyzer.h/.cpp`。
- 修改 `src/core/engine/RunEngine.h/.cpp`：消费分析器，保留 FIFO `dataOrder`。
- 新增 `tests/test_flowgraphanalyzer.cpp`。
- `src/core/CMakeLists.txt`、`tests/CMakeLists.txt`。

**独立提交：** `feat(flow): add canonical execution plan analyzer`

### Task B1.1：分析器数据结构与 `dataOrder` FIFO

**Files:** create `FlowGraphAnalyzer.h/.cpp`, `tests/test_flowgraphanalyzer.cpp`.

- [ ] **Step 1: 写失败测试**

```cpp
#define DEEPLUX_BUILD_TESTS 1
#include "core/engine/FlowGraphAnalyzer.h"
#include "core/model/Project.h"
#include <QtTest/QtTest>

using namespace DeepLux;

namespace {
FlowGraphModule mod(const QString& id, ControlFlowType type = ControlFlowType::Sequential) {
    FlowGraphModule m;
    m.instanceId = id;
    m.flowType = type;
    return m;
}
ModuleConnection edge(const QString& from, const QString& to,
                      const QString& fromPort = QStringLiteral("image"),
                      const QString& toPort = QStringLiteral("image"),
                      const QString& type = QStringLiteral("data")) {
    ModuleConnection c;
    c.fromModuleId = from;
    c.toModuleId = to;
    c.fromPort = fromPort;
    c.toPort = toPort;
    c.edgeType = type;
    return c;
}
FlowGraphCatalog catalog(const QList<FlowGraphModule>& modules) {
    return FlowGraphCatalog{modules};
}
FlowOrderPlan planFor(const QList<FlowGraphModule>& modules, const QList<ModuleConnection>& edges,
                      const QStringList& order) {
    const FlowGraphCatalog c = catalog(modules);
    QString error;
    const QList<ModuleConnection> normalized = FlowGraphAnalyzer::normalizeConnections(c, edges, &error);
    return FlowGraphAnalyzer::analyze(c, normalized, order);
}
} // namespace

class TestFlowGraphAnalyzer : public QObject {
    Q_OBJECT
private slots:
    void testDataOrderKeepsFifoCompatibility() {
        const QList<FlowGraphModule> modules{mod("A"), mod("B"), mod("C")};
        const QList<ModuleConnection> edges{edge("A", "B")};
        const FlowOrderPlan plan = planFor(modules, edges, {"A", "B", "C"});
        QVERIFY2(plan.valid, qPrintable(plan.error));
        QCOMPARE(plan.dataOrder, (QStringList{"A", "C", "B"}));
    }

    void testDiamondDisplayOrderRespectsDependencies() {
        const QList<FlowGraphModule> modules{mod("A"), mod("B"), mod("C"), mod("D")};
        const QList<ModuleConnection> edges{edge("A", "B"), edge("A", "C"), edge("B", "D"), edge("C", "D")};
        const FlowOrderPlan plan = planFor(modules, edges, {"A", "B", "C", "D"});
        QVERIFY2(plan.valid, qPrintable(plan.error));
        const int ia = plan.displayOrder.indexOf("A");
        const int ib = plan.displayOrder.indexOf("B");
        const int ic = plan.displayOrder.indexOf("C");
        const int id = plan.displayOrder.indexOf("D");
        QVERIFY(ia < ib && ia < ic && ib < id && ic < id);
        QCOMPARE(plan.displayOrder.last(), QStringLiteral("D"));
    }

    void testPureControlChainHasDistinctRanks() {
        QList<FlowGraphModule> modules{mod("A"), mod("B"), mod("C")};
        const QList<ModuleConnection> edges{edge("A", "B", "next", "control", "control"),
                                            edge("B", "C", "next", "control", "control")};
        const FlowOrderPlan plan = planFor(modules, edges, {"A", "B", "C"});
        QVERIFY2(plan.valid, qPrintable(plan.error));
        QCOMPARE(plan.rankOf("A"), 0);
        QCOMPARE(plan.rankOf("B"), 1);
        QCOMPARE(plan.rankOf("C"), 2);
        QCOMPARE(plan.laneOf("A"), plan.laneOf("B"));
        QCOMPARE(plan.laneOf("B"), plan.laneOf("C"));
    }

    void testPureDataDisplayEqualsDataOrder() {
        const QList<FlowGraphModule> modules{mod("A"), mod("B"), mod("C")};
        const QList<ModuleConnection> edges{edge("A", "B")};
        const FlowOrderPlan plan = planFor(modules, edges, {"A", "B", "C"});
        QVERIFY(plan.valid);
        QCOMPARE(plan.displayOrder, plan.dataOrder);
    }
};

QTEST_MAIN(TestFlowGraphAnalyzer)
#include "test_flowgraphanalyzer.moc"
```

- [ ] **Step 2: 注册并确认失败**

`tests/CMakeLists.txt` 的 `TEST_SOURCES` 增加 `test_flowgraphanalyzer.cpp`。

```bash
cmake --build build -j4 --target test_flowgraphanalyzer
```

Expected：编译失败（`FlowGraphAnalyzer` 未定义）。

- [ ] **Step 3: 最小实现**

`FlowGraphAnalyzer.h`：

```cpp
#pragma once
#include "core/deeplux/ControlFlowType.h"
#include "core/deeplux/DataContract.h"
#include "core/model/Project.h"
#include <QHash>
#include <QList>
#include <QMap>
#include <QSet>
#include <QStringList>

namespace DeepLux {

// 共享描述符：instanceId 是 Project 模块实例 ID，与 ModuleConnection.fromModuleId/toModuleId 同命名空间；
// 不是运行期显示名。端口直接复用 ABI 的 PortSpec，不另造一套类型。
struct FlowGraphModule {
    QString instanceId;
    ControlFlowType flowType = ControlFlowType::Sequential;
    QList<PortSpec> inputPorts;
    QList<PortSpec> outputPorts;
};

// 解析上下文：一次分析/校验范围内的全部模块描述符。
struct FlowGraphCatalog {
    QList<FlowGraphModule> modules;
    const FlowGraphModule* find(const QString& instanceId) const;
};

struct FlowOrderNode {
    QString instanceId;
    int rank = 0;
    int lane = 0;
    int displayIndex = 0;
    QString branchLabel;
    QString controlParent;
};

struct FlowOrderPlan {
    bool valid = false;
    QString error;
    QStringList dataOrder;
    QStringList displayOrder;
    QList<FlowOrderNode> nodes;
    QList<ModuleConnection> controlEdges; // B1.4 复制到 RunEngine::m_controlEdges
    QSet<QString> loopBackEdges;
    QSet<QString> reentrantModules;
    QMap<QString, QSet<QString>> loopRegions;

    int rankOf(const QString& id) const;
    int laneOf(const QString& id) const;
};

class FlowGraphAnalyzer {
public:
    // 输入连接必须已由共享归一化函数处理；调用方不得各自推断边类型。
    static QList<ModuleConnection> normalizeConnections(const FlowGraphCatalog& catalog,
                                                        const QList<ModuleConnection>& connections,
                                                        QString* error);
    static FlowOrderPlan analyze(const FlowGraphCatalog& catalog,
                                 const QList<ModuleConnection>& normalizedConnections,
                                 const QStringList& moduleOrder);
};

} // namespace DeepLux
```

**共享描述符来源（引擎、UI、Agent、候选校验必须使用同一契约）：**

| 调用方 | 构建 `FlowGraphCatalog` 的来源 |
|---|---|
| `RunEngine::buildExecutionOrder` | 已加载的 `ModuleBase*`：`flowControlType()`、`inputPorts()`、`outputPorts()` |
| `MainWindow` / `FlowLayoutCoordinator` | 同一批 `m_flowModules` 运行期实例（与引擎同步的 ModuleBase），不得从树顺序或显示名推断 |
| `AgentActor::getFlowState` / 候选校验 | 按 `ModuleInstance.moduleId` 调用 `PluginManager::createModule()` 读取 `flowControlType()`/端口；同一调用内按 moduleId 缓存，用后销毁 |
| 单元测试 | 直接构造 `FlowGraphModule`（含 `PortSpec`），不依赖插件加载 |

约定：所有调用方都用 `FlowGraphAnalyzer::normalizeConnections` 归一化边类型；`PortSpec.control`、隐式 `next`/`control` 端口的判定只在该函数内实现一次。`FlowGraphAnalyzer` 不直接访问 PluginManager / ModuleBase，避免 core 反向依赖 UI 或全局单例。

实现 `dataOrder` 严格复现旧 FIFO：
- 仅 data 边建邻接；保持 `normalizedConnections` 声明顺序；
- 初始 ready 按 `moduleOrder` 顺序；
- FIFO `takeFirst`；
- `normalizedConnections` 为空时，`dataOrder = moduleOrder`（与 `RunEngine::getNextModule` 的空序回落一致）；
- 不可见节点按 moduleOrder 追加（防御）。

- [ ] **Step 4: 运行测试**

```bash
cmake --build build -j4 --target test_flowgraphanalyzer
ctest --test-dir build -R test_flowgraphanalyzer --output-on-failure
```

Expected：四条测试通过。

### Task B1.2：前向依赖 rank 与统一 lane

- [ ] **Step 1: 写失败测试**

增加：
- 普通控制链 rank 0,1,2（B1.1 已覆盖）；
- fan-out A→B/A→C：B/C 同 rank、lane 不同；
- If true/false 分支：两个入口同 rank、lane 不同，branchLabel 正确；
- 嵌套 If/Loop：子分支 rank 大于父分支；
- 环/非结构化控制流：`valid=false` 且 error 非空。

- [ ] **Step 2: 实现**

- 构造 `forwardEdges = data + control 前向边 - 回边`；
- 拓扑计算 rank；
- 按 rank 分组，主链 lane=0，其余节点按控制区域路径/分支顺序/稳定序分配 `0,-1,+1...`；
- 回边识别沿用旧引擎 reachability 规则（与 `buildExecutionOrder` 对照）。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_flowgraphanalyzer
ctest --test-dir build -R test_flowgraphanalyzer --output-on-failure
```

### Task B1.3：displayOrder 稳定拓扑

- [ ] **Step 1: 写失败测试**

- 菱形 D 在 B/C 之后（B1.1 已覆盖）；
- 纯数据 `displayOrder == dataOrder`；
- 含控制边时 displayOrder 是前向图合法拓扑序；
- 连接声明顺序变化时 `dataOrder` 变化（A→B/A→C 与 A→C/A→B）。

- [ ] **Step 2: 实现**

- 纯数据图：直接复用 `dataOrder`；
- 含控制边：Kahn over `forwardEdges`；ready 优先级 = 控制分支分组键 + `dataOrderIndex`；
- 不允许纯 DFS 最终序。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_flowgraphanalyzer
ctest --test-dir build -R test_flowgraphanalyzer --output-on-failure
```

### Task B1.4：RunEngine 接入与差分

- [ ] **Step 1: 冻结旧算法参考（在修改 RunEngine 之前）**

同源比较（新引擎 vs 新分析器）不能证明兼容。先把当前旧实现固化为独立参考，再接入：
- 在 `tests/test_runengine.cpp` 内保留一份测试专用 `legacyExecutionOrder(...)`，逐行复现当前 `buildExecutionOrder` 的数据边 FIFO、控制边收集、回边/reentrant/loop region 判定；
- 为代表性工程建立基准夹具：纯数据链、菱形依赖、If true/false、Loop/While 回边、Parallel、嵌套控制、无连接顺序列表；
- 基准写入测试常量（moduleOrder、连接声明顺序、期望 `executionOrder`、`controlEdges` 键、`loopBackEdges`、`reentrantModules`、`loopRegions`），提交前用旧引擎实际输出核对；
- 这些基准在接入后必须继续通过，不能用分析器输出自我生成期望值。

- [ ] **Step 2: 写失败测试**

在 `tests/test_runengine.cpp` 增加：
- 用测试模块构建 [A,B,C] + A→B，断言 `executionOrderForTest() == {"A","C","B"}`；
- 控制流/循环/并行现有用例继续通过；
- 新增 `executionOrderForTest()` / `controlEdgesForTest()` / `loopMetadataForTest()`，与 Step 1 基准逐项比较；
- 额外断言分析器 `dataOrder` 与基准一致，但基准本身不来自分析器。

- [ ] **Step 3: 实现**

`RunEngine.h` 增加测试可见访问器：

```cpp
DEEPLUX_TEST_VISIBILITY : QStringList executionOrderForTest() const;
DEEPLUX_TEST_VISIBILITY : QList<ModuleConnection> controlEdgesForTest() const;
DEEPLUX_TEST_VISIBILITY : QVariantMap loopMetadataForTest() const; // back/reentrant/regions
```

`buildExecutionOrder`：
- 保留 `project->connections().isEmpty()` 早退：此时 `m_executionOrder` 仍为空，由 `getNextModule` 回落模块顺序，行为不变；差分测试只覆盖非空连接；
- 从已加载的 `ModuleBase*` 构建 `FlowGraphCatalog`：`instanceId=runtimeModuleName(module)`、`flowType=flowControlType()`、`inputPorts/outputPorts`；
- `moduleIds` 的 `runtimeModuleName(module)` 必须与 `ModuleConnection` 的实例 ID 同一命名空间；若不成立，先建立映射再调用分析器，不得混用显示名；
- 用 `FlowGraphAnalyzer::normalizeConnections(catalog, project->connections(), &error)` 归一化边类型，删除 RunEngine 内重复的推断逻辑；
- 端口存在性/类型兼容校验可保留在引擎（需要运行期 ModuleBase），但判定语义必须与 `normalizeConnections` 共用 `PortSpec.control` / 隐式 `next`/`control` 规则；
- 调用 `FlowGraphAnalyzer::analyze(catalog, normalizedConnections, moduleIds)`；
- `m_executionOrder = plan.dataOrder`；`m_controlEdges = plan.controlEdges`；
- loop region/reentrant/back edge 从 plan 复制；
- 旧 If/Loop 静态序列查找代码不变。

- [ ] **Step 4: 运行**

```bash
cmake --build build -j4 --target test_runengine test_flowgraphanalyzer
ctest --test-dir build -R "test_runengine|test_flowgraphanalyzer" --output-on-failure
```

- [ ] **Step 5: 提交 B1**

```bash
clang-format -i src/core/engine/FlowGraphAnalyzer.h src/core/engine/FlowGraphAnalyzer.cpp \
  src/core/engine/RunEngine.h src/core/engine/RunEngine.cpp tests/test_flowgraphanalyzer.cpp tests/test_runengine.cpp
git add src/core/engine/FlowGraphAnalyzer.h src/core/engine/FlowGraphAnalyzer.cpp \
  src/core/engine/RunEngine.h src/core/engine/RunEngine.cpp \
  tests/test_flowgraphanalyzer.cpp tests/test_runengine.cpp \
  src/core/CMakeLists.txt tests/CMakeLists.txt
git commit -m "feat(flow): add canonical execution plan analyzer"
```

**失败回退：** 未提交前按“执行纪律”只反向应用本批差异并删除本批新增文件，禁止整文件 restore；已提交用 `git revert --no-edit <B1>`。

**验收命令：**

```bash
cmake --build build -j4
ctest --test-dir build -R "test_flowgraphanalyzer|test_runengine" --output-on-failure
git diff --check
```

---

# B2：Project 状态、事务与画布布局

**修改范围**
- `src/core/model/Project.h/.cpp`：`layoutInitialized`、`sessionToken`、`structureFingerprint`、`setModulePosition`、`reorderModules`、`applyStructureTransaction`、`structureChanged`。
- 新增 `src/ui/controllers/FlowLayoutCoordinator.h/.cpp`。
- `src/ui/widgets/FlowCanvas.h/.cpp`：`applyExecutionLayout`、位置写回。
- `src/ui/views/MainWindow.h/.cpp`：创建协调器、加载规则。
- 新增/修改 `tests/test_project.cpp`、`tests/test_flowcanvas.cpp`、`tests/test_flowlayoutcoordinator.cpp`。

**独立提交：** `feat(ui): lay out flows by execution plan`

### Task B2.1：Project 布局/结构 API

- [ ] **Step 1: 写失败测试**

`test_project.cpp`：
- `setModulePosition` 更新 pos、发 `modulePositionChanged`、不发 `moduleUpdated`；
- `reorderModules` 按给定顺序重排并发 `modulesReordered`；
- `layoutInitialized` 写入/读取 JSON，旧 JSON 缺省 false；
- `sessionToken` 新建/加载不同；
- `structureFingerprint` 对连接声明顺序敏感：交换 A→B/A→C 的声明顺序必须得到不同指纹。

- [ ] **Step 2: 实现**

`Project.h` 增加：

```cpp
// 定义在 Project.h（ModuleConnection 之后），避免 model 反向依赖 engine。
struct FlowGraphCandidate {
    QStringList orderedIds;
    QList<ModuleConnection> connections;
};

enum class StructureEditOrigin { Gui, Agent, System };
void setModulePosition(const QString& instanceId, int x, int y);
bool reorderModules(const QStringList& orderedIds);
bool applyStructureTransaction(const FlowGraphCandidate& candidate,
                               StructureEditOrigin origin, QString* error);
QString structureFingerprint() const;
QUuid sessionToken() const;
bool layoutInitialized() const;
void setLayoutInitialized(bool);
signals:
    void modulePositionChanged(const QString& instanceId, int x, int y);
    void modulesReordered();
    void structureChanged(StructureEditOrigin origin);
```

- `structureFingerprint` 按模块顺序 + 连接声明顺序（含序号和四元组）计算 SHA-1；不得排序连接。
- `applyStructureTransaction` 自身只做结构性前置校验：`orderedIds` 是完整排列、id 存在、候选连接端点存在且无重复边。图/端口/控制结构校验由调用方在提交前用 `FlowGraphAnalyzer::validateCandidate` 完成（B3.2），Project 不反向依赖 engine。
- 前置校验通过后一次性更新顺序与连接，最后 `touch()`、发信号；任一前置校验失败直接返回，不改任何状态。
- `Project::toJson/fromJson` 增加 `layoutInitialized`（可选，缺省 false）；`fromJson` 生成新的 `m_sessionToken`。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_project
ctest --test-dir build -R test_project --output-on-failure
```

### Task B2.2：事务失败零修改

- [ ] **Step 1: 写失败测试**

构造结构性非法候选（缺模块/重复 id/顺序非完整排列/重复边），断言：
- 返回 false 且 error 非空；
- `isModified()` 不变；
- 无 `structureChanged`/`moduleAdded`/`connectionAdded` 信号；
- 撤销栈深度不变（由 MainWindow 测试覆盖）。

> 端口不兼容、前向图成环、控制结构非法属于图/端口校验，由 `FlowGraphAnalyzer::validateCandidate` 在 B3.2 覆盖；它们同样必须在调用 `applyStructureTransaction` 之前失败。

- [ ] **Step 2: 实现**

- `applyStructureTransaction` 先做结构性前置校验，任一失败直接 return；
- 通过后构造新的模块顺序与连接列表，一次替换；`touch()` 与信号只在成功路径执行。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_project
ctest --test-dir build -R test_project --output-on-failure
```

### Task B2.3：FlowCanvas 布局与位置持久化

- [ ] **Step 1: 写失败测试**

`test_flowcanvas.cpp`：
- 构建 rank 0/1/2，调用 `applyExecutionLayout(Full)`，断言 Y 随 rank 递增、同 rank 同 Y、无重叠；
- 同 rank 多节点 lane 不同、X 不重叠；
- 拖动节点后 `Project::modulePositionChanged` 被发出，pos 写回；
- `Normalize` 保留合法 X；
- `layoutInitialized=true` 加载时位置原样恢复；false 时 Full。

- [ ] **Step 2: 实现**

`FlowCanvas`：

```cpp
enum class LayoutMode { Full, Normalize };
void applyExecutionLayout(const FlowOrderPlan& plan, LayoutMode mode);
signals:
    void nodePositionChanged(const QString& nodeId, const QPointF& pos);
```

- `FlowNodeItem::mouseReleaseEvent` 非连线拖动结束后发位置变化；
- `FlowCanvas` 写回 `Project::setModulePosition`；
- 布局期间 `setUpdatesEnabled(false)`，结束后恢复。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_flowcanvas
ctest --test-dir build -R test_flowcanvas --output-on-failure
```

### Task B2.4：FlowLayoutCoordinator

- [ ] **Step 1: 写失败测试**

新增 `tests/test_flowlayoutcoordinator.cpp`：
- 连续 3 次 `moduleAdded` + 2 次连接只触发一次布局：发送信号后等待事件队列进入空闲（`QTRY_COMPARE` 或 `QTRY_VERIFY`，不使用固定 sleep），再断言布局调用计数 == 1；
- 布局后画布节点 rank/Y 与 `displayOrder` 一致；
- 用户拖动后不立即重排；新增连接后 Full 重排；
- 抑制生效：pending 计时器存在时 `suppressAutoLayout(true)`，事件队列处理完后布局计数不增加，随后 Undo 恢复的位置未被覆盖；
- 工程切换：两个 `layoutInitialized=true` 且坐标有效的工程互相切换，切换前取消 pending，事件队列处理完毕后坐标原样保留（不执行 Full/Normalize）；仅新工程未初始化或位置非法时才 Full；
- 测试注入固定 `catalogProvider`（直接构造 `FlowGraphModule`，不加载插件）；provider 返回缺失模块时保留旧位置、记录错误、不崩溃。

> 流程树排序依赖 `ProcessTreeController::applyExecutionOrder`（B3.1 才引入），本批不调用，避免 B2 依赖 B3。

- [ ] **Step 2: 实现**

`FlowLayoutCoordinator`：
- 构造注入 `Project*`、`FlowCanvas*` 和 `std::function<FlowGraphCatalog(const Project&)> catalogProvider`；构造时 provider 不得为空；
- `MainWindow` 提供的 provider 从自己持有的 `m_flowModules`（运行期 ModuleBase）按 `ModuleInstance.id` 构建 catalog，禁止从流程树顺序或显示名推断；
- 连接 Project 信号，统一走一个成员 `QTimer`（single-shot），用 `m_layoutPending` 标志合并；每次结构信号 `stop()` + `start(30)`，同一事件循环内只触发一次 `runLayout()`；
- `runLayout()` 开头 `m_layoutPending=false` 并取 timer 当前代次；执行期间若发生抑制/工程切换，丢弃本次结果；
- 调用 `FlowGraphAnalyzer::analyze`、`applyExecutionLayout`、`setModulePosition`；
- `suppressAutoLayout(bool)`：置位时取消并清空 pending 计时器，解除后不自动补跑（由下一次显式布局或结构变更触发）；
- 工程切换：取消 pending、清空缓存计划；`layoutInitialized == true` 且位置有效时**原样保留保存坐标，不执行 Full/Normalize**；仅 `false` 或位置非法时执行 Full 并置 true（与设计 6.3 加载规则一致）；
- `currentPlan()` 供拖动/测试使用。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_flowlayoutcoordinator test_flowcanvas test_mainwindow
ctest --test-dir build -R "test_flowlayoutcoordinator|test_flowcanvas|test_mainwindow" --output-on-failure
```

- [ ] **Step 4: 提交 B2**

```bash
clang-format -i src/core/model/Project.h src/core/model/Project.cpp \
  src/ui/controllers/FlowLayoutCoordinator.h src/ui/controllers/FlowLayoutCoordinator.cpp \
  src/ui/widgets/FlowCanvas.h src/ui/widgets/FlowCanvas.cpp \
  src/ui/views/MainWindow.h src/ui/views/MainWindow.cpp \
  tests/test_project.cpp tests/test_flowcanvas.cpp tests/test_flowlayoutcoordinator.cpp
git add src/core/model/Project.h src/core/model/Project.cpp \
  src/ui/controllers/FlowLayoutCoordinator.h src/ui/controllers/FlowLayoutCoordinator.cpp \
  src/ui/widgets/FlowCanvas.h src/ui/widgets/FlowCanvas.cpp \
  src/ui/views/MainWindow.h src/ui/views/MainWindow.cpp \
  tests/test_project.cpp tests/test_flowcanvas.cpp tests/test_flowlayoutcoordinator.cpp \
  src/ui/CMakeLists.txt tests/CMakeLists.txt
git commit -m "feat(ui): lay out flows by execution plan"
```

**失败回退：** 未提交前按“执行纪律”只反向应用本批差异并删除本批新增文件；已提交 `git revert --no-edit <B2>`。

**验收命令：**

```bash
cmake --build build -j4
ctest --test-dir build -R "test_project|test_flowcanvas|test_flowlayoutcoordinator|test_mainwindow" --output-on-failure
git diff --check
```

---

# B3：流程树排序、拖动与安全撤销

**修改范围**
- `src/core/engine/FlowGraphAnalyzer.h/.cpp`：新增 `validateCandidate`、线性链候选构造支持。
- `src/ui/controllers/ProcessTreeController.h/.cpp`：`applyExecutionOrder`。
- `src/ui/controllers/FlowLayoutCoordinator.h/.cpp`：流程树接线（B2.4 推迟的 `setProcessTreeController`）。
- `src/ui/views/MainWindow.h/.cpp`：拖动判定、`ReorderLinearChainCommand`、撤销失效、引擎同步顺序解耦。
- `src/core/agent/AgentActor.cpp`：结构命令设置 `StructureEditOrigin::Agent` 作用域。
- 新增 `tests/test_processtreeorder.cpp`；修改 `tests/test_flowgraphanalyzer.cpp`、`tests/test_flowlayoutcoordinator.cpp`、`tests/test_mainwindow.cpp`、`tests/test_agentactor.cpp`。

**独立提交：** `feat(ui): reorder linear chains from the process tree`

### Task B3.1：流程树排序

- [ ] **Step 1: 写失败测试**

`tests/test_processtreeorder.cpp`：构建 3 个模块、调用 `applyExecutionOrder({"B","A","C"})`，断言 top-level 顺序、选中项保持、未知 id 追加末尾。

- [ ] **Step 2: 实现**

`ProcessTreeController::applyExecutionOrder` 用 `takeTopLevelItem`/`insertTopLevelItem` 重排；保存/恢复 current item 与滚动位置。

给 `FlowLayoutCoordinator` 增加 `setProcessTreeController(ProcessTreeController*)`，布局成功后调用 `applyExecutionOrder(plan.displayOrder)`；在 `test_flowlayoutcoordinator.cpp` 补断言：布局后流程树顺序 = `displayOrder`。这是 B2.4 被推迟的流程树接线。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_processtreeorder test_flowlayoutcoordinator
ctest --test-dir build -R "test_processtreeorder|test_flowlayoutcoordinator" --output-on-failure
```

### Task B3.1b：引擎同步顺序与显示顺序解耦

`syncModulesToRunEngine()`（`src/ui/views/MainWindow.cpp:6378`）目前按流程树 top-level 顺序 `engine.addModule()`。B3.1 把树改成 `displayOrder` 后，这会改变引擎的 `moduleIds` 初始 ready 顺序，进而改变 FIFO 的 `dataOrder`。B3.1 与 B3.1b 必须在同一提交内完成，不得先提交树重排再补同步修复。

- [ ] **Step 1: 写集成测试（`tests/test_mainwindow.cpp`）**

- 构造合法控制反例：Project 顺序 [A,B,C]，数据边 `A.image→B.image`，控制边 `C.next→A.control`；
- 用真实 `FlowGraphAnalyzer` 生成计划，断言 `dataOrder == [A,C,B]`、`displayOrder == [C,A,B]`；不得手工伪造展示顺序；
- 调用 `applyExecutionOrder(displayPlan.displayOrder)` 后触发 `syncModulesToRunEngine()`；
- 断言：流程树顺序 == `displayOrder`；`RunEngine::executionOrderForTest()` == `dataOrder`；
- 再执行一次 GUI 拖拽换序，断言引擎顺序仍只由 Project 模块顺序与连接决定，不随树顺序变化。

- [ ] **Step 2: 实现**

- 引擎同步改为遍历 `Project::modules()`（即分析器的 `moduleOrder` / 规范顺序）并 `engine.addModule()`；
- 流程树只用于实例映射：先构建 `QHash<QString, QTreeWidgetItem*>`，再对每个 Project 模块调用 `setInstanceItem()`；不按树顺序添加引擎模块；
- 保持 `enabled/breakpoint` 同步与 `m_modulesNeedSync` 早退逻辑不变；
- 断言 `m_flowModules` 缺失实例时跳过并记录，不得回退到树顺序。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_mainwindow
ctest --test-dir build -R test_mainwindow --output-on-failure
```

### Task B3.2：候选图与线性链判定

- [ ] **Step 1: 写失败测试**

在 `tests/test_flowgraphanalyzer.cpp` 增加：
- 无连接顺序列表：任意重排候选合法；
- 有连接简单链：同一端口模式重连候选合法；
- 多端口模式/分支/汇合：候选拒绝；
- 非法候选：返回 error 且不修改输入 Project。

- [ ] **Step 2: 实现**

```cpp
// 本批在 FlowGraphAnalyzer 类内新增 validateCandidate；FlowGraphCandidate 由 B2.1 定义。
// B1 不声明该接口，避免 B1 依赖 B2。
static bool buildReorderedCandidate(const Project& project,
                                    const QStringList& orderedIds,
                                    FlowGraphCandidate* candidate,
                                    QString* error);
static bool validateCandidate(const FlowGraphCatalog& catalog,
                              const FlowGraphCandidate& candidate,
                              FlowOrderPlan* plan, QString* error);
```

`catalog` 由与 B1.4/B3.1b 相同的来源构建（MainWindow 从 `m_flowModules`；Agent 从 `PluginManager::createModule()` 缓存），`validateCandidate` 内依次校验：模块存在、完整排列、端口存在/类型兼容、边类型归一化、重复边、前向图无环、控制结构可解析、线性链端口模式无歧义。校验只读，失败时不修改 Project。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_flowgraphanalyzer
ctest --test-dir build -R test_flowgraphanalyzer --output-on-failure
```

### Task B3.3：ReorderLinearChainCommand 与跨栈失效

- [ ] **Step 1: 写失败测试**

- C1/C2 连续两次重排：两次 Undo 回初始，两次 Redo 回 C2；
- 仅交换两条连接声明顺序：结构指纹变化；
- GUI 重排后 Agent 新增节点/连接，再 GUI Undo：命令 obsolete，Agent 编辑保留；
- 反向交错同样安全。

- [ ] **Step 2: 实现**

`ReorderLinearChainCommand`：
- 保存 `projectSessionToken`、`beforeFingerprint`、`afterFingerprint`、旧/新顺序/连接/位置、origin=Gui；
- **首次提交只发生在 `redo()` 内**：`QUndoStack::push()` 会立即调用一次 `redo()`，不得在 push 前调用 `applyStructureTransaction`；
- `redo()` 校验 session 且当前指纹 == `beforeFingerprint` 后，调用一次 `Project::applyStructureTransaction(afterCandidate, Gui, &error)`；失败时不修改工程、发错误信号，并 `setObsolete(true)`；
- `undo()` 校验 session 且当前指纹 == `afterFingerprint` 后，用 before 快照恢复顺序/连接/位置；
- 不匹配时只 `setObsolete(true)`，不修改工程；
- 命令应用期间 `suppressAutoLayout(true)`，结束后恢复；布局由命令内部的显式刷新完成，不触发自动重排；
- MainWindow 连接 `Project::structureChanged(origin)`：origin != Gui 时遍历 `m_paramUndoStack`，对指纹不匹配的 Reorder 命令 `setObsolete(true)`；
- Agent 结构命令用 RAII scope 设置 `StructureEditOrigin::Agent`，Agent 栈对 origin != Agent 做对称失效。

测试补充：一次拖动只执行一次 `applyStructureTransaction`（用 QSignalSpy 计 `structureChanged` 次数 == 1）、撤销栈只增加一条有效记录；随后一次 Undo 恢复拖拽前顺序/连接/位置，一次 Redo 回到拖拽后；交叉外部编辑后命令 obsolete 且不覆盖外部改动。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_mainwindow test_agentactor
ctest --test-dir build -R "test_mainwindow|test_agentactor" --output-on-failure
```

### Task B3.4：流程树拖动分发

- [ ] **Step 1: 写失败测试**

在 `test_mainwindow.cpp` 覆盖：
- 同层独立节点换序成功；
- 控制分支同层换序被拒并复位；
- 无连接顺序列表跨层拖动成功；
- 已连接简单链跨层拖动成功，顺序/连接/位置正确；
- 分支/汇合图跨层拖动被拒，工程数据/modified/信号/撤销栈不变；
- 合法拖动只产生一次 `structureChanged`、撤销栈只增加一条记录；Undo 恢复原顺序/连接/位置，Redo 回到拖拽后；
- 若模拟提交失败（注入候选失效），命令 obsolete，Project 与撤销栈均无残留。

- [ ] **Step 2: 实现**

MainWindow 事件过滤器在 drop 时：
1. 取 `FlowLayoutCoordinator::currentPlan()` 与 `Project::structureFingerprint()`、模块顺序/连接/位置快照；
2. 按 7.2 规则构造候选，调用 `FlowGraphAnalyzer::validateCandidate(catalog, candidate, &plan, &error)`；此阶段只读，不修改 Project；
3. 校验失败 → 树/画布复位并提示，不入撤销栈；
4. 校验成功 → 创建 `ReorderLinearChainCommand`（保存 before/after）并 `m_paramUndoStack->push(cmd)`；首次 `redo()` 是唯一一次事务提交；
5. 若 `redo()` 提交失败 → 命令 `setObsolete(true)`、树/画布复位并提示；断言本路径没有额外事务。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_mainwindow
ctest --test-dir build -R test_mainwindow --output-on-failure
```

- [ ] **Step 4: 提交 B3**

```bash
clang-format -i src/core/engine/FlowGraphAnalyzer.h src/core/engine/FlowGraphAnalyzer.cpp \
  src/ui/controllers/ProcessTreeController.h src/ui/controllers/ProcessTreeController.cpp \
  src/ui/controllers/FlowLayoutCoordinator.h src/ui/controllers/FlowLayoutCoordinator.cpp \
  src/ui/views/MainWindow.h src/ui/views/MainWindow.cpp src/core/agent/AgentActor.cpp \
  tests/test_flowgraphanalyzer.cpp tests/test_flowlayoutcoordinator.cpp \
  tests/test_processtreeorder.cpp tests/test_mainwindow.cpp tests/test_agentactor.cpp
git add src/core/engine/FlowGraphAnalyzer.h src/core/engine/FlowGraphAnalyzer.cpp \
  src/ui/controllers/ProcessTreeController.h src/ui/controllers/ProcessTreeController.cpp \
  src/ui/controllers/FlowLayoutCoordinator.h src/ui/controllers/FlowLayoutCoordinator.cpp \
  src/ui/views/MainWindow.h src/ui/views/MainWindow.cpp src/core/agent/AgentActor.cpp \
  tests/test_flowgraphanalyzer.cpp tests/test_flowlayoutcoordinator.cpp \
  tests/test_processtreeorder.cpp tests/test_mainwindow.cpp tests/test_agentactor.cpp \
  tests/CMakeLists.txt
git commit -m "feat(ui): reorder linear chains from the process tree"
git status --short                 # 必须为空
git show --stat --oneline HEAD     # 清单必须与上方一致，包含 FlowGraphAnalyzer 与 test_flowgraphanalyzer
```

**失败回退：** 未提交前按“执行纪律”只反向应用本批差异并删除本批新增文件；已提交 `git revert --no-edit <B3>`。

**验收命令：**

```bash
cmake --build build -j4
ctest --test-dir build -R "test_flowgraphanalyzer|test_flowlayoutcoordinator|test_processtreeorder|test_mainwindow|test_agentactor" --output-on-failure
git diff --check
git status --short                                  # 必须为空
git show --stat --oneline HEAD                      # 必须包含 FlowGraphAnalyzer 与 test_flowgraphanalyzer
git diff-tree --no-commit-id --name-only -r HEAD    # 与 B3 修改范围逐项核对
```

---

# B4：Agent 集成与顺序字段

**修改范围**
- `src/core/agent/AgentActor.cpp`：`get_flow_state` 增加 `executionRank/displayIndex`；结构命令 origin 已由 B3 接入。
- 新增/修改 `tests/test_agentactor.cpp`、`tests/test_agentclosedloop.cpp`。
- 布局协调器无需额外逻辑：Agent 结构信号已触发。

**独立提交：** `feat(agent): expose and maintain execution order`

- [ ] **Step 1: 写失败测试**

- 脚本化 Agent 运行 `create_project → add_module(A) → add_module(B) → connect A→B`；
- 断言 `get_flow_state` 每个模块含 `executionRank`/`displayIndex`；
- 断言布局协调器最终画布/流程树顺序 = plan.displayOrder；
- Agent 连续添加 5 个模块只触发有限次数布局（合并生效）；
- Agent 暂停/撤销后布局仍与计划一致。

- [ ] **Step 2: 实现**

`getFlowState`：
- 按 Project 模块顺序构建 `FlowGraphCatalog`：对每个 `ModuleInstance.moduleId` 用 `PluginManager::createModule()` 取得 `flowControlType()` 与 `inputPorts()/outputPorts()`；同一调用内按 moduleId 缓存实例，函数结束全部销毁（与 `getModuleParamsSchema` 的既有模式一致）；
- 无法解析的 moduleId 记录结构化错误并跳过该模块，不猜测控制类型；
- 用 `FlowGraphAnalyzer::normalizeConnections` + `analyze`（Project 顺序）生成计划；
- 把 `executionRank`/`lane`/`displayIndex` 写入模块 JSON，字段只增不改；
- 布局本身由 Project 结构信号驱动 `FlowLayoutCoordinator`，Agent 不直接改画布。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_agentactor test_agentclosedloop test_flowlayoutcoordinator
ctest --test-dir build -R "test_agentactor|test_agentclosedloop|test_flowlayoutcoordinator" --output-on-failure
```

- [ ] **Step 4: 提交 B4**

```bash
clang-format -i src/core/agent/AgentActor.cpp tests/test_agentactor.cpp tests/test_agentclosedloop.cpp
git add src/core/agent/AgentActor.cpp tests/test_agentactor.cpp tests/test_agentclosedloop.cpp
git commit -m "feat(agent): expose and maintain execution order"
```

**失败回退：** 未提交前按“执行纪律”只反向应用本批差异并删除本批新增文件；已提交 `git revert --no-edit <B4>`。

**验收命令：**

```bash
cmake --build build -j4
ctest --test-dir build -R "test_agentactor|test_agentclosedloop|test_flowlayoutcoordinator" --output-on-failure
git diff --check
```

---

# B5：控制流视觉、截图门禁、文档与全量回归

**修改范围**
- `src/ui/widgets/FlowCanvas.cpp/.h`：控制分支标签、回边标记、区域底色/边框。
- `tests/ui_capture_mainwindow.cpp`、`tests/test_mainwindow.cpp`：截图/顺序断言。
- `docs/architecture.md`、`docs/plugins.md`、新增 `docs/reports/execution-order-layout-acceptance.md`。

**独立提交：** `docs: document execution-order layout`

### Task B5.1：控制流视觉

- [ ] **Step 1: 写失败测试**

- If 的 true/false 节点显示分支标签；
- Loop/While 回边有循环标记；
- 分支 lane 不重叠；
- 截图前后差异门禁通过。

- [ ] **Step 2: 实现**

- `FlowNodeItem` 绘制 `branchLabel`；
- `FlowConnectionItem` 对 loop back edge 使用虚线/箭头/标签；
- 布局阶段绘制控制区域背景（可选，不影响命中测试）。

- [ ] **Step 3: 运行**

```bash
cmake --build build -j4 --target test_mainwindow ui_capture_mainwindow
ctest --test-dir build -R "test_mainwindow|ui_capture_mainwindow" --output-on-failure
```

### Task B5.2：文档与验收记录

- [ ] **Step 1: 更新文档**

- `docs/architecture.md`：`FlowGraphAnalyzer`、`FlowOrderPlan`、`FlowLayoutCoordinator`、`layoutInitialized`、`structureFingerprint`。
- `docs/plugins.md`：控制流层级、拖动/重连规则。
- 新增 `docs/reports/execution-order-layout-acceptance.md`：各批提交、实际测试命令/结果、未验证项（Windows、真实工程、超大图）。

- [ ] **Step 2: 全量隔离回归**

```bash
cmake --build build -j4
TEST_HOME=$(mktemp -d /tmp/deeplux-layout.XXXXXX)
env HOME="$TEST_HOME" bash scripts/sync-plugins.sh build
env -u DEEPLUX_APP_DATA_DIR HOME="$TEST_HOME" QT_QPA_PLATFORM=offscreen \
  ctest --test-dir build --output-on-failure -j4
git diff --check
git status --short
```

Expected：全量通过；实际通过数写入报告，不硬编码历史数字。

- [ ] **Step 3: 提交 B5**

```bash
git add src/ui/widgets/FlowCanvas.cpp src/ui/widgets/FlowCanvas.h \
  tests/test_mainwindow.cpp tests/ui_capture_mainwindow.cpp \
  docs/architecture.md docs/plugins.md docs/reports/execution-order-layout-acceptance.md
git commit -m "docs: document execution-order layout"
```

**失败回退：** 未提交前按“执行纪律”只反向应用本批差异并删除本批新增文件；已提交 `git revert --no-edit <B5>`。

---

## 最终验收清单

- [ ] 纯数据流程：`displayOrder == dataOrder`，且 `dataOrder` 与旧引擎 FIFO 逐项一致。
- [ ] 控制流程：`displayOrder` 是前向依赖图合法拓扑序，数据边先后一致，控制分支按 lane 分组；不声称等于动态轨迹。
- [ ] 画布 rank/Y 与流程树 `displayOrder` 一致；同层节点不重叠。
- [ ] 自由拖动位置可保存；`layoutInitialized` 已保存布局原样恢复；结构变更/显式整理才重排。
- [ ] 无连接顺序列表与已连接线性链拖动均正确；失败零修改；一次拖动只有一次事务、一条撤销记录，首次 `redo()` 是唯一提交。
- [ ] 流程树显示顺序重排后，引擎 `dataOrder` 仍只由 Project 模块顺序 + 连接声明顺序决定（`displayOrder != dataOrder` 集成用例通过）。
- [ ] 连续两次重排可两次 Undo/Redo；连接声明顺序变化会改变指纹；GUI/Agent 交错撤销不覆盖后续编辑。
- [ ] 引擎、UI 协调器、Agent 与 `validateCandidate` 使用同一 `FlowGraphCatalog` 契约（端口来源一致），不在调用方重复推断边类型。
- [ ] 兼容性基线来自冻结的旧算法与基准夹具，不是分析器自比较。
- [ ] 布局合并使用单一计时器；抑制/工程切换会取消 pending；测试等待事件空闲后断言计数与 Undo 后位置。
- [ ] Agent 构建后自动布局；`get_flow_state` 提供 rank/displayIndex。
- [ ] 现有控制流/循环/并行/断点/后台执行测试全绿；全量 CTest、截图门禁、`git diff --check` 通过。
- [ ] Windows/真实工程/超大图未验证项单独记录，不写成通过。

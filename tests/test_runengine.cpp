#include <core/engine/EngineTestSupport.h>
#define DEEPLUX_BUILD_TESTS 1
#include <QElapsedTimer>
#include <QMutex>
#include <QSemaphore>
#include <QSet>
#include <QSignalSpy>
#include <QThread>
#include <QtTest/QtTest>
#include <atomic>
#include <core/base/ModuleBase.h>
#include <core/common/CancellationToken.h>
#include <core/common/Logger.h>
#include <core/display/DisplayData.h>
#include <core/display/IDisplayPort.h>
#include <core/engine/RunEngine.h>
#include <core/manager/GlobalVarManager.h>
#include <core/model/Project.h>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

using namespace DeepLux;

struct ClearEngineModulesOnExit {
    RunEngine& engine;
    ~ClearEngineModulesOnExit() {
        engine.clearModules();
    }
};

// Test module implementation
class TestExecutionModule : public ModuleBase {
    Q_OBJECT

public:
    explicit TestExecutionModule(const QString& name, QObject* parent = nullptr) : ModuleBase(parent) {
        m_moduleId = "com.deeplux.test." + name;
        m_name = name;
        m_category = "test";
        m_author = "Test Author";
        m_description = "A test module for RunEngine";
    }

    bool executeCalled = false;
    int executeCount = 0;
    bool executeResult = true;
    QString errorText;
    QString secondErrorText;
    QStringList* executionLog = nullptr;
    QString outputTag;
    QString receivedTag;
    QString controlResultKey;
    bool controlResult = true;
    ControlFlowType controlType = ControlFlowType::Sequential;

    ControlFlowType flowControlType() const override {
        return controlType;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        executeCalled = true;
        ++executeCount;
        if (executionLog) {
            executionLog->append(instanceName().isEmpty() ? name() : instanceName());
        }
        receivedTag = input.data(QStringLiteral("tag")).toString();
        if (outputTag.isEmpty()) {
            output = input;
        } else {
            QImage image(8, 8, QImage::Format_RGB32);
            image.fill(Qt::white);
            output = ImageData(image);
            output.setData("tag", outputTag);
        }
        if (!controlResultKey.isEmpty()) {
            output.setData(controlResultKey, controlResult);
        }
        if (!executeResult && !errorText.isEmpty()) {
            emit errorOccurred(errorText);
        }
        if (!executeResult && !secondErrorText.isEmpty()) {
            emit errorOccurred(secondErrorText);
        }
        return executeResult;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class ParallelDispatchCounterModule : public ModuleBase {
    Q_OBJECT

public:
    ParallelDispatchCounterModule(const QString& name, std::atomic<int>& calls) : m_calls(calls) {
        m_moduleId = QStringLiteral("com.deeplux.test.parallel-counter.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        setThreadSafe(true);
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        m_calls.fetch_add(1, std::memory_order_relaxed);
        output = input;
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    std::atomic<int>& m_calls;
};

class BlockingParallelModule : public ModuleBase {
    Q_OBJECT
public:
    BlockingParallelModule(std::atomic<int>& calls, QSemaphore& entered, QSemaphore& release,
                           bool clearRunningStateWhileBlocked = false)
        : m_calls(calls), m_entered(entered), m_release(release),
          m_clearRunningStateWhileBlocked(clearRunningStateWhileBlocked) {
        m_moduleId = QStringLiteral("com.deeplux.test.parallel-blocking");
        m_name = QStringLiteral("parallel-blocking");
        m_category = QStringLiteral("test");
        setThreadSafe(true);
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        m_calls.fetch_add(1, std::memory_order_relaxed);
        if (m_clearRunningStateWhileBlocked) {
            m_state = ModuleState::Idle;
            m_stateClearedWhileRunning.store(true, std::memory_order_release);
        }
        m_entered.release();
        m_release.acquire();
        output = input;
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }

public:
    bool stateClearedWhileRunning() const {
        return m_stateClearedWhileRunning.load(std::memory_order_acquire);
    }

private:
    std::atomic<int>& m_calls;
    QSemaphore& m_entered;
    QSemaphore& m_release;
    bool m_clearRunningStateWhileBlocked = false;
    std::atomic<bool> m_stateClearedWhileRunning{false};
};

class ParallelFailureGateModule : public ModuleBase {
public:
    explicit ParallelFailureGateModule(QSemaphore& peerEntered, std::atomic<bool>& waitedForPeer)
        : m_peerEntered(peerEntered), m_waitedForPeer(waitedForPeer) {
        m_moduleId = QStringLiteral("com.deeplux.test.parallel-failure-gate");
        m_name = QStringLiteral("fail");
        m_category = QStringLiteral("test");
        setThreadSafe(true);
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        m_waitedForPeer.store(m_peerEntered.tryAcquire(1, 2000), std::memory_order_release);
        output = input;
        return false;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    QSemaphore& m_peerEntered;
    std::atomic<bool>& m_waitedForPeer;
};

class CancellationAwareParallelModule : public ModuleBase {
public:
    explicit CancellationAwareParallelModule(QSemaphore& entered, std::atomic<bool>& started,
                                             std::atomic<bool>& cancelled)
        : m_entered(entered), m_started(started), m_cancelled(cancelled) {
        m_moduleId = QStringLiteral("com.deeplux.test.parallel-cancellation-probe");
        m_name = QStringLiteral("slow");
        m_category = QStringLiteral("test");
        setThreadSafe(true);
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        m_started.store(true, std::memory_order_release);
        m_entered.release();
        QElapsedTimer elapsed;
        elapsed.start();
        while (!elapsed.hasExpired(2000)) {
            if (isCancellationRequested()) {
                m_cancelled.store(true, std::memory_order_release);
                return false;
            }
            QThread::msleep(1);
        }
        output = input;
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    QSemaphore& m_entered;
    std::atomic<bool>& m_started;
    std::atomic<bool>& m_cancelled;
};

class StopAwareModule : public ModuleBase {
    Q_OBJECT

public:
    StopAwareModule() {
        m_moduleId = "com.deeplux.test.stopaware";
        m_name = "StopAware";
        m_category = "test";
    }

    bool hadCancellationToken = false;
    bool sawCancellation = false;

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        hadCancellationToken = cancellationToken() != nullptr;
        RunEngine::instance().stop();
        sawCancellation = isCancellationRequested();
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class TypedPortModule : public ModuleBase {
    Q_OBJECT
public:
    TypedPortModule(const QString& name, DataType type, bool source) : m_type(type), m_source(source) {
        m_moduleId = QStringLiteral("com.deeplux.test.typed.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
    }

    QList<PortSpec> inputPorts() const override {
        if (m_source)
            return {};
        PortSpec port;
        port.id = QStringLiteral("value");
        port.displayName = QStringLiteral("Value");
        port.type = m_type;
        port.required = true;
        return {port};
    }

    QList<PortSpec> outputPorts() const override {
        if (!m_source)
            return {};
        PortSpec port;
        port.id = QStringLiteral("value");
        port.displayName = QStringLiteral("Value");
        port.type = m_type;
        return {port};
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    DataType m_type;
    bool m_source;
};

// 带控制端口的模块，用于控制边契约测试
class ControlPortModule : public ModuleBase {
    Q_OBJECT
public:
    ControlPortModule(const QString& name, bool hasControlOut, bool hasControlIn)
        : m_hasControlOut(hasControlOut), m_hasControlIn(hasControlIn) {
        m_moduleId = QStringLiteral("com.deeplux.test.ctrl.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
    }
    QList<PortSpec> inputPorts() const override {
        QList<PortSpec> ports;
        PortSpec data;
        data.id = QStringLiteral("image");
        data.displayName = QStringLiteral("输入");
        data.type = DataType::Image2D;
        ports.append(data);
        if (m_hasControlIn) {
            PortSpec ctrl;
            ctrl.id = QStringLiteral("ctrl_in");
            ctrl.displayName = QStringLiteral("控制输入");
            ctrl.type = DataType::Boolean;
            ctrl.control = true;
            ports.append(ctrl);
        }
        return ports;
    }
    QList<PortSpec> outputPorts() const override {
        QList<PortSpec> ports;
        PortSpec data;
        data.id = QStringLiteral("image");
        data.displayName = QStringLiteral("输出");
        data.type = DataType::Image2D;
        ports.append(data);
        if (m_hasControlOut) {
            PortSpec ctrl;
            ctrl.id = QStringLiteral("ctrl_out");
            ctrl.displayName = QStringLiteral("控制输出");
            ctrl.type = DataType::Boolean;
            ctrl.control = true;
            ports.append(ctrl);
        }
        return ports;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    bool m_hasControlOut;
    bool m_hasControlIn;
};

// 非对称端口模块：输入 point1(必需)，输出 image。禁用时无法旁路 image。
class RequiredInputModule : public ModuleBase {
    Q_OBJECT
public:
    RequiredInputModule(const QString& name) {
        m_moduleId = QStringLiteral("com.deeplux.test.req.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
    }
    QList<PortSpec> inputPorts() const override {
        PortSpec p;
        p.id = QStringLiteral("point1");
        p.displayName = QStringLiteral("点1");
        p.type = DataType::Point2D;
        p.required = true;
        return {p};
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec p;
        p.id = QStringLiteral("image");
        p.displayName = QStringLiteral("输出");
        p.type = DataType::Image2D;
        return {p};
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

// 可配置输入/输出端口模块，用于构造禁用旁路场景
class PortPairModule : public ModuleBase {
    Q_OBJECT
public:
    PortPairModule(const QString& name, const QString& inId, DataType inType, const QString& outId, DataType outType)
        : m_inId(inId), m_inType(inType), m_outId(outId), m_outType(outType) {
        m_moduleId = QStringLiteral("com.deeplux.test.pair.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
    }
    QList<PortSpec> inputPorts() const override {
        QList<PortSpec> r;
        if (!m_inId.isEmpty()) {
            PortSpec p;
            p.id = m_inId;
            p.displayName = m_inId;
            p.type = m_inType;
            p.required = true;
            r.append(p);
        }
        return r;
    }
    QList<PortSpec> outputPorts() const override {
        QList<PortSpec> r;
        if (!m_outId.isEmpty()) {
            PortSpec p;
            p.id = m_outId;
            p.displayName = m_outId;
            p.type = m_outType;
            r.append(p);
        }
        return r;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        output.setData(m_outId, 1.0);
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    QString m_inId;
    DataType m_inType;
    QString m_outId;
    DataType m_outType;
};

// 并行测试模块：睡眠并记录并发度，证明真实并发
class ParallelSleepModule : public ModuleBase {
    Q_OBJECT
public:
    ParallelSleepModule(const QString& name, std::atomic<int>* running, std::atomic<int>* maxConc, int sleepMs)
        : m_running(running), m_maxConc(maxConc), m_sleepMs(sleepMs) {
        m_moduleId = "com.deeplux.test.parallel." + name;
        m_name = name;
        m_category = "test";
        setThreadSafe(true);
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        const int cur = ++(*m_running);
        int expected = m_maxConc->load();
        while (cur > expected && !m_maxConc->compare_exchange_weak(expected, cur)) {
        }
        QThread::msleep(m_sleepMs);
        --(*m_running);
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    std::atomic<int>* m_running;
    std::atomic<int>* m_maxConc;
    int m_sleepMs;
};

// 阶段 6：记录每个并行任务收到的 ExecutionContext.runId，
// 验证同一次运行的所有任务看到同一固化 runId。
class RunIdRecordingModule : public ModuleBase, public IDisplayPort {
    Q_OBJECT
public:
    RunIdRecordingModule(const QString& name, QMutex* mutex, QStringList* sink, QList<qint64>* frameSink = nullptr)
        : m_mutex(mutex), m_sink(sink), m_frameSink(frameSink) {
        m_moduleId = "com.deeplux.test.runid." + name;
        m_name = name;
        m_category = "test";
        setThreadSafe(true);
    }

    ExecutionResult execute(const PortValueMap& inputs, PortValueMap& outputs, ExecutionContext& context) override {
        {
            QMutexLocker locker(m_mutex);
            m_sink->append(context.runId);
            if (m_frameSink)
                m_frameSink->append(context.frameId);
        }
        m_mark = context.runId; // 供 process 写入输出作为本轮唯一标记
        QThread::msleep(10);    // 增大并行重叠窗口
        return ModuleBase::execute(inputs, outputs, context);
    }

    // 是否让 process() 产出真实图像。
    //
    // T2.9（2026-11-11 复核 P2 整改）：上一版用例里 process 只是 output = input，
    // 而入口的输入没有任何图像，于是 ImageData::toQImage() 为空——
    // RunEngine::publishDisplayFrame() 在 frameImage.isNull() 处直接返回，
    // **本轮修改的赋值根本没有执行**。用例照样通过，也就没有保护到任何东西。
    // 打开此开关后 process 会生成一张真实小图，图像帧发布路径才能真正被覆盖。
    void enableSyntheticImage(bool enable) {
        m_emitSyntheticImage = enable;
    }

    bool hasDisplayOutput() const override {
        return m_displayData.isValid();
    }

    DisplayData getDisplayData() const override {
        return m_displayData;
    }

    QString preferredViewport() const override {
        return QStringLiteral("main");
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        if (m_emitSyntheticImage) {
            // 真实的小尺寸图像：不依赖输入，保证 publishDisplayFrame 能取到非空图像。
            QImage img(8, 8, QImage::Format_RGB32);
            img.fill(QColor(20, 40, 60));
            output = ImageData(img);
            m_displayData = DisplayData(output);
        } else {
            output = input;
        }
        output.setData(QStringLiteral("runmark"), m_mark);
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    QMutex* m_mutex;
    QStringList* m_sink;
    QList<qint64>* m_frameSink = nullptr;
    QString m_mark;
    bool m_emitSyntheticImage = false;
    DisplayData m_displayData;
};

// 阶6 五轮：确定性同步门模块——进入 process 时释放 entered 信号量，随后阻塞在
// release 信号量上（可被取消令牌打断），用于把"模块已进入执行"变成真实同步点。
class GateModule : public ModuleBase {
    Q_OBJECT
public:
    GateModule(const QString& name, QSemaphore* entered, QSemaphore* release, QStringList* log)
        : m_entered(entered), m_release(release), m_log(log) {
        m_moduleId = QStringLiteral("com.deeplux.test.gate.") + name;
        m_name = name;
        m_category = "test";
        setThreadSafe(true);
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        m_entered->release();
        // 阻塞直到测试放行；期间若取消令牌置位则提前返回（协作取消）。
        while (!m_release->tryAcquire(1, 10)) {
            auto* tok = cancellationToken();
            if (tok && tok->isCancelledFast()) {
                return true;
            }
        }
        if (m_log)
            m_log->append(m_name);
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    QSemaphore* m_entered;
    QSemaphore* m_release;
    QStringList* m_log;
};

// ========== B1：冻结旧 buildExecutionOrder 行为的差分基准 ==========
// 该基准逐行复刻接入 FlowGraphAnalyzer 之前的引擎排序/回边/重入逻辑，
// 作为兼容性门禁：分析器接入后这些期望值不得变化。测试夹具显式声明端口
// 与 edgeType，因此不依赖 normalizeConnections 的推断结果。
struct LegacyFlowPlan {
    bool valid = false;
    QString error;
    QStringList executionOrder;
    QList<ModuleConnection> controlEdges;
    QStringList loopBackEdges;
    QStringList reentrantModules;
    QMap<QString, QStringList> loopRegions;
};

struct LegacyFixture {
    QString name;
    QStringList moduleOrder;
    QMap<QString, ControlFlowType> flowTypes;
    QList<ModuleConnection> connections;
    QStringList expectedExecutionOrder;
    QStringList expectedControlEdges;
    QStringList expectedLoopBackEdges;
    QStringList expectedReentrantModules;
    QMap<QString, QStringList> expectedLoopRegions;
};

static QString legacyConnectionKey(const ModuleConnection& connection) {
    return connection.fromModuleId + QLatin1Char('\x1f') + connection.toModuleId + QLatin1Char('\x1f') +
           connection.fromPort + QLatin1Char('\x1f') + connection.toPort;
}

static ModuleConnection legacyEdge(const QString& from, const QString& to,
                                   const QString& fromPort = QStringLiteral("image"),
                                   const QString& toPort = QStringLiteral("image"),
                                   const QString& type = QStringLiteral("data")) {
    ModuleConnection connection;
    connection.fromModuleId = from;
    connection.toModuleId = to;
    connection.fromPort = fromPort;
    connection.toPort = toPort;
    connection.edgeType = type;
    return connection;
}

static LegacyFlowPlan legacyExecutionOrder(const QStringList& moduleOrder,
                                           const QMap<QString, ControlFlowType>& flowTypes,
                                           QList<ModuleConnection> connections) {
    LegacyFlowPlan plan;
    if (connections.isEmpty()) {
        plan.valid = true;
        return plan;
    }

    QStringList moduleIds = moduleOrder;
    QSet<QString> moduleIdSet;
    for (const QString& id : moduleIds)
        moduleIdSet.insert(id);

    QMap<QString, int> indegree;
    QSet<QString> uniqueEdges;
    for (const QString& id : moduleIds)
        indegree[id] = 0;
    QMap<QString, QStringList> adjacency;
    QList<ModuleConnection> normalized;

    for (ModuleConnection conn : connections) {
        if (!moduleIdSet.contains(conn.fromModuleId)) {
            plan.error = QStringLiteral("missing source");
            return plan;
        }
        if (!moduleIdSet.contains(conn.toModuleId)) {
            plan.error = QStringLiteral("missing target");
            return plan;
        }
        if (conn.edgeType == QLatin1String("pending")) {
            plan.error = QStringLiteral("pending");
            return plan;
        }
        if (conn.fromPort.isEmpty())
            conn.fromPort = QStringLiteral("image");
        if (conn.toPort.isEmpty())
            conn.toPort = QStringLiteral("image");
        if (conn.edgeType != QLatin1String("data") && conn.edgeType != QLatin1String("control")) {
            plan.error = QStringLiteral("unknown edge type");
            return plan;
        }
        const QString edgeKey = legacyConnectionKey(conn);
        if (uniqueEdges.contains(edgeKey)) {
            plan.error = QStringLiteral("duplicate connection");
            return plan;
        }
        uniqueEdges.insert(edgeKey);
        normalized.append(conn);
        if (conn.edgeType == QLatin1String("control")) {
            plan.controlEdges.append(conn);
            continue;
        }
        adjacency[conn.fromModuleId].append(conn.toModuleId);
        ++indegree[conn.toModuleId];
    }

    QStringList ready;
    for (const QString& id : moduleIds) {
        if (indegree.value(id) == 0)
            ready.append(id);
    }
    while (!ready.isEmpty()) {
        const QString current = ready.takeFirst();
        plan.executionOrder.append(current);
        for (const QString& downstream : adjacency.value(current)) {
            if (--indegree[downstream] == 0)
                ready.append(downstream);
        }
    }
    if (plan.executionOrder.size() != moduleIds.size()) {
        plan.executionOrder.clear();
        plan.error = QStringLiteral("data cycle");
        return plan;
    }

    struct CombinedEdge {
        QString target;
        bool control = false;
    };
    QMap<QString, QList<CombinedEdge>> combinedAdj;
    for (const ModuleConnection& connection : normalized) {
        combinedAdj[connection.fromModuleId].append(
            {connection.toModuleId, connection.edgeType == QLatin1String("control")});
    }

    const auto reachable = [&combinedAdj](QStringList pending, const QString& excludedLoopTarget) {
        QSet<QString> reached;
        while (!pending.isEmpty()) {
            const QString current = pending.takeFirst();
            if (reached.contains(current))
                continue;
            reached.insert(current);
            for (const CombinedEdge& edge : combinedAdj.value(current)) {
                if (edge.control && edge.target == excludedLoopTarget)
                    continue;
                pending.append(edge.target);
            }
        }
        return reached;
    };

    for (const ModuleConnection& candidate : plan.controlEdges) {
        const ControlFlowType targetType = flowTypes.value(candidate.toModuleId, ControlFlowType::Sequential);
        if (candidate.fromModuleId == candidate.toModuleId ||
            (targetType != ControlFlowType::Loop && targetType != ControlFlowType::While)) {
            continue;
        }
        QStringList bodyStarts;
        QStringList doneStarts;
        for (const ModuleConnection& edge : plan.controlEdges) {
            if (edge.fromModuleId != candidate.toModuleId)
                continue;
            if (edge.fromPort == QLatin1String("body"))
                bodyStarts.append(edge.toModuleId);
            else if (edge.fromPort == QLatin1String("done"))
                doneStarts.append(edge.toModuleId);
        }
        if (reachable(bodyStarts, candidate.toModuleId).contains(candidate.fromModuleId) &&
            !reachable(doneStarts, candidate.toModuleId).contains(candidate.fromModuleId)) {
            plan.loopBackEdges.append(legacyConnectionKey(candidate));
        }
    }
    plan.loopBackEdges.sort();

    QMap<QString, QStringList> reducedAdj;
    QMap<QString, QStringList> reducedReverse;
    QMap<QString, int> combinedIndegree;
    for (const QString& moduleId : moduleIds)
        combinedIndegree.insert(moduleId, 0);
    for (const ModuleConnection& connection : normalized) {
        if (plan.loopBackEdges.contains(legacyConnectionKey(connection)))
            continue;
        reducedAdj[connection.fromModuleId].append(connection.toModuleId);
        reducedReverse[connection.toModuleId].append(connection.fromModuleId);
        ++combinedIndegree[connection.toModuleId];
    }

    ready.clear();
    for (const QString& moduleId : moduleIds) {
        if (combinedIndegree.value(moduleId) == 0)
            ready.append(moduleId);
    }
    int visitedCount = 0;
    while (!ready.isEmpty()) {
        const QString current = ready.takeFirst();
        ++visitedCount;
        for (const QString& downstream : reducedAdj.value(current)) {
            if (--combinedIndegree[downstream] == 0)
                ready.append(downstream);
        }
    }
    if (visitedCount != moduleIds.size()) {
        plan.error = QStringLiteral("unstructured cycle");
        return plan;
    }

    const auto reachableIn = [](const QMap<QString, QStringList>& graph, QStringList pending) {
        QSet<QString> reached;
        while (!pending.isEmpty()) {
            const QString current = pending.takeFirst();
            if (reached.contains(current))
                continue;
            reached.insert(current);
            pending.append(graph.value(current));
        }
        return reached;
    };
    QSet<QString> reentrant;
    QMap<QString, QSet<QString>> loopRegions;
    for (const ModuleConnection& backEdge : plan.controlEdges) {
        if (!plan.loopBackEdges.contains(legacyConnectionKey(backEdge)))
            continue;
        QStringList bodyStarts;
        for (const ModuleConnection& edge : plan.controlEdges) {
            if (edge.fromModuleId == backEdge.toModuleId && edge.fromPort == QLatin1String("body"))
                bodyStarts.append(edge.toModuleId);
        }
        const QSet<QString> bodyReach = reachableIn(reducedAdj, bodyStarts);
        const QSet<QString> reachesBackSource = reachableIn(reducedReverse, {backEdge.fromModuleId});
        reentrant.insert(backEdge.toModuleId);
        for (const QString& moduleId : bodyReach) {
            if (reachesBackSource.contains(moduleId)) {
                reentrant.insert(moduleId);
                loopRegions[backEdge.toModuleId].insert(moduleId);
            }
        }
    }
    plan.reentrantModules = reentrant.values();
    plan.reentrantModules.sort();
    for (auto it = loopRegions.constBegin(); it != loopRegions.constEnd(); ++it) {
        plan.loopRegions.insert(it.key(), it.value().values());
        plan.loopRegions[it.key()].sort();
    }
    plan.valid = true;
    return plan;
}

static QList<LegacyFixture> legacyFixtures() {
    QList<LegacyFixture> fixtures;

    {
        LegacyFixture f;
        f.name = QStringLiteral("pure data chain");
        f.moduleOrder = QStringList{QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")};
        for (const QString& id : f.moduleOrder)
            f.flowTypes.insert(id, ControlFlowType::Sequential);
        f.connections = {legacyEdge("A", "B"), legacyEdge("B", "C")};
        f.expectedExecutionOrder = QStringList{QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")};
        fixtures.append(f);
    }
    {
        LegacyFixture f;
        f.name = QStringLiteral("diamond");
        f.moduleOrder = QStringList{QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("D")};
        for (const QString& id : f.moduleOrder)
            f.flowTypes.insert(id, ControlFlowType::Sequential);
        f.connections = {legacyEdge("A", "B"), legacyEdge("A", "C"), legacyEdge("B", "D"), legacyEdge("C", "D")};
        f.expectedExecutionOrder =
            QStringList{QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("D")};
        fixtures.append(f);
    }
    {
        LegacyFixture f;
        f.name = QStringLiteral("if true/false");
        f.moduleOrder = QStringList{QStringLiteral("cond"), QStringLiteral("bodyTrue"), QStringLiteral("bodyFalse")};
        f.flowTypes.insert(QStringLiteral("cond"), ControlFlowType::Conditional);
        f.flowTypes.insert(QStringLiteral("bodyTrue"), ControlFlowType::Sequential);
        f.flowTypes.insert(QStringLiteral("bodyFalse"), ControlFlowType::Sequential);
        f.connections = {legacyEdge("cond", "bodyTrue"), legacyEdge("cond", "bodyFalse"),
                         legacyEdge("cond", "bodyTrue", "true", "control", "control"),
                         legacyEdge("cond", "bodyFalse", "false", "control", "control")};
        f.expectedExecutionOrder =
            QStringList{QStringLiteral("cond"), QStringLiteral("bodyTrue"), QStringLiteral("bodyFalse")};
        f.expectedControlEdges =
            QStringList{legacyConnectionKey(f.connections.at(2)), legacyConnectionKey(f.connections.at(3))};
        fixtures.append(f);
    }
    {
        LegacyFixture f;
        f.name = QStringLiteral("loop back edge");
        f.moduleOrder = QStringList{QStringLiteral("loop"), QStringLiteral("body"), QStringLiteral("after")};
        f.flowTypes.insert(QStringLiteral("loop"), ControlFlowType::Loop);
        f.flowTypes.insert(QStringLiteral("body"), ControlFlowType::Sequential);
        f.flowTypes.insert(QStringLiteral("after"), ControlFlowType::Sequential);
        f.connections = {legacyEdge("loop", "body"), legacyEdge("loop", "after"),
                         legacyEdge("loop", "body", "body", "control", "control"),
                         legacyEdge("body", "loop", "next", "control", "control"),
                         legacyEdge("loop", "after", "done", "control", "control")};
        f.expectedExecutionOrder = QStringList{QStringLiteral("loop"), QStringLiteral("body"), QStringLiteral("after")};
        f.expectedControlEdges =
            QStringList{legacyConnectionKey(f.connections.at(2)), legacyConnectionKey(f.connections.at(3)),
                        legacyConnectionKey(f.connections.at(4))};
        f.expectedLoopBackEdges = QStringList{legacyConnectionKey(f.connections.at(3))};
        f.expectedReentrantModules = QStringList{QStringLiteral("body"), QStringLiteral("loop")};
        f.expectedLoopRegions.insert(QStringLiteral("loop"), {QStringLiteral("body")});
        fixtures.append(f);
    }
    {
        LegacyFixture f;
        f.name = QStringLiteral("while back edge");
        f.moduleOrder = QStringList{QStringLiteral("while"), QStringLiteral("body"), QStringLiteral("after")};
        f.flowTypes.insert(QStringLiteral("while"), ControlFlowType::While);
        f.flowTypes.insert(QStringLiteral("body"), ControlFlowType::Sequential);
        f.flowTypes.insert(QStringLiteral("after"), ControlFlowType::Sequential);
        f.connections = {legacyEdge("while", "body"), legacyEdge("while", "after"),
                         legacyEdge("while", "body", "body", "control", "control"),
                         legacyEdge("body", "while", "next", "control", "control"),
                         legacyEdge("while", "after", "done", "control", "control")};
        f.expectedExecutionOrder =
            QStringList{QStringLiteral("while"), QStringLiteral("body"), QStringLiteral("after")};
        f.expectedControlEdges =
            QStringList{legacyConnectionKey(f.connections.at(2)), legacyConnectionKey(f.connections.at(3)),
                        legacyConnectionKey(f.connections.at(4))};
        f.expectedLoopBackEdges = QStringList{legacyConnectionKey(f.connections.at(3))};
        f.expectedReentrantModules = QStringList{QStringLiteral("body"), QStringLiteral("while")};
        f.expectedLoopRegions.insert(QStringLiteral("while"), {QStringLiteral("body")});
        fixtures.append(f);
    }
    {
        LegacyFixture f;
        f.name = QStringLiteral("parallel");
        f.moduleOrder = QStringList{QStringLiteral("fork"), QStringLiteral("left"), QStringLiteral("right")};
        f.flowTypes.insert(QStringLiteral("fork"), ControlFlowType::Parallel);
        f.flowTypes.insert(QStringLiteral("left"), ControlFlowType::Sequential);
        f.flowTypes.insert(QStringLiteral("right"), ControlFlowType::Sequential);
        f.connections = {legacyEdge("fork", "left", "branch", "control", "control"),
                         legacyEdge("fork", "right", "branch", "control", "control")};
        f.expectedExecutionOrder = QStringList{QStringLiteral("fork"), QStringLiteral("left"), QStringLiteral("right")};
        f.expectedControlEdges =
            QStringList{legacyConnectionKey(f.connections.at(0)), legacyConnectionKey(f.connections.at(1))};
        fixtures.append(f);
    }
    {
        LegacyFixture f;
        f.name = QStringLiteral("nested control");
        f.moduleOrder =
            QStringList{QStringLiteral("outer"),     QStringLiteral("outerTrue"),  QStringLiteral("inner"),
                        QStringLiteral("innerTrue"), QStringLiteral("innerFalse"), QStringLiteral("outerFalse")};
        f.flowTypes.insert(QStringLiteral("outer"), ControlFlowType::Conditional);
        f.flowTypes.insert(QStringLiteral("outerTrue"), ControlFlowType::Sequential);
        f.flowTypes.insert(QStringLiteral("inner"), ControlFlowType::Conditional);
        f.flowTypes.insert(QStringLiteral("innerTrue"), ControlFlowType::Sequential);
        f.flowTypes.insert(QStringLiteral("innerFalse"), ControlFlowType::Sequential);
        f.flowTypes.insert(QStringLiteral("outerFalse"), ControlFlowType::Sequential);
        f.connections = {legacyEdge("outer", "outerTrue", "true", "control", "control"),
                         legacyEdge("outer", "outerFalse", "false", "control", "control"),
                         legacyEdge("outerTrue", "inner", "next", "control", "control"),
                         legacyEdge("inner", "innerTrue", "true", "control", "control"),
                         legacyEdge("inner", "innerFalse", "false", "control", "control")};
        f.expectedExecutionOrder = f.moduleOrder;
        for (const ModuleConnection& connection : f.connections)
            f.expectedControlEdges.append(legacyConnectionKey(connection));
        fixtures.append(f);
    }
    {
        LegacyFixture f;
        f.name = QStringLiteral("no connections");
        f.moduleOrder = QStringList{QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")};
        for (const QString& id : f.moduleOrder)
            f.flowTypes.insert(id, ControlFlowType::Sequential);
        fixtures.append(f);
    }
    return fixtures;
}

class TestRunEngine : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void testParallelExecutesConcurrently();
    void testExecuteParallelRejectsDuplicateModuleInBatch();
    void testExecuteParallelRejectsSameInstanceAcrossRequests();
    void testWorkerExecutionLogIncludesThreadId();
    void testParallelFailureCancelsGroup();
    // 阶段 6 并发收口定向测试
    void testParallelSignalsDeliveredOnReceiverThread();
    void testParallelTasksSeeStableRunId();
    void testExecuteParallelPrimitiveStableRunId();
    // T2.9（2026-11-10 评审裁定）：串行路径的 runId 与发布帧同源（预防性加固守门）。
    void testSerialRunIdMatchesPublishedFrameRunId();
    void testFinalDisplayFrameKeepsCompletedRunIdWhenNextRunStarts();
    void testParallelStressFiftyRunsNoPollution();
    // 阶段 6 复核（三轮）并发生命周期回归
    void testConcurrentStopDuringRunKeepsStoppedState();
    void testConcurrentMaintenanceDuringRunStart();
    void testProjectMutationLeaseLinearizesWithRunStart();
    void testDataSourceImportCommitLeaseExcludesRunStart();
    void testGlobalVariableExecutionLeaseLinearizesRunsAndWrites();
    void testSnapshotConcurrentWithRun();
    void testRunOutputSnapshotConcurrentWithClearModules();
    void testStopSimultaneousWithBreakpointHit();
    void testClearAndLoadRejectedWhileRunning();
    // 阶6 八轮回归：恢复/tick/循环断点/校验收尾/维护停止
    void testResumeAfterStopDoesNotReexecute();
    void testStaleCycleTickAfterStopDoesNotExecute();
    void testOldCycleTimerCannotTickNewSession();
    void testDeferredCycleContinuesAfterFlowValidationFailure();
    void testBoundedCycleValidationFailureStopsWithoutRetry();
    void testCycleStopsAfterRuntimeFailureWithoutRetry();
    void testBoundedCycleStopPreservesCompletedCountWithoutRetry();
    void testCycleBreakpointResumeKeepsCycleMode();
    void testValidationAbortThenNextRunNotBlocked();
    void testStopDuringMaintenanceClearsStepState();
    void testConsecutiveStepsShareRunIdAndIncrementFrameId();
    void testValidateFlowReportsMissingRequiredInput();
    void testSkippedBranchEmitsSkippedNotFailed();
    void testBreakpointRestoredOnLoad();
    void testDisabledModuleBypassesImage();
    void testDisabledDependedNodePreRunFail();
    void testStepOnceSkipsDisabledModule();
    void testDisabledBypassCollectsByToPort();
    void testDisabledBypassRejectsTypeIncompatible();
    void testBreakpointHitPauseResume();
    void testBreakpointDoesNotBlockRun();
    void testBreakpointPreservesFailureAcrossResume();
    void testMultipleBreakpointsCanResumeAndStop();
    void testResumeSnapshotRejectsEarlierPauseEpochWithinSameRun();
    void testRemoveModuleClearsTopology();
    // 阶段 C: 显式控制边契约
    void testDataEdgeToControlPortRejected();
    void testControlEdgeToDataPortRejected();
    void testControlEdgeValidAccepted();
    void testImplicitControlPortsAccepted();
    void testDuplicateFourTupleRejected();
    void testDifferentPortSameNodePairAccepted();
    void testControlEdgeCycleRejected();
    void testNoControlEdgesBehaviorUnchanged();
    // 阶段 C 复核(P2): 回归测试
    void testIllegalEdgeTypeRejected();
    void testNoDataEdgeBackwardControlAccepted();
    void testControlSelfLoopRejected();
    void testEdgeTypeRoundTripPreservesInference();
    // 阶段 D1: 顺序与 If（显式控制图）
    void testExplicitControlTrueBranch();
    void testExplicitControlFalseBranch();
    void testExplicitControlSkipsInactiveBranch();
    void testExplicitControlMergeAfterIf();
    void testExplicitControlStepOnce();
    void testExplicitControlBackwardEdgeRunAndStep();
    void testExplicitControlBreakpointResume();
    void testLegacyBreakpointPreservesPipelineData();
    // 阶段 D2: Loop/While/StopWhile（显式控制图）
    void testExplicitLoopZeroIterations();
    void testExplicitLoopThreeIterations();
    void testExplicitWhileFalseZeroIterations();
    void testExplicitStopWhileTerminatesLoop();
    void testDisabledExplicitLoopExitsThroughDone();
    void testExplicitLoopMultiModuleBody();
    void testExplicitLoopAfterPredecessor();
    void testLoopSelfEdgeRejected();
    void testLoopDoneBackEdgeRejected();
    void testNestedStopLoopPreservesOuterCounter();
    // 阶段 D 复核回归
    void testExplicitDataFanInWaitsForAllInputs();
    void testExplicitFailureDoesNotActivateSuccessor();
    void testExplicitLoopClearsInactiveBranchOutputs();
    // Phase 0 回归（ff3e945 边角修复）：循环迭代误标脏 / 前端插入流水线数据 / 失效帧残留
    void testLoopIterationThenDownstreamInsertionPreservesStepCursor();
    void testFrontInsertionClearsStepPipelineData();
    void testInvalidatedModuleDisplayFrameNotRestoredAfterSync();
    void testUpstreamDeletionDoesNotReuseStalePipelineData();
    void testExplicitWhileStopsAtMaxIterations();
    void testExplicitLoopStepOnceTraversesIterations();
    void testExplicitLoopCancellationStopsRun();
    // 阶段 E1: 多输入聚合
    void testMultiInputCollectsOrderedList();
    void testMultiInputTypeMismatchFails();
    void testMultiInputWaitsForAllUpstreams();
    void testControlJoinAllWaitsForAllSources();
    void testControlJoinTracksEdgesNotSources();
    void testControlJoinPoliciesArePerPort();
    // 阶段 E2: Parallel 接入主循环
    void testParallelBatchExecutesConcurrently();
    void testParallelFailureCancelsRemaining();
    void testParallelNonThreadSafeFallsBackSequential();
    void testParallelMixedThreadSafetyFallsBackSequential();
    void testParallelSingleThreadFailureDoesNotDeadlock();
    void testParallelBatchHonorsDisabledModule();
    void testParallelBatchHonorsBreakpoint();
    // 步5: 压力与线程归属
    void testLongLoopNoFramePollution();
    void testStopDuringLoopRun();
    void testCancelDuringParallelBatch();
    // 阶2: 停止/取消稳定性（≥50 次无偶发失败）
    void testStopStability50Repeats();
    void testParallelBatchExcludesBlockingModules();
    void testInteractiveUserInputPauseAndResume();
    void init();
    void cleanup();

    void testSingleton();
    void testRunOnce();
    void testCycleMode();
    void testPauseResume();
    void testStop();
    void testStopPropagatesCancellationToRunningModule();
    void testAddModule();
    void testRemoveModule();
    void testClearModules();
    void testModuleExecution();
    void testFailedRunReportsFailureAndPreservesModuleError();
    void testAsyncFailureCarriesAcceptedRunId();
    void testFalseControlResultIsNotExecutionFailure();
    void testConditionalWithoutEndSkipsOneBodyModule();
    void testWhileFalseSkipsLoopBody();
    void testWhileWithoutEndSkipsOneBodyModule();
    void testLoopWithoutEndRepeatsOneBodyModule();
    void testEmptyCycleDoesNotRemainBusy();
    void testStepOnceExecutesOneModulePerClick();
    void testStepOnceStoresIntermediateOutputByModule();
    void testLoadProjectUsesInstanceIdsForDuplicateModuleNames();
    void testLoadProjectExecutesInConnectionTopologyOrder();
    void testGraphExecutesIsolatedModulesIndependently();
    void testLoadProjectSupportsDisconnectedChains();
    void testLoadProjectSupportsFanOutAndMerge();
    void testExecutionOrderFifoMatchesLegacy();
    void testLegacyFixturesFreezeEngineBehavior();
    void testLoadProjectRejectsIncompatiblePortTypes();
    void testLoadProjectRejectsConnectionWithMissingModule();
    void testLoadProjectRejectsConnectionCycle();
    void testModuleExecutionLogsElapsedTime();
    void testOutputManagement();
    void testStatistics();
    void testThrowingModuleFailsCleanlyWithoutDeadlock();

private:
    void resetEngine();
    // synchronizeProjectModules 借用（不接管）模块列表——生产契约：GUI 创建实例、引擎不拥有。
    // 测试在此登记借用的模块，cleanup() 于 resetEngine() 清除引擎引用后统一释放，
    // 既无悬空指针窗口，也不留 LSan 泄漏（ASan 实测：4 个 sync 调用点共 ~9KB/127 分配）。
    QList<ModuleBase*> m_syncBorrowedModules;
};

void TestRunEngine::resetEngine() {
    RunEngine& engine = RunEngine::instance();
    engine.stop();
    engine.clearModules();
    engine.clearOutputs();
}

void TestRunEngine::initTestCase() {
    qDebug() << "=== TestRunEngine Start ===";
}

void TestRunEngine::cleanupTestCase() {
    qDebug() << "=== TestRunEngine End ===";
}

void TestRunEngine::init() {
    resetEngine();
}

void TestRunEngine::cleanup() {
    resetEngine();
    // 引擎引用已清（clearModules 只删 owned，借用指针随 map 清空丢弃）——现在释放安全。
    qDeleteAll(m_syncBorrowedModules);
    m_syncBorrowedModules.clear();
}

void TestRunEngine::testSingleton() {
    RunEngine& instance1 = RunEngine::instance();
    RunEngine& instance2 = RunEngine::instance();

    QVERIFY(&instance1 == &instance2);
}

void TestRunEngine::testRunOnce() {
    RunEngine& engine = RunEngine::instance();

    TestExecutionModule* module = new TestExecutionModule("TestModule");
    module->initialize();
    engine.addModule(module);

    engine.runOnce();

    // Verify module was called
    QVERIFY(module->executeCalled);

    delete module;
}

void TestRunEngine::testCycleMode() {
    RunEngine& engine = RunEngine::instance();

    engine.setCycleMode(true);
    QVERIFY(engine.isCycleMode());
    QVERIFY(engine.runMode() == RunMode::RunCycle);

    engine.setCycleMode(false);
    QVERIFY(!engine.isCycleMode());
    QVERIFY(engine.runMode() == RunMode::None);
}

void TestRunEngine::testPauseResume() {
    RunEngine& engine = RunEngine::instance();

    TestExecutionModule* module = new TestExecutionModule("TestModule");
    module->initialize();
    engine.addModule(module);

    engine.start();
    QVERIFY(engine.isRunning());

    engine.pause();
    QVERIFY(engine.isPaused());
    QVERIFY(!engine.isRunning());

    engine.resume();
    QVERIFY(engine.isRunning());
    QVERIFY(!engine.isPaused());

    engine.stop();
    QVERIFY(engine.isStopped());

    delete module;
}

void TestRunEngine::testStop() {
    RunEngine& engine = RunEngine::instance();

    TestExecutionModule* module = new TestExecutionModule("TestModule");
    module->initialize();
    engine.addModule(module);

    engine.start();
    QVERIFY(engine.isRunning());

    engine.stop();
    QVERIFY(engine.isStopped());
    QVERIFY(!engine.isRunning());
    QVERIFY(!engine.isPaused());

    delete module;
}

void TestRunEngine::testStopPropagatesCancellationToRunningModule() {
    RunEngine& engine = RunEngine::instance();

    StopAwareModule* module = new StopAwareModule();
    module->initialize();
    engine.addModule(module);

    engine.runOnce();

    QVERIFY(module->hadCancellationToken);
    QVERIFY(module->sawCancellation);
    QVERIFY(engine.cancellationToken()->isCancelled());

    engine.clearModules();
    delete module;
}

void TestRunEngine::testAddModule() {
    RunEngine& engine = RunEngine::instance();

    TestExecutionModule* module = new TestExecutionModule("AddTestModule");
    module->initialize();

    engine.addModule(module);

    QVERIFY(engine.modules().size() == 1);
    QVERIFY(engine.getModule("AddTestModule") == module);

    delete module;
}

void TestRunEngine::testRemoveModule() {
    RunEngine& engine = RunEngine::instance();

    TestExecutionModule* module = new TestExecutionModule("RemoveTestModule");
    module->initialize();

    engine.addModule(module);
    QVERIFY(engine.modules().size() == 1);

    engine.removeModule(module->id());
    QVERIFY(engine.modules().size() == 0);
    QVERIFY(engine.getModule("RemoveTestModule") == nullptr);

    delete module;
}

void TestRunEngine::testClearModules() {
    RunEngine& engine = RunEngine::instance();

    TestExecutionModule* module1 = new TestExecutionModule("Module1");
    TestExecutionModule* module2 = new TestExecutionModule("Module2");
    module1->initialize();
    module2->initialize();

    engine.addModule(module1);
    engine.addModule(module2);
    QVERIFY(engine.modules().size() == 2);

    engine.clearModules();
    QVERIFY(engine.modules().size() == 0);

    delete module1;
    delete module2;
}

void TestRunEngine::testModuleExecution() {
    RunEngine& engine = RunEngine::instance();

    TestExecutionModule* module = new TestExecutionModule("ExecTestModule");
    module->initialize();
    engine.addModule(module);

    module->executeCalled = false;
    engine.runOnce();

    QVERIFY(module->executeCalled);

    delete module;
}

void TestRunEngine::testFailedRunReportsFailureAndPreservesModuleError() {
    RunEngine& engine = RunEngine::instance();
    auto* module = new TestExecutionModule("FailingModule");
    module->executeResult = false;
    module->errorText = QStringLiteral("camera unavailable");
    module->secondErrorText = QStringLiteral("operation cancelled");
    module->initialize();
    engine.addModule(module);

    RunResult result{};
    bool received = false;
    const int failuresBefore = engine.failedRuns();
    const QMetaObject::Connection connection =
        connect(&engine, &RunEngine::runFinished, this, [&result, &received](const RunResult& value) {
            result = value;
            received = true;
        });

    engine.runOnce();
    disconnect(connection);

    QVERIFY(received);
    QVERIFY(!result.success);
    QCOMPARE(result.errorMessage, QStringLiteral("camera unavailable"));
    QCOMPARE(engine.failedRuns(), failuresBefore + 1);
    QCOMPARE(engine.moduleOutput(QStringLiteral("FailingModule")).data(QStringLiteral("error")).toString(),
             QStringLiteral("camera unavailable"));

    engine.clearModules();
    delete module;
}

void TestRunEngine::testAsyncFailureCarriesAcceptedRunId() {
    RunEngine& engine = RunEngine::instance();
    auto* module = new TestExecutionModule("AsyncFailingModule");
    module->executeResult = false;
    module->errorText = QStringLiteral("fixture failure");
    QVERIFY(module->initialize());
    engine.addModule(module);

    QSignalSpy finished(&engine, &RunEngine::runFinished);
    QString acceptedRunId;
    QVERIFY(engine.runOnceAsync(&acceptedRunId));
    QVERIFY(!acceptedRunId.isEmpty());
    QTRY_COMPARE(finished.count(), 1);
    const RunResult result = finished.at(0).at(0).value<RunResult>();
    QCOMPARE(result.runId, acceptedRunId);
    QVERIFY(!result.success);
    QCOMPARE(result.errorMessage, QStringLiteral("fixture failure"));
    QCOMPARE(result.failedModule, QStringLiteral("AsyncFailingModule"));
    QVERIFY(!result.diagnostics.isEmpty());

    engine.clearModules();
    delete module;
}

void TestRunEngine::testFalseControlResultIsNotExecutionFailure() {
    RunEngine& engine = RunEngine::instance();
    QStringList executionLog;

    auto* condition = new TestExecutionModule(QStringLiteral("Condition"));
    condition->controlType = ControlFlowType::Conditional;
    condition->controlResultKey = QStringLiteral("condition_result");
    condition->controlResult = false;
    condition->executionLog = &executionLog;
    auto* body = new TestExecutionModule(QStringLiteral("Body"));
    body->executionLog = &executionLog;
    auto* end = new TestExecutionModule(QStringLiteral("End"));
    end->controlType = ControlFlowType::ConditionalEnd;
    end->executionLog = &executionLog;
    auto* after = new TestExecutionModule(QStringLiteral("After"));
    after->executionLog = &executionLog;

    for (TestExecutionModule* module : {condition, body, end, after}) {
        module->initialize();
        engine.addModule(module);
    }

    RunResult lastResult{};
    const QMetaObject::Connection resultConnection = connect(
        &engine, &RunEngine::runFinished, this, [&lastResult](const RunResult& result) { lastResult = result; });
    engine.runOnce();

    QVERIFY(lastResult.success);
    QCOMPARE(executionLog, QStringList({QStringLiteral("Condition"), QStringLiteral("After")}));

    executionLog.clear();
    QVERIFY(engine.stepOnce());
    QVERIFY(lastResult.success);
    QCOMPARE(executionLog, QStringList({QStringLiteral("Condition")}));
    QVERIFY(engine.stepOnce());
    QVERIFY(lastResult.success);
    QCOMPARE(executionLog, QStringList({QStringLiteral("Condition"), QStringLiteral("After")}));
    disconnect(resultConnection);

    engine.clearModules();
    delete condition;
    delete body;
    delete end;
    delete after;
}

void TestRunEngine::testConditionalWithoutEndSkipsOneBodyModule() {
    RunEngine& engine = RunEngine::instance();
    QStringList executionLog;

    auto* condition = new TestExecutionModule(QStringLiteral("Condition"));
    condition->controlType = ControlFlowType::Conditional;
    condition->controlResultKey = QStringLiteral("condition_result");
    condition->controlResult = false;
    condition->executionLog = &executionLog;
    auto* body = new TestExecutionModule(QStringLiteral("Body"));
    body->executionLog = &executionLog;
    auto* after = new TestExecutionModule(QStringLiteral("After"));
    after->executionLog = &executionLog;

    for (TestExecutionModule* module : {condition, body, after}) {
        module->initialize();
        engine.addModule(module);
    }

    engine.runOnce();

    QCOMPARE(executionLog, QStringList({QStringLiteral("Condition"), QStringLiteral("After")}));

    engine.clearModules();
    delete condition;
    delete body;
    delete after;
}

void TestRunEngine::testWhileFalseSkipsLoopBody() {
    RunEngine& engine = RunEngine::instance();
    QStringList executionLog;

    auto* condition = new TestExecutionModule(QStringLiteral("While"));
    condition->controlType = ControlFlowType::While;
    condition->controlResultKey = QStringLiteral("while_result");
    condition->controlResult = false;
    condition->executionLog = &executionLog;
    auto* body = new TestExecutionModule(QStringLiteral("Body"));
    body->executionLog = &executionLog;
    auto* end = new TestExecutionModule(QStringLiteral("WhileEnd"));
    end->controlType = ControlFlowType::WhileEnd;
    end->executionLog = &executionLog;
    auto* after = new TestExecutionModule(QStringLiteral("After"));
    after->executionLog = &executionLog;

    for (TestExecutionModule* module : {condition, body, end, after}) {
        module->initialize();
        engine.addModule(module);
    }

    engine.runOnce();

    QCOMPARE(executionLog, QStringList({QStringLiteral("While"), QStringLiteral("After")}));

    engine.clearModules();
    delete condition;
    delete body;
    delete end;
    delete after;
}

void TestRunEngine::testWhileWithoutEndSkipsOneBodyModule() {
    RunEngine& engine = RunEngine::instance();
    QStringList executionLog;

    auto* condition = new TestExecutionModule(QStringLiteral("While"));
    condition->controlType = ControlFlowType::While;
    condition->controlResultKey = QStringLiteral("while_result");
    condition->controlResult = false;
    condition->executionLog = &executionLog;
    auto* body = new TestExecutionModule(QStringLiteral("Body"));
    body->executionLog = &executionLog;
    auto* after = new TestExecutionModule(QStringLiteral("After"));
    after->executionLog = &executionLog;

    for (TestExecutionModule* module : {condition, body, after}) {
        module->initialize();
        engine.addModule(module);
    }

    engine.runOnce();

    QCOMPARE(executionLog, QStringList({QStringLiteral("While"), QStringLiteral("After")}));

    engine.clearModules();
    delete condition;
    delete body;
    delete after;
}

void TestRunEngine::testLoopWithoutEndRepeatsOneBodyModule() {
    RunEngine& engine = RunEngine::instance();

    auto* loop = new TestExecutionModule(QStringLiteral("Loop"));
    loop->controlType = ControlFlowType::Loop;
    loop->setParam(QStringLiteral("loopCount"), 3);
    auto* body = new TestExecutionModule(QStringLiteral("Body"));
    auto* after = new TestExecutionModule(QStringLiteral("After"));

    for (TestExecutionModule* module : {loop, body, after}) {
        module->initialize();
        engine.addModule(module);
    }

    engine.runOnce();

    QCOMPARE(body->executeCount, 3);
    QCOMPARE(after->executeCount, 1);

    engine.clearModules();
    delete loop;
    delete body;
    delete after;
}

void TestRunEngine::testEmptyCycleDoesNotRemainBusy() {
    RunEngine& engine = RunEngine::instance();
    QSignalSpy finishedSpy(&engine, &RunEngine::runFinished);

    engine.start();

    QVERIFY(!engine.isBusy());
    QVERIFY(!engine.isCycleMode());
    QCOMPARE(finishedSpy.count(), 1);
    QTest::qWait(250);
    QCOMPARE(finishedSpy.count(), 1);
}

void TestRunEngine::testStepOnceExecutesOneModulePerClick() {
    RunEngine& engine = RunEngine::instance();
    QStringList executionLog;

    TestExecutionModule* first = new TestExecutionModule("First");
    TestExecutionModule* second = new TestExecutionModule("Second");
    first->executionLog = &executionLog;
    second->executionLog = &executionLog;
    first->initialize();
    second->initialize();
    engine.addModule(first);
    engine.addModule(second);

    QVERIFY(engine.stepOnce());
    QCOMPARE(executionLog, QStringList({"First"}));
    QVERIFY(first->executeCalled);
    QVERIFY(!second->executeCalled);

    first->executeCalled = false;
    QVERIFY(engine.stepOnce());
    QCOMPARE(executionLog, QStringList({"First", "Second"}));
    QVERIFY(!first->executeCalled);
    QVERIFY(second->executeCalled);

    second->executeCalled = false;
    QVERIFY(engine.stepOnce());
    QCOMPARE(executionLog, QStringList({"First", "Second", "First"}));
    QVERIFY(first->executeCalled);
    QVERIFY(!second->executeCalled);

    engine.clearModules();
    delete first;
    delete second;
}

void TestRunEngine::testStepOnceStoresIntermediateOutputByModule() {
    RunEngine& engine = RunEngine::instance();

    TestExecutionModule* first = new TestExecutionModule("First");
    TestExecutionModule* second = new TestExecutionModule("Second");
    first->setInstanceName(QStringLiteral("first_1"));
    second->setInstanceName(QStringLiteral("second_1"));
    first->outputTag = QStringLiteral("first");
    second->outputTag = QStringLiteral("second");
    first->initialize();
    second->initialize();
    engine.addModule(first);
    engine.addModule(second);

    QVERIFY(engine.stepOnce());
    QCOMPARE(engine.moduleOutput(QStringLiteral("first_1")).data(QStringLiteral("tag")).toString(),
             QStringLiteral("first"));
    QVERIFY(!engine.moduleOutput(QStringLiteral("second_1")).isValid());

    QVERIFY(engine.stepOnce());
    QCOMPARE(engine.moduleOutput(QStringLiteral("second_1")).data(QStringLiteral("tag")).toString(),
             QStringLiteral("second"));

    engine.clearModules();
    delete first;
    delete second;
}

void TestRunEngine::testLoadProjectUsesInstanceIdsForDuplicateModuleNames() {
    RunEngine& engine = RunEngine::instance();
    Project project;

    ModuleInstance first;
    first.id = "instance_1";
    first.moduleId = "same-module";
    first.name = "Shared Module";
    project.addModule(first);

    ModuleInstance second;
    second.id = "instance_2";
    second.moduleId = "same-module";
    second.name = "Shared Module";
    project.addModule(second);

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) {
        Q_UNUSED(inst)
        return new TestExecutionModule("Shared Module");
    }));

    QCOMPARE(engine.modules().size(), 2);
    auto* firstModule = qobject_cast<TestExecutionModule*>(engine.getModule("instance_1"));
    auto* secondModule = qobject_cast<TestExecutionModule*>(engine.getModule("instance_2"));
    QVERIFY(firstModule != nullptr);
    QVERIFY(secondModule != nullptr);
    QVERIFY(firstModule != secondModule);

    engine.runOnce();

    QVERIFY(firstModule->executeCalled);
    QVERIFY(secondModule->executeCalled);
}

void TestRunEngine::testLoadProjectExecutesInConnectionTopologyOrder() {
    RunEngine& engine = RunEngine::instance();
    Project project;
    QStringList executionLog;

    ModuleInstance third;
    third.id = "C";
    third.moduleId = "test";
    third.name = "Third";
    project.addModule(third);

    ModuleInstance first;
    first.id = "A";
    first.moduleId = "test";
    first.name = "First";
    project.addModule(first);

    ModuleInstance second;
    second.id = "B";
    second.moduleId = "test";
    second.name = "Second";
    project.addModule(second);

    ModuleConnection firstToSecond;
    firstToSecond.fromModuleId = "A";
    firstToSecond.toModuleId = "B";
    project.addConnection(firstToSecond);

    ModuleConnection secondToThird;
    secondToThird.fromModuleId = "B";
    secondToThird.toModuleId = "C";
    project.addConnection(secondToThird);

    QVERIFY(engine.loadProject(&project, [&executionLog](const ModuleInstance& inst) {
        auto* module = new TestExecutionModule(inst.name);
        module->executionLog = &executionLog;
        return module;
    }));

    engine.runOnce();

    QCOMPARE(executionLog, QStringList({"A", "B", "C"}));
}

void TestRunEngine::testGraphExecutesIsolatedModulesIndependently() {
    RunEngine& engine = RunEngine::instance();
    Project project;
    QStringList executionLog;

    for (const QString& id : {QStringLiteral("A"), QStringLiteral("C"), QStringLiteral("B")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = QStringLiteral("test");
        instance.name = id;
        project.addModule(instance);
    }
    ModuleConnection connection;
    connection.fromModuleId = QStringLiteral("A");
    connection.toModuleId = QStringLiteral("B");
    project.addConnection(connection);

    QVERIFY(engine.loadProject(&project, [&executionLog](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &executionLog;
        module->outputTag = instance.id;
        return module;
    }));

    engine.runOnce();

    QCOMPARE(executionLog, QStringList({QStringLiteral("A"), QStringLiteral("C"), QStringLiteral("B")}));
    auto* downstream = qobject_cast<TestExecutionModule*>(engine.getModule(QStringLiteral("B")));
    QVERIFY(downstream != nullptr);
    QCOMPARE(downstream->receivedTag, QStringLiteral("A"));
    QVERIFY(engine.moduleOutput(QStringLiteral("C")).isValid());
}

void TestRunEngine::testLoadProjectSupportsDisconnectedChains() {
    RunEngine& engine = RunEngine::instance();
    Project project;

    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("D")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = QStringLiteral("test");
        instance.name = id;
        project.addModule(instance);
    }
    ModuleConnection first;
    first.fromModuleId = QStringLiteral("A");
    first.toModuleId = QStringLiteral("B");
    project.addConnection(first);
    ModuleConnection second;
    second.fromModuleId = QStringLiteral("C");
    second.toModuleId = QStringLiteral("D");
    project.addConnection(second);

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->outputTag = instance.id;
        return module;
    }));
    engine.runOnce();
    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("D")})
        QVERIFY2(engine.moduleOutput(id).isValid(), qPrintable(id));
}

void TestRunEngine::testLoadProjectSupportsFanOutAndMerge() {
    RunEngine& engine = RunEngine::instance();
    Project project;
    QStringList executionLog;
    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("D")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = QStringLiteral("test");
        instance.name = id;
        project.addModule(instance);
    }
    for (const QPair<QString, QString>& edge : {QPair<QString, QString>{"A", "B"}, QPair<QString, QString>{"A", "C"},
                                                QPair<QString, QString>{"B", "D"}, QPair<QString, QString>{"C", "D"}}) {
        ModuleConnection connection;
        connection.fromModuleId = edge.first;
        connection.toModuleId = edge.second;
        project.addConnection(connection);
    }

    QVERIFY(engine.loadProject(&project, [&executionLog](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &executionLog;
        return module;
    }));
    engine.runOnce();

    QCOMPARE(executionLog,
             QStringList({QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("D")}));
}

void TestRunEngine::testLoadProjectRejectsIncompatiblePortTypes() {
    RunEngine& engine = RunEngine::instance();
    Project project;
    ModuleInstance source;
    source.id = QStringLiteral("source");
    source.moduleId = QStringLiteral("source");
    project.addModule(source);
    ModuleInstance target;
    target.id = QStringLiteral("target");
    target.moduleId = QStringLiteral("target");
    project.addModule(target);
    ModuleConnection connection;
    connection.fromModuleId = source.id;
    connection.toModuleId = target.id;
    connection.fromPort = QStringLiteral("value");
    connection.toPort = QStringLiteral("value");
    project.addConnection(connection);

    QVERIFY(!engine.loadProject(&project, [](const ModuleInstance& instance) {
        return instance.id == QLatin1String("source") ? new TypedPortModule(instance.id, DataType::String, true)
                                                      : new TypedPortModule(instance.id, DataType::Point2D, false);
    }));
    QVERIFY(engine.modules().isEmpty());
}

void TestRunEngine::testLoadProjectRejectsConnectionWithMissingModule() {
    RunEngine& engine = RunEngine::instance();
    Project project;

    ModuleInstance only;
    only.id = "A";
    only.moduleId = "test";
    only.name = "Only";
    project.addModule(only);

    ModuleConnection missing;
    missing.fromModuleId = "A";
    missing.toModuleId = "missing";
    project.addConnection(missing);

    QVERIFY(!engine.loadProject(&project, [](const ModuleInstance& inst) {
        Q_UNUSED(inst)
        return new TestExecutionModule("Only");
    }));
    QCOMPARE(engine.modules().size(), 0);
}

void TestRunEngine::testLoadProjectRejectsConnectionCycle() {
    RunEngine& engine = RunEngine::instance();
    Project project;

    ModuleInstance first;
    first.id = "A";
    first.moduleId = "test";
    first.name = "First";
    project.addModule(first);

    ModuleInstance second;
    second.id = "B";
    second.moduleId = "test";
    second.name = "Second";
    project.addModule(second);

    ModuleConnection firstToSecond;
    firstToSecond.fromModuleId = "A";
    firstToSecond.toModuleId = "B";
    project.addConnection(firstToSecond);

    ModuleConnection secondToFirst;
    secondToFirst.fromModuleId = "B";
    secondToFirst.toModuleId = "A";
    project.addConnection(secondToFirst);

    QVERIFY(!engine.loadProject(&project, [](const ModuleInstance& inst) {
        Q_UNUSED(inst)
        return new TestExecutionModule("Cycle");
    }));
    QCOMPARE(engine.modules().size(), 0);
}

void TestRunEngine::testModuleExecutionLogsElapsedTime() {
    Logger::instance().clearLogs();

    RunEngine& engine = RunEngine::instance();
    TestExecutionModule* module = new TestExecutionModule("TimedModule");
    module->initialize();
    engine.addModule(module);

    engine.runOnce();

    const QList<LogEntry> logs = Logger::instance().logs("Run");
    bool found = false;
    for (const LogEntry& entry : logs) {
        if (entry.message.contains("Module finished: TimedModule") && entry.message.contains("elapsed=") &&
            entry.message.contains("ms")) {
            found = true;
            break;
        }
    }
    QVERIFY2(found, "Run log should include per-module elapsed time");

    delete module;
}

void TestRunEngine::testOutputManagement() {
    RunEngine& engine = RunEngine::instance();

    engine.setOutput("Module1", "var1", 100);
    engine.setOutput("Module1", "var2", "test");

    QVERIFY(engine.hasOutput("Module1", "var1"));
    QVERIFY(engine.hasOutput("Module1", "var2"));
    QVERIFY(!engine.hasOutput("Module1", "nonexistent"));

    QVariant val1 = engine.getOutput("Module1", "var1");
    QVariant val2 = engine.getOutput("Module1", "var2");

    QCOMPARE(val1.toInt(), 100);
    QCOMPARE(val2.toString(), QString("test"));

    engine.clearOutputs();
    QVERIFY(!engine.hasOutput("Module1", "var1"));
}

void TestRunEngine::testStatistics() {
    RunEngine& engine = RunEngine::instance();

    TestExecutionModule* module = new TestExecutionModule("StatTestModule");
    module->initialize();
    engine.addModule(module);

    // Run a few times
    engine.runOnce();
    engine.runOnce();
    engine.runOnce();

    QVERIFY(engine.totalRuns() >= 3);

    delete module;
}

void TestRunEngine::testParallelExecutesConcurrently() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(4);

    std::vector<std::unique_ptr<ParallelSleepModule>> modules;
    ClearEngineModulesOnExit clearOnExit{engine};

    std::atomic<int> running{0};
    std::atomic<int> maxConc{0};
    const int N = 4;
    QStringList names;
    for (int i = 0; i < N; ++i) {
        QString name = QString("par%1").arg(i);
        auto mod = std::make_unique<ParallelSleepModule>(name, &running, &maxConc, 60);
        mod->initialize();
        engine.addModule(mod.get());
        // 后台执行（设计 §6.3）：并行池只接受 worker 亲和模块；探针模块未注册插件，
        // 默认 gui，因此测试侧显式标记 worker（不放宽产品代码）。
        RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(name, ExecutionAffinity::Worker);
        names << name;
        modules.push_back(std::move(mod));
    }

    PortValueMap input;
    const ExecutionResult result = engine.executeParallel(names, input);
    QVERIFY(result.success);
    // 证明真实并发：最大并发度应 > 1
    QVERIFY2(engine.lastParallelMaxConcurrency() > 1,
             qPrintable(QString("max concurrency=%1, expected >1").arg(engine.lastParallelMaxConcurrency())));

    engine.clearModules();
}

void TestRunEngine::testExecuteParallelRejectsDuplicateModuleInBatch() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    const int previousThreadCount = engine.parallelThreadCount();
    std::atomic<int> processCalls{0};
    auto module = std::make_unique<ParallelDispatchCounterModule>(QStringLiteral("duplicate"), processCalls);
    struct ClearModulesOnExit {
        RunEngine& engine;
        int previousThreadCount;
        ~ClearModulesOnExit() {
            engine.clearModules();
            engine.setParallelThreadCount(previousThreadCount);
        }
    } clearOnExit{engine, previousThreadCount};
    engine.setParallelThreadCount(1);

    QVERIFY(module->initialize());
    engine.addModule(module.get());
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("duplicate"),
                                                                  ExecutionAffinity::Worker);

    RunEngineTestAccess(engine).resetParallelPoolStartCountForTest();
    const ExecutionResult result =
        engine.executeParallel(QStringList{QStringLiteral("duplicate"), QStringLiteral("duplicate")}, {});
    QCOMPARE(RunEngineTestAccess(engine).parallelPoolStartCountForTest(), 0);
    QVERIFY2(!result.success, "the same module instance must not be dispatched twice in one parallel batch");
    QCOMPARE(result.errorCode, ExecError::DuplicateModuleInBatch);
    QVERIFY2(result.diagnostics.contains(QStringLiteral("duplicate_module_in_batch")), qPrintable(result.diagnostics));
    QVERIFY2(result.diagnostics.contains(QStringLiteral("module=duplicate")), qPrintable(result.diagnostics));
    QCOMPARE(processCalls.load(std::memory_order_relaxed), 0);
}

void TestRunEngine::testExecuteParallelRejectsSameInstanceAcrossRequests() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    const int previousThreadCount = engine.parallelThreadCount();

    std::atomic<int> processCalls{0};
    QSemaphore entered;
    QSemaphore release;
    std::unique_ptr<BlockingParallelModule> module =
        std::make_unique<BlockingParallelModule>(processCalls, entered, release, true);
    QSemaphore secondReturned;
    ExecutionResult firstResult;
    ExecutionResult secondResult;
    std::thread firstRequest;
    std::thread secondRequest;
    struct Cleanup {
        RunEngine& engine;
        int previousThreadCount;
        QSemaphore& release;
        std::thread& firstRequest;
        std::thread& secondRequest;
        ~Cleanup() {
            release.release(2);
            if (firstRequest.joinable())
                firstRequest.join();
            if (secondRequest.joinable())
                secondRequest.join();
            engine.clearModules();
            engine.setParallelThreadCount(previousThreadCount);
        }
    } cleanup{engine, previousThreadCount, release, firstRequest, secondRequest};

    engine.setParallelThreadCount(1);
    QVERIFY(module->initialize());
    engine.addModule(module.get());
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("parallel-blocking"),
                                                                  ExecutionAffinity::Worker);
    firstRequest =
        std::thread([&] { firstResult = engine.executeParallel({QStringLiteral("parallel-blocking")}, {}); });

    QVERIFY2(entered.tryAcquire(1, 5000), "first request must enter the module before the second request");
    QVERIFY(module->stateClearedWhileRunning());
    secondRequest = std::thread([&] {
        secondResult = engine.executeParallel({QStringLiteral("parallel-blocking")}, {});
        secondReturned.release();
    });
    const bool rejectedBeforeFirstCompleted = secondReturned.tryAcquire(1, 2000);
    release.release(2); // A broken lease may queue the second task behind the first on the single-thread pool.
    firstRequest.join();
    secondRequest.join();

    QVERIFY2(rejectedBeforeFirstCompleted, "the engine must reject the second request while the first holds its lease");
    QVERIFY(firstResult.success);
    QVERIFY(!secondResult.success);
    QCOMPARE(secondResult.diagnostics, QStringLiteral("lease"));
    QCOMPARE(processCalls.load(std::memory_order_relaxed), 1);
}

void TestRunEngine::testWorkerExecutionLogIncludesThreadId() {
#ifdef NDEBUG
    QSKIP("Worker execution thread IDs are emitted only in debug builds");
#else
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    const int previousThreadCount = engine.parallelThreadCount();
    std::atomic<int> processCalls{0};
    auto module = std::make_unique<ParallelDispatchCounterModule>(QStringLiteral("thread-log"), processCalls);
    struct ClearModulesOnExit {
        RunEngine& engine;
        int previousThreadCount;
        ~ClearModulesOnExit() {
            engine.clearModules();
            engine.setParallelThreadCount(previousThreadCount);
        }
    } cleanup{engine, previousThreadCount};
    engine.setParallelThreadCount(1);

    QVERIFY(module->initialize());
    engine.addModule(module.get());
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("thread-log"),
                                                                  ExecutionAffinity::Worker);
    const int previousLogCount = Logger::instance().logs(QStringLiteral("Run")).size();

    const ExecutionResult result = engine.executeParallel({QStringLiteral("thread-log")}, {});
    QVERIFY(result.success);
    const QList<LogEntry> logs = Logger::instance().logs(QStringLiteral("Run"));
    bool foundThreadRecord = false;
    for (int i = previousLogCount; i < logs.size(); ++i) {
        const QString& message = logs.at(i).message;
        if (message.contains(QStringLiteral("worker_execution module=thread-log thread_id=0x"))) {
            foundThreadRecord = true;
            break;
        }
    }
    QVERIFY2(foundThreadRecord, "Debug worker execution must log its module name and thread ID");
#endif
}

void TestRunEngine::testParallelFailureCancelsGroup() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    const int previousThreadCount = engine.parallelThreadCount();
    engine.setParallelThreadCount(2);

    QSemaphore slowEntered;
    std::atomic<bool> failureWaitedForPeer{false};
    std::atomic<bool> slowStarted{false};
    std::atomic<bool> slowCancelled{false};
    ParallelFailureGateModule failing(slowEntered, failureWaitedForPeer);
    CancellationAwareParallelModule slow(slowEntered, slowStarted, slowCancelled);
    struct Cleanup {
        RunEngine& engine;
        int previousThreadCount;
        ~Cleanup() {
            engine.clearModules();
            engine.setParallelThreadCount(previousThreadCount);
        }
    } cleanup{engine, previousThreadCount};
    QVERIFY(failing.initialize());
    QVERIFY(slow.initialize());
    engine.addModule(&failing);
    engine.addModule(&slow);
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("fail"), ExecutionAffinity::Worker);
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("slow"), ExecutionAffinity::Worker);

    PortValueMap input;
    QElapsedTimer elapsed;
    elapsed.start();
    const ExecutionResult result = engine.executeParallel(QStringList{"fail", "slow"}, input);
    QVERIFY(!result.success);
    QVERIFY(!result.userMessage.isEmpty());
    QVERIFY(failureWaitedForPeer.load(std::memory_order_acquire));
    QVERIFY(slowStarted.load(std::memory_order_acquire));
    QVERIFY(slowCancelled.load(std::memory_order_acquire));
    QVERIFY2(elapsed.elapsed() < 1000,
             qPrintable(QString("parallel sibling was not cancelled promptly: %1ms").arg(elapsed.elapsed())));
}

namespace {
// 后台执行（设计 §6.3）：并行批次资格要求 worker 亲和；探针模块未注册插件（默认 gui），
// 故测试侧显式标记 worker 亲和，不改动产品判定。
void markWorkerAffinity(int fanout, const QString& prefix = QStringLiteral("par")) {
    for (int i = 0; i < fanout; ++i)
        RunEngineTestAccess(RunEngine::instance())
            .setModuleExecutionAffinityForTest(QStringLiteral("%1%2").arg(prefix).arg(i), ExecutionAffinity::Worker);
}

// 阶段 6 辅助：entry(非线程安全,单独执行) 经隐式控制边 next→control 扇出到
// 多个线程安全模块，迫使控制图路径将其合入同一并行批次。
void buildParallelBatchProject(Project& project, int fanout) {
    ModuleInstance entry;
    entry.id = QStringLiteral("entry");
    entry.moduleId = QStringLiteral("entry");
    project.addModule(entry);
    for (int i = 0; i < fanout; ++i) {
        ModuleInstance m;
        m.id = QStringLiteral("par%1").arg(i);
        m.moduleId = m.id;
        project.addModule(m);

        ModuleConnection ctrl;
        ctrl.fromModuleId = QStringLiteral("entry");
        ctrl.toModuleId = m.id;
        ctrl.fromPort = QStringLiteral("next");
        ctrl.toPort = QStringLiteral("control");
        ctrl.edgeType = QStringLiteral("control");
        project.addConnection(ctrl);
    }
}
} // namespace

void TestRunEngine::testParallelSignalsDeliveredOnReceiverThread() {
    // 阶段 6（P1-1 定向）：并行批次内在工作线程发射的 moduleStarted/moduleFinished，
    // 经带上下文的连接（Auto→Queued）必须投递到接收者所在线程（主线程），
    // 证明不存在跨线程 DirectConnection 直操接收者状态。
    // 槽内只写堆上状态（QSharedPointer），即使早退遗留排队投递也不会悬空。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(4);

    QThread* mainThread = QThread::currentThread();
    struct SigState {
        QMutex mutex;
        QList<QThread*> started;
        QList<QThread*> finished;
    };
    const auto state = QSharedPointer<SigState>::create();

    const QMetaObject::Connection c1 = connect(&engine, &RunEngine::moduleStarted, this, [state](const QString&) {
        QMutexLocker locker(&state->mutex);
        state->started.append(QThread::currentThread());
    });
    const QMetaObject::Connection c2 =
        connect(&engine, &RunEngine::moduleFinished, this, [state](const QString&, bool, int) {
            QMutexLocker locker(&state->mutex);
            state->finished.append(QThread::currentThread());
        });

    std::atomic<int> running{0};
    std::atomic<int> maxConc{0};
    Project project;
    buildParallelBatchProject(project, 4);
    QVERIFY2(engine.loadProject(&project,
                                [&](const ModuleInstance& inst) -> ModuleBase* {
                                    auto* mod = new ParallelSleepModule(inst.id, &running, &maxConc, 30);
                                    mod->setThreadSafe(inst.id != QLatin1String("entry"));
                                    return mod;
                                }),
             "parallel batch project must load");
    markWorkerAffinity(4);

    engine.runOnce();
    QTRY_VERIFY_WITH_TIMEOUT(!engine.isBusy(), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(state->started.size(), 5, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(state->finished.size(), 5, 5000);
    disconnect(c1);
    disconnect(c2);

    // 证明真实走了并行批次（moduleStarted 确由工作线程发射、再排队回主线程）
    QVERIFY2(engine.lastParallelMaxConcurrency() > 1, "expected a real parallel batch");
    QMutexLocker locker(&state->mutex);
    for (QThread* t : state->started)
        QCOMPARE(t, mainThread);
    for (QThread* t : state->finished)
        QCOMPARE(t, mainThread);
    engine.clearModules();
}

void TestRunEngine::testParallelTasksSeeStableRunId() {
    // 阶段 6（P1-3 定向）：同一次运行的所有并行任务必须看到同一固化 runId。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(4);

    QMutex mutex;
    QStringList sink;
    Project project;
    buildParallelBatchProject(project, 4);
    QVERIFY(engine.loadProject(&project, [&](const ModuleInstance& inst) -> ModuleBase* {
        auto* mod = new RunIdRecordingModule(inst.id, &mutex, &sink);
        mod->setThreadSafe(inst.id != QLatin1String("entry"));
        return mod;
    }));
    markWorkerAffinity(4);

    engine.runOnce();
    QTRY_VERIFY_WITH_TIMEOUT(!engine.isBusy(), 5000);

    QMutexLocker locker(&mutex);
    QCOMPARE(sink.size(), 5);
    for (const QString& id : sink) {
        QVERIFY2(!id.isEmpty(), "runId must be non-empty");
        QCOMPARE(id, sink.first());
    }
    engine.clearModules();
}

void TestRunEngine::testExecuteParallelPrimitiveStableRunId() {
    // 阶段 6 复核：公开原语 executeParallel() 同样被 runId 快照覆盖——
    // 同一次调用内所有并行任务看到同一固化 runId。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(4);

    std::vector<std::unique_ptr<RunIdRecordingModule>> modules;
    ClearEngineModulesOnExit clearOnExit{engine};

    QMutex mutex;
    QStringList sink;
    QStringList names;
    for (int i = 0; i < 4; ++i) {
        const QString name = QString("prim%1").arg(i);
        auto mod = std::make_unique<RunIdRecordingModule>(name, &mutex, &sink);
        mod->initialize();
        engine.addModule(mod.get());
        RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(name, ExecutionAffinity::Worker);
        names << name;
        modules.push_back(std::move(mod));
    }

    PortValueMap input;
    const ExecutionResult result = engine.executeParallel(names, input);
    QVERIFY(result.success);
    QVERIFY2(engine.lastParallelMaxConcurrency() > 1, "executeParallel must run concurrently");

    {
        QMutexLocker locker(&mutex);
        QCOMPARE(sink.size(), 4);
        for (const QString& id : sink) {
            QVERIFY2(!id.isEmpty(), "runId must be non-empty");
            QCOMPARE(id, sink.first());
        }
    }
    const QString firstCallId = sink.first();

    // 阶6 复核（三轮）：连续两次独立调用必须各自生成不同 runId，
    // 不得复用历史运行 ID（executeParallel 不再读 m_runId）。
    engine.clearModules();
    QMutex mutex2;
    QStringList sink2;
    QStringList names2;
    for (int i = 0; i < 4; ++i) {
        const QString name = QString("prim2_%1").arg(i);
        auto mod = std::make_unique<RunIdRecordingModule>(name, &mutex2, &sink2);
        mod->initialize();
        engine.addModule(mod.get());
        RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(name, ExecutionAffinity::Worker);
        names2 << name;
        modules.push_back(std::move(mod));
    }
    QVERIFY(engine.executeParallel(names2, input).success);
    {
        QMutexLocker locker(&mutex2);
        QCOMPARE(sink2.size(), 4);
        for (const QString& id : sink2) {
            QVERIFY2(!id.isEmpty(), "runId must be non-empty");
            QCOMPARE(id, sink2.first());
        }
        QVERIFY2(sink2.first() != firstCallId, "consecutive executeParallel calls must not share a runId");
    }
    engine.clearModules();
}

void TestRunEngine::testParallelStressFiftyRunsNoPollution() {
    // 阶段 6 复核压力：50 次并行运行。除"本轮内 runId 一致"外，额外验证：
    //  - 不同运行的 runId 不重复（跨轮 ID 集合去重）；
    //  - clearModules 后上一轮输出无残留；
    //  - 每轮结束后状态回落（非 Running、非 busy），控制队列无跨轮污染。
    RunEngine& engine = RunEngine::instance();
    engine.setParallelThreadCount(4);
    QSet<QString> seenRunIds;

    for (int iter = 0; iter < 50; ++iter) {
        engine.clearModules();
        // 上一轮输出标记必须已被清除（无残留）
        QVERIFY2(!engine.moduleOutput(QStringLiteral("entry")).hasData(QStringLiteral("runmark")),
                 qPrintable(QString("rep %1: stale output after clearModules").arg(iter)));

        QMutex mutex;
        QStringList sink;
        Project project;
        buildParallelBatchProject(project, 3);
        QVERIFY(engine.loadProject(&project, [&](const ModuleInstance& inst) -> ModuleBase* {
            auto* mod = new RunIdRecordingModule(inst.id, &mutex, &sink);
            mod->setThreadSafe(inst.id != QLatin1String("entry"));
            return mod;
        }));
        markWorkerAffinity(3);

        engine.runOnce();
        QTRY_VERIFY_WITH_TIMEOUT(!engine.isBusy(), 5000);

        QMutexLocker locker(&mutex);
        QCOMPARE(sink.size(), 4);
        for (const QString& id : sink)
            QCOMPARE(id, sink.first());
        const QString roundId = sink.first();
        locker.unlock();

        QVERIFY2(!roundId.isEmpty(), "runId must be non-empty");
        QVERIFY2(!seenRunIds.contains(roundId),
                 qPrintable(QString("rep %1: runId reused across runs: %2").arg(iter).arg(roundId)));
        seenRunIds.insert(roundId);

        // 本轮输出必须真实携带唯一标记（确认清理前存在有效输出），
        // 下一轮 clearModules 后再断言标记消失，方能证明"无残留"。
        const ImageData roundOut = engine.moduleOutput(QStringLiteral("entry"));
        QVERIFY2(roundOut.hasData(QStringLiteral("runmark")),
                 qPrintable(QString("rep %1: entry output missing runmark").arg(iter)));
        QCOMPARE(roundOut.data(QStringLiteral("runmark")).toString(), roundId);

        QVERIFY2(engine.state() != RunState::Running, qPrintable(QString("rep %1: state still Running").arg(iter)));
        QVERIFY2(!engine.isBusy(), qPrintable(QString("rep %1: engine still busy").arg(iter)));
    }
    engine.clearModules();
}

void TestRunEngine::testConcurrentStopDuringRunKeepsStoppedState() {
    // 阶6 复核（五轮）：真实同步点——gate 模块进入 process 时释放 entered 信号量，
    // 此时执行租约必已持有；主线程 acquire 后 stop() 必然落在"执行中"，再放行 gate。
    // 断言：停止获胜（state=Stopped）、后继模块未执行、引擎回落。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance g;
    g.id = QStringLiteral("gate");
    g.moduleId = QStringLiteral("gate");
    ModuleInstance af;
    af.id = QStringLiteral("after");
    af.moduleId = QStringLiteral("after");
    project.addModule(g);
    project.addModule(af);
    ModuleConnection c;
    c.fromModuleId = QStringLiteral("gate");
    c.toModuleId = QStringLiteral("after");
    c.fromPort = QStringLiteral("next");
    c.toPort = QStringLiteral("control");
    c.edgeType = QStringLiteral("control");
    project.addConnection(c);

    QSemaphore entered;
    QSemaphore release;
    QStringList log;
    QVERIFY(engine.loadProject(&project, [&](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == QStringLiteral("gate"))
            return new GateModule("gate", &entered, &release, &log);
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));
    // 后台执行（设计 §6.2）：探针默认 gui，但基线语义要求模块在后台执行线程内联执行
    // （主线程此时阻塞在信号量上，无法服务 BlockingQueuedConnection），故标记 worker。
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("gate"), ExecutionAffinity::Worker);
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("after"), ExecutionAffinity::Worker);

    std::thread runner([&engine]() { engine.runOnce(); });
    QVERIFY2(entered.tryAcquire(1, 5000), "gate module must enter execution");
    engine.stop();     // 确定性：gate 执行中停止
    release.release(); // 放行 gate
    runner.join();

    QCOMPARE(engine.state(), RunState::Stopped);
    QVERIFY2(!engine.isBusy(), "engine must not be busy after stop+join");
    QVERIFY2(!log.contains(QStringLiteral("after")), "stop must prevent successor module execution");
    engine.clearModules();
}

void TestRunEngine::testConcurrentMaintenanceDuringRunStart() {
    // 阶6 复核（五轮）：真实同步点——loadProject 的工厂阻塞在 factoryRelease，
    // 此时维护租约必已持有；主线程在维护期间 runOnce 必须被拒绝（runStarted=0），
    // stop() 不得与维护并发清理；放行后 load 成功且模块未被 stop 清除。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = QStringLiteral("s");
    s.moduleId = QStringLiteral("s");
    project.addModule(s);

    QSemaphore factoryEntered;
    QSemaphore factoryRelease;
    QSignalSpy runStartedSpy(&engine, &RunEngine::runStarted);
    bool loaded = false;
    std::thread loader([&]() {
        loaded = engine.loadProject(&project, [&](const ModuleInstance& inst) -> ModuleBase* {
            factoryEntered.release();
            while (!factoryRelease.tryAcquire(1, 10)) {
            }
            return new TestExecutionModule(inst.id);
        });
    });

    QVERIFY2(factoryEntered.tryAcquire(1, 5000), "factory must run under maintenance lease");
    QVERIFY2(engine.isBusy(), "maintenance lease must mark engine busy");
    engine.runOnce(); // 维护期间必须被拒绝
    QCOMPARE(runStartedSpy.count(), 0);
    engine.stop(); // 不得与维护并发清理，不得崩溃
    factoryRelease.release();
    loader.join();

    QVERIFY2(loaded, "loadProject must succeed after maintenance completes");
    QVERIFY2(!engine.isBusy(), "engine must settle after load");
    QCOMPARE(engine.modules().size(), 1);
    engine.clearModules();
    QVERIFY(engine.modules().isEmpty());
}

void TestRunEngine::testProjectMutationLeaseLinearizesWithRunStart() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance instance;
    instance.id = QStringLiteral("project_mutation_gate");
    instance.moduleId = QStringLiteral("project_mutation_gate");
    project.addModule(instance);
    QSemaphore moduleEntered;
    QSemaphore releaseModule;
    QVERIFY(engine.loadProject(&project, [&](const ModuleInstance& item) -> ModuleBase* {
        return new GateModule(item.id, &moduleEntered, &releaseModule, nullptr);
    }));
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("project_mutation_gate"),
                                                                  ExecutionAffinity::Worker);

    QSemaphore mutationLeaseEntered;
    QSemaphore releaseMutation;
    std::atomic<int> mutationResult{static_cast<int>(RunEngine::ProjectMutationResult::Rejected)};
    std::thread mutator([&]() {
        const auto result = engine.withProjectMutationLease([&]() {
            mutationLeaseEntered.release();
            releaseMutation.acquire();
            return true;
        });
        mutationResult.store(static_cast<int>(result), std::memory_order_release);
    });
    QVERIFY2(mutationLeaseEntered.tryAcquire(1, 5000), "project mutation must acquire maintenance lease");
    QString runId;
    QVERIFY(!engine.runOnceAsync(&runId));
    QVERIFY(runId.isEmpty());
    QVERIFY(engine.isBusy());
    releaseMutation.release();
    mutator.join();
    QCOMPARE(mutationResult.load(std::memory_order_acquire),
             static_cast<int>(RunEngine::ProjectMutationResult::Applied));

    std::thread runner([&engine]() { engine.runOnce(); });
    QVERIFY2(moduleEntered.tryAcquire(1, 5000), "run must own execution lease before mutation attempt");
    bool mutationBodyCalled = false;
    const auto rejected = engine.withProjectMutationLease([&]() {
        mutationBodyCalled = true;
        return true;
    });
    QCOMPARE(rejected, RunEngine::ProjectMutationResult::Busy);
    QVERIFY(!mutationBodyCalled);
    engine.stop();
    releaseModule.release();
    runner.join();
    QVERIFY(!engine.isBusy());
    engine.clearModules();
}

void TestRunEngine::testDataSourceImportCommitLeaseExcludesRunStart() {
    RunEngine& engine = RunEngine::instance();
    engine.stop();
    engine.clearModules();
    Project project;
    ModuleInstance instance;
    instance.id = QStringLiteral("data_source_import_lease_probe");
    instance.moduleId = QStringLiteral("data_source_import_lease_probe");
    project.addModule(instance);
    QSemaphore moduleEntered;
    QSemaphore releaseModule;
    QVERIFY(engine.loadProject(&project, [&](const ModuleInstance& item) -> ModuleBase* {
        return new GateModule(item.id, &moduleEntered, &releaseModule, nullptr);
    }));

    const quint64 generationBefore = project.dataSourceCollectionGeneration();
    QSemaphore importCommitEntered;
    QSemaphore competingRunFinished;
    std::atomic_bool runAccepted{true};
    std::thread runner([&]() {
        importCommitEntered.acquire();
        QString runId;
        runAccepted.store(engine.runOnceAsync(&runId), std::memory_order_release);
        competingRunFinished.release();
    });

    const RunEngine::ProjectMutationResult importResult = engine.withProjectMutationLease([&]() {
        // This is the Slice 5 one-way commit operation. It runs in Project::thread()
        // while holding exactly the maintenance lease used by import_data_source.
        DataSource source;
        source.id = QStringLiteral("lease-imported-source");
        source.name = QStringLiteral("lease-source.png");
        source.type = QStringLiteral("image");
        source.filePath = QStringLiteral("/tmp/lease-source.png");
        project.addDataSource(source);
        importCommitEntered.release();
        competingRunFinished.acquire();
        return true;
    });
    runner.join();

    QCOMPARE(importResult, RunEngine::ProjectMutationResult::Applied);
    QVERIFY(!runAccepted.load(std::memory_order_acquire));
    QCOMPARE(project.dataSourceCollectionGeneration(), generationBefore + 1);
    QCOMPARE(project.dataSources().size(), 1);
    QCOMPARE(moduleEntered.available(), 0);
    QVERIFY(!engine.isBusy());
    engine.clearModules();
}

void TestRunEngine::testGlobalVariableExecutionLeaseLinearizesRunsAndWrites() {
    RunEngine& engine = RunEngine::instance();
    GlobalVarManager& variables = GlobalVarManager::instance();
    engine.stop();
    engine.clearModules();
    variables.clearAllVariables();

    Project project;
    ModuleInstance gateInstance;
    gateInstance.id = QStringLiteral("global_variable_gate");
    gateInstance.moduleId = QStringLiteral("gate");
    project.addModule(gateInstance);

    QSemaphore moduleEntered;
    QSemaphore releaseModule;
    QStringList log;
    QVERIFY(engine.loadProject(&project, [&](const ModuleInstance& instance) -> ModuleBase* {
        return new GateModule(instance.id, &moduleEntered, &releaseModule, &log);
    }));
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("global_variable_gate"),
                                                                  ExecutionAffinity::Worker);

    // If a user mutation owns the gate first, run admission waits and no module can
    // observe an intermediate variable state. Releasing the mutation admits the run.
    const RunState stateBeforeAdmission = engine.state();
    QVERIFY(variables.beginUserMutationLease());
    QSemaphore runAttempted;
    std::thread runner([&]() {
        runAttempted.release();
        engine.runOnce();
    });
    const bool runnerStarted = runAttempted.tryAcquire(1, 1000);
    const bool moduleEnteredBeforeMutationRelease = moduleEntered.tryAcquire(1, 100);
    const bool stateStayedStable = engine.state() == stateBeforeAdmission;
    variables.addVariable(new VarModel(QStringLiteral("lease_order_probe"), VarDataType::Int, 7));
    variables.endUserMutationLease();

    const bool moduleEnteredAfterMutationRelease = moduleEntered.tryAcquire(1, 5000);
    QString errorCode;
    bool mutationRejectedDuringRun = false;
    if (moduleEnteredAfterMutationRelease) {
        mutationRejectedDuringRun = !variables.tryCreateUserVariable(QStringLiteral("during_run"), VarDataType::Int, 1,
                                                                     {}, nullptr, &errorCode) &&
                                    errorCode == QLatin1String("ENGINE_BUSY");
    }
    engine.stop();
    releaseModule.release();
    runner.join();
    QVERIFY2(runnerStarted, "run thread must reach admission");
    QVERIFY2(!moduleEnteredBeforeMutationRelease, "run must wait for the user mutation lease");
    QVERIFY2(stateStayedStable, "waiting for mutation admission must not publish a run state");
    QVERIFY2(moduleEnteredAfterMutationRelease, "run must start after the mutation commits");
    QVERIFY2(mutationRejectedDuringRun, "administrative writes must be rejected during execution");
    QVERIFY(!engine.isBusy());
    QVERIFY(variables.tryCreateUserVariable(QStringLiteral("after_run"), VarDataType::Int, 2, {}, nullptr, &errorCode));

    // A breakpoint pause and an idle interval between cycle ticks are still part
    // of the active execution session and must keep the same exclusion lease.
    engine.clearModules();
    Project pausedProject;
    ModuleInstance pausedInstance;
    pausedInstance.id = QStringLiteral("breakpoint_before_variable_user");
    pausedInstance.moduleId = QStringLiteral("plain");
    pausedInstance.breakpoint = true;
    pausedProject.addModule(pausedInstance);
    QVERIFY(engine.loadProject(&pausedProject, [](const ModuleInstance& instance) -> ModuleBase* {
        return new TestExecutionModule(instance.id);
    }));
    engine.runOnce();
    QVERIFY(engine.isPausedAtBreakpoint());
    QVERIFY(!variables.trySetUserVariable(QStringLiteral("after_run"), 3, {}, nullptr, &errorCode));
    QCOMPARE(errorCode, QStringLiteral("ENGINE_BUSY"));
    bool pausedRunFinishedWasBusy = false;
    bool pausedStoppedStateWasBusy = false;
    const auto pausedRunFinishedConnection = connect(
        &engine, &RunEngine::runFinished, &engine,
        [&variables, &pausedRunFinishedWasBusy](const RunResult&) {
            QString callbackError;
            pausedRunFinishedWasBusy =
                !variables.trySetUserVariable(QStringLiteral("after_run"), 4, {}, nullptr, &callbackError) &&
                callbackError == QLatin1String("ENGINE_BUSY");
        },
        Qt::DirectConnection);
    const auto pausedStateConnection = connect(
        &engine, &RunEngine::stateChanged, &engine,
        [&variables, &pausedStoppedStateWasBusy](RunState state) {
            if (state != RunState::Stopped)
                return;
            QString callbackError;
            pausedStoppedStateWasBusy =
                !variables.trySetUserVariable(QStringLiteral("after_run"), 5, {}, nullptr, &callbackError) &&
                callbackError == QLatin1String("ENGINE_BUSY");
        },
        Qt::DirectConnection);
    engine.stop();
    disconnect(pausedRunFinishedConnection);
    disconnect(pausedStateConnection);
    QVERIFY(pausedRunFinishedWasBusy);
    QVERIFY(pausedStoppedStateWasBusy);
    QVERIFY(variables.trySetUserVariable(QStringLiteral("after_run"), 3, {}, nullptr, &errorCode));

    engine.clearModules();
    Project cycleProject;
    ModuleInstance cycleInstance;
    cycleInstance.id = QStringLiteral("cycle_variable_lease");
    cycleInstance.moduleId = QStringLiteral("plain");
    cycleProject.addModule(cycleInstance);
    QVERIFY(engine.loadProject(&cycleProject, [](const ModuleInstance& instance) -> ModuleBase* {
        return new TestExecutionModule(instance.id);
    }));
    QVERIFY(engine.startCycle(nullptr, 60000, false));
    bool cycleStoppedWasBusy = false;
    bool cycleStoppedStateWasBusy = false;
    const auto cycleStoppedConnection = connect(
        &engine, &RunEngine::cycleStopped, &engine,
        [&variables, &cycleStoppedWasBusy]() {
            QString callbackError;
            cycleStoppedWasBusy = !variables.tryRemoveUserVariable(QStringLiteral("after_run"), {}, &callbackError) &&
                                  callbackError == QLatin1String("ENGINE_BUSY");
        },
        Qt::DirectConnection);
    const auto cycleStateConnection = connect(
        &engine, &RunEngine::stateChanged, &engine,
        [&variables, &cycleStoppedStateWasBusy](RunState state) {
            if (state != RunState::Stopped)
                return;
            QString callbackError;
            cycleStoppedStateWasBusy =
                !variables.tryRemoveUserVariable(QStringLiteral("after_run"), {}, &callbackError) &&
                callbackError == QLatin1String("ENGINE_BUSY");
        },
        Qt::DirectConnection);
    QVERIFY(variables.tryRemoveUserVariable(QStringLiteral("after_run"), {}, &errorCode) == false);
    QCOMPARE(errorCode, QStringLiteral("ENGINE_BUSY"));
    engine.stop();
    disconnect(cycleStoppedConnection);
    disconnect(cycleStateConnection);
    QVERIFY(cycleStoppedWasBusy);
    QVERIFY(cycleStoppedStateWasBusy);
    QVERIFY(variables.tryRemoveUserVariable(QStringLiteral("after_run"), {}, &errorCode));
    variables.clearAllVariables();
    engine.clearModules();
}

void TestRunEngine::testStopSimultaneousWithBreakpointHit() {
    // 阶6 复核（三轮）："断点命中同时停止"——断点回调内调用 stop()，
    // 暂停应被放弃、走正常结束，状态为 Stopped 且不残留暂停。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = QStringLiteral("A");
    a.moduleId = QStringLiteral("A");
    a.breakpoint = true;
    ModuleInstance b;
    b.id = QStringLiteral("B");
    b.moduleId = QStringLiteral("B");
    project.addModule(a);
    project.addModule(b);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) {
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));

    const QMetaObject::Connection stopConn =
        connect(&engine, &RunEngine::breakpointHit, this, [&engine]() { engine.stop(); });
    engine.runOnce();
    disconnect(stopConn);

    QVERIFY2(!engine.isPausedAtBreakpoint(), "stop at breakpoint must abandon pause");
    QCOMPARE(engine.state(), RunState::Stopped);
    QVERIFY2(!engine.isBusy(), "engine must settle after stop-at-breakpoint");
    QVERIFY2(!log.contains("A"), "stop at breakpoint must not execute the paused module");

    // 生命周期已回落：加载无断点工程应能正常执行。
    Project project2;
    ModuleInstance c;
    c.id = QStringLiteral("C");
    c.moduleId = QStringLiteral("C");
    project2.addModule(c);
    QStringList log2;
    QVERIFY(engine.loadProject(&project2, [&log2](const ModuleInstance& inst) {
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log2;
        return m;
    }));
    engine.runOnce();
    QVERIFY2(log2.contains("C"), "engine must run normally after stop-at-breakpoint");
    engine.clearModules();
}

void TestRunEngine::testClearAndLoadRejectedWhileRunning() {
    // 阶6 复核（三轮）：运行期间 clearModules()/loadProject() 必须被拒绝，
    // 不得删除正在执行的模块（生命周期锁门禁）。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = QStringLiteral("s");
    s.moduleId = QStringLiteral("s");
    project.addModule(s);
    std::atomic<int> running{0};
    std::atomic<int> maxConc{0};
    QVERIFY(engine.loadProject(&project, [&](const ModuleInstance& inst) {
        return new ParallelSleepModule(inst.id, &running, &maxConc, 300);
    }));
    // 后台执行（设计 §6.2）：后台线程运行探针时必须 worker 亲和，才能内联执行而不依赖
    // 主线程事件循环（主线程随后用 msleep 等待，不处理事件）。
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("s"), ExecutionAffinity::Worker);

    std::thread runner([&engine]() { engine.runOnce(); });
    QThread::msleep(20);
    QVERIFY2(engine.isBusy(), "engine must be busy during background run");

    engine.clearModules();
    QVERIFY2(!engine.modules().isEmpty(), "clearModules must be rejected while running");
    Project p2;
    QVERIFY2(!engine.loadProject(&p2), "loadProject must be rejected while running");

    engine.stop();
    runner.join();
    QVERIFY2(!engine.isBusy(), "engine must settle after stop+join");
    engine.clearModules();
    QVERIFY(engine.modules().isEmpty());
}

void TestRunEngine::testResumeAfterStopDoesNotReexecute() {
    // 阶6 八轮（P1-1）：stop 清空暂停态后，resume 因预期状态非 Paused 被拒绝，
    // 不得把已停止流程当作新运行重新执行。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = QStringLiteral("A");
    a.moduleId = QStringLiteral("A");
    a.breakpoint = true;
    ModuleInstance b;
    b.id = QStringLiteral("B");
    b.moduleId = QStringLiteral("B");
    project.addModule(a);
    project.addModule(b);
    ModuleConnection control;
    control.fromModuleId = QStringLiteral("A");
    control.toModuleId = QStringLiteral("B");
    control.fromPort = QStringLiteral("next");
    control.toPort = QStringLiteral("control");
    control.edgeType = QStringLiteral("control");
    project.addConnection(control);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));

    engine.runOnce();
    QVERIFY(engine.isPausedAtBreakpoint());
    QVERIFY(log.isEmpty()); // A 暂停前未执行

    engine.stop();
    QVERIFY(!engine.isPausedAtBreakpoint());
    engine.resume(); // 必须被拒绝（state=Stopped）
    QTest::qWait(150);
    QVERIFY2(log.isEmpty(), "resume after stop must not re-execute");
    QCOMPARE(engine.state(), RunState::Stopped);
    engine.clearModules();
}

void TestRunEngine::testStaleCycleTickAfterStopDoesNotExecute() {
    // 阶6 八轮（P1-1）：stop 后过期循环 tick 的 CycleTick 意图因 state!=Running 被
    // 拒绝，不得再执行模块。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance m;
    m.id = QStringLiteral("M");
    m.moduleId = QStringLiteral("M");
    project.addModule(m);
    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));

    engine.start(); // cycle, tick=100ms
    QTRY_VERIFY(!log.isEmpty());
    engine.stop();
    const int countAfterStop = log.count(QStringLiteral("M"));
    QTest::qWait(350); // > 3 个 tick
    QCOMPARE(log.count(QStringLiteral("M")), countAfterStop);
    QCOMPARE(engine.state(), RunState::Stopped);
    engine.clearModules();
}

void TestRunEngine::testOldCycleTimerCannotTickNewSession() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance instance;
    instance.id = QStringLiteral("old_cycle_timer_probe");
    instance.moduleId = QStringLiteral("OldCycleTimerProbe");
    project.addModule(instance);
    QStringList executionLog;
    QVERIFY(engine.loadProject(&project, [&executionLog](const ModuleInstance& loading) {
        auto* module = new TestExecutionModule(loading.id);
        module->executionLog = &executionLog;
        return module;
    }));

    QString oldSessionId;
    QVERIFY(engine.startCycle(&oldSessionId, 60000, false));
    QVERIFY(!oldSessionId.isEmpty());
    QTimer* oldTimer = engine.findChild<QTimer*>(QStringLiteral("RunEngineCycleTimer"));
    QVERIFY(oldTimer);
    engine.stop();

    QString newSessionId;
    QVERIFY(engine.startCycle(&newSessionId, 60000, false));
    QVERIFY(!newSessionId.isEmpty());
    QVERIFY(newSessionId != oldSessionId);
    QCOMPARE(executionLog.size(), 0);
    QSignalSpy startedSpy(&engine, &RunEngine::runStarted);

    // Deliver the stopped session's already-addressed timeout after a new session exists.
    QVERIFY(QMetaObject::invokeMethod(oldTimer, "timeout", Qt::DirectConnection));
    QCOMPARE(startedSpy.count(), 0);
    QCOMPARE(executionLog.size(), 0);
    QCOMPARE(engine.runObservation(newSessionId).sessionId, newSessionId);
    QVERIFY(engine.runObservation(newSessionId).lastIterationRunId.isEmpty());

    engine.stop();
    engine.clearModules();
}

void TestRunEngine::testDeferredCycleContinuesAfterFlowValidationFailure() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance requiredInput;
    requiredInput.id = QStringLiteral("required_input_without_source");
    requiredInput.moduleId = QStringLiteral("com.deeplux.test.typed.target");
    project.addModule(requiredInput);
    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) {
        return new TypedPortModule(instance.id, DataType::Number, false);
    }));

    QSignalSpy finishedSpy(&engine, &RunEngine::runFinished);
    QString sessionId;
    RunObservation firstFailedSession;
    const QMetaObject::Connection stopAfterSecondFailure = connect(
        &engine, &RunEngine::runFinished, &engine,
        [&](const RunResult&) {
            if (finishedSpy.count() == 1)
                firstFailedSession = engine.runObservation(sessionId);
            else if (finishedSpy.count() == 2)
                engine.stop();
        },
        Qt::DirectConnection);
    QVERIFY(engine.startCycle(&sessionId, 1, true, true));
    QVERIFY(!sessionId.isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() >= 2, 1000);
    const RunResult firstResult = qvariant_cast<RunResult>(finishedSpy.at(0).at(0));
    const RunResult secondResult = qvariant_cast<RunResult>(finishedSpy.at(1).at(0));
    QVERIFY(!firstResult.success);
    QVERIFY(!secondResult.success);
    QVERIFY(firstResult.runId != secondResult.runId);
    disconnect(stopAfterSecondFailure);
    QCOMPARE(firstFailedSession.sessionId, sessionId);
    QCOMPARE(firstFailedSession.state, RunState::Running);
    QVERIFY(firstFailedSession.lastIterationRunId == firstResult.runId);
    QCOMPARE(firstFailedSession.lastCompletedRunId, firstResult.runId);
    QVERIFY(!engine.isBusy());
    engine.clearModules();
}

void TestRunEngine::testCycleStopsAfterRuntimeFailureWithoutRetry() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance instance;
    instance.id = QStringLiteral("cycle_runtime_failure");
    instance.moduleId = QStringLiteral("CycleRuntimeFailure");
    project.addModule(instance);
    QStringList executionLog;
    TestExecutionModule* failureModule = nullptr;
    QVERIFY(engine.loadProject(&project, [&executionLog, &failureModule](const ModuleInstance& loading) {
        failureModule = new TestExecutionModule(loading.id);
        failureModule->executeResult = false;
        failureModule->errorText = QStringLiteral("simulated runtime failure");
        failureModule->executionLog = &executionLog;
        return failureModule;
    }));

    QSignalSpy finishedSpy(&engine, &RunEngine::runFinished);
    QSignalSpy stoppedSpy(&engine, &RunEngine::cycleStopped);
    RunObservation sessionAtStopped;
    QString sessionId;
    const QMetaObject::Connection inspectStoppedSession = connect(
        &engine, &RunEngine::cycleStopped, &engine,
        [&engine, &sessionId, &sessionAtStopped]() { sessionAtStopped = engine.runObservation(sessionId); },
        Qt::DirectConnection);
    const QMetaObject::Connection concurrentStop = connect(
        &engine, &RunEngine::runFinished, &engine, [&engine](const RunResult&) { engine.stop(); },
        Qt::DirectConnection);
    bool restartedFromStoppedSignal = true;
    const QMetaObject::Connection restartFromStoppedSignal = connect(
        &engine, &RunEngine::cycleStopped, &engine,
        [&engine, &restartedFromStoppedSignal]() {
            restartedFromStoppedSignal = engine.startCycle(nullptr, 1000, false);
        },
        Qt::DirectConnection);
    QVERIFY(engine.startCycle(&sessionId, 5, true, true, false, 3));
    QVERIFY(!sessionId.isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 1000);
    QTest::qWait(100); // 跨越多个 5 ms 周期，确保失败迭代没有重放。

    QCOMPARE(executionLog.size(), 1);
    QVERIFY(failureModule);
    QCOMPARE(failureModule->executeCount, 1);
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(stoppedSpy.count(), 1);
    QVERIFY(sessionAtStopped.finished);
    QVERIFY(!sessionAtStopped.result.success);
    QVERIFY(!restartedFromStoppedSignal);
    QVERIFY(!engine.isCycleMode());
    QVERIFY(!engine.isBusy());
    const RunResult failedRun = qvariant_cast<RunResult>(finishedSpy.at(0).at(0));
    QVERIFY(!failedRun.success);
    const RunObservation observation = engine.runObservation(sessionId);
    QCOMPARE(observation.sessionId, sessionId);
    QVERIFY(observation.finished);
    QVERIFY(!observation.result.success);
    QCOMPARE(observation.maxCycles, 3);
    QCOMPARE(observation.completedCycles, 0);
    QVERIFY(observation.lastSuccessfulRunId.isEmpty());
    QCOMPARE(observation.lastCompletedRunId, failedRun.runId);
    disconnect(concurrentStop);
    disconnect(restartFromStoppedSignal);
    disconnect(inspectStoppedSession);
    engine.clearModules();
}

void TestRunEngine::testBoundedCycleValidationFailureStopsWithoutRetry() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance requiredInput;
    requiredInput.id = QStringLiteral("bounded_cycle_missing_input");
    requiredInput.moduleId = QStringLiteral("com.deeplux.test.typed.target");
    project.addModule(requiredInput);
    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) {
        return new TypedPortModule(instance.id, DataType::Number, false);
    }));

    QSignalSpy finishedSpy(&engine, &RunEngine::runFinished);
    QSignalSpy stoppedSpy(&engine, &RunEngine::cycleStopped);
    QString sessionId;
    RunObservation sessionAtStopped;
    const QMetaObject::Connection inspectStoppedSession = connect(
        &engine, &RunEngine::cycleStopped, &engine,
        [&engine, &sessionId, &sessionAtStopped]() { sessionAtStopped = engine.runObservation(sessionId); },
        Qt::DirectConnection);

    QVERIFY(engine.startCycle(&sessionId, 1, true, true, false, 3));
    QVERIFY(!sessionId.isEmpty());
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(stoppedSpy.count(), 1);
    QVERIFY(sessionAtStopped.finished);
    QCOMPARE(sessionAtStopped.maxCycles, 3);
    QCOMPARE(sessionAtStopped.completedCycles, 0);
    QCOMPARE(sessionAtStopped.state, RunState::Idle);
    QVERIFY(!sessionAtStopped.result.success);
    QVERIFY(!sessionAtStopped.lastCompletedRunId.isEmpty());
    QTest::qWait(100);
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(stoppedSpy.count(), 1);

    disconnect(inspectStoppedSession);
    engine.clearModules();
}

void TestRunEngine::testBoundedCycleStopPreservesCompletedCountWithoutRetry() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance instance;
    instance.id = QStringLiteral("bounded_cycle_stop");
    instance.moduleId = QStringLiteral("BoundedCycleStop");
    project.addModule(instance);
    TestExecutionModule* boundedModule = nullptr;
    QVERIFY(engine.loadProject(&project, [&boundedModule](const ModuleInstance& loading) {
        boundedModule = new TestExecutionModule(loading.id);
        return boundedModule;
    }));

    QString sessionId;
    QSignalSpy finishedSpy(&engine, &RunEngine::runFinished);
    QSignalSpy stoppedSpy(&engine, &RunEngine::cycleStopped);
    QJsonObject sessionAtStop;
    const QMetaObject::Connection stopAfterFirstTick = connect(
        &engine, &RunEngine::runFinished, &engine, [&engine, &sessionId](const RunResult&) { engine.stop(); },
        Qt::DirectConnection);
    const QMetaObject::Connection inspectStoppedSession = connect(
        &engine, &RunEngine::cycleStopped, &engine,
        [&engine, &sessionAtStop, &sessionId]() {
            const RunObservation observation = engine.runObservation(sessionId);
            sessionAtStop = QJsonObject{{QStringLiteral("finished"), observation.finished},
                                        {QStringLiteral("state"), static_cast<int>(observation.state)},
                                        {QStringLiteral("maxCycles"), observation.maxCycles},
                                        {QStringLiteral("completedCycles"), observation.completedCycles},
                                        {QStringLiteral("errorCode"), observation.result.errorCode},
                                        {QStringLiteral("success"), observation.result.success},
                                        {QStringLiteral("lastCompletedRunId"), observation.lastCompletedRunId},
                                        {QStringLiteral("lastSuccessfulRunId"), observation.lastSuccessfulRunId}};
        },
        Qt::DirectConnection);

    QVERIFY(engine.startCycle(&sessionId, 1, true, true, false, 5));
    QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 1000);
    QTest::qWait(100);
    QVERIFY(boundedModule);
    QCOMPARE(boundedModule->executeCount, 1);
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(stoppedSpy.count(), 1);
    QVERIFY(sessionAtStop.value(QStringLiteral("finished")).toBool());
    QCOMPARE(sessionAtStop.value(QStringLiteral("state")).toInt(), static_cast<int>(RunState::Stopped));
    QCOMPARE(sessionAtStop.value(QStringLiteral("errorCode")).toInt(), static_cast<int>(ExecError::Cancelled));
    QVERIFY(!sessionAtStop.value(QStringLiteral("success")).toBool());
    QCOMPARE(sessionAtStop.value(QStringLiteral("maxCycles")).toInt(), 5);
    QCOMPARE(sessionAtStop.value(QStringLiteral("completedCycles")).toInt(), 1);
    QCOMPARE(sessionAtStop.value(QStringLiteral("lastCompletedRunId")).toString(),
             sessionAtStop.value(QStringLiteral("lastSuccessfulRunId")).toString());

    disconnect(stopAfterFirstTick);
    disconnect(inspectStoppedSession);
    engine.clearModules();
}

void TestRunEngine::testCycleBreakpointResumeKeepsCycleMode() {
    // 阶6 八轮（P1-2）：循环流程命中断点后恢复，仍保持 RunCycle（不退化为单次）。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = QStringLiteral("A");
    a.moduleId = QStringLiteral("A");
    a.breakpoint = true;
    ModuleInstance b;
    b.id = QStringLiteral("B");
    b.moduleId = QStringLiteral("B");
    project.addModule(a);
    project.addModule(b);
    ModuleConnection control;
    control.fromModuleId = QStringLiteral("A");
    control.toModuleId = QStringLiteral("B");
    control.fromPort = QStringLiteral("next");
    control.toPort = QStringLiteral("control");
    control.edgeType = QStringLiteral("control");
    project.addConnection(control);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));

    engine.start(); // cycle
    QTRY_VERIFY(engine.isPausedAtBreakpoint());
    QCOMPARE(engine.runMode(), RunMode::RunCycle);

    engine.resume();
    QCOMPARE(engine.runMode(), RunMode::RunCycle); // 恢复后仍为循环模式
    QTRY_VERIFY(log.contains(QStringLiteral("B")));
    QCOMPARE(engine.runMode(), RunMode::RunCycle);
    QVERIFY2(engine.state() == RunState::Running, "cycle must remain active after resume");
    engine.stop();
    engine.clearModules();
}

void TestRunEngine::testValidationAbortThenNextRunNotBlocked() {
    // 阶6 八轮：校验失败的原子收尾不得阻塞/覆盖下一轮启动。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project bad;
    ModuleInstance req;
    req.id = QStringLiteral("req");
    req.moduleId = QStringLiteral("req");
    bad.addModule(req); // 必需输入 point1 未连接 → validateFlow 失败
    QVERIFY(
        engine.loadProject(&bad, [](const ModuleInstance& instance) { return new RequiredInputModule(instance.id); }));
    engine.runOnce(); // 校验失败 → finalizeAbortedRun
    QVERIFY2(!engine.isBusy(), "aborted run must release lease");
    QCOMPARE(engine.state(), RunState::Idle);

    engine.clearModules();
    Project good;
    ModuleInstance t;
    t.id = QStringLiteral("T");
    t.moduleId = QStringLiteral("T");
    good.addModule(t);
    QStringList log;
    QVERIFY(engine.loadProject(&good, [&log](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));
    engine.runOnce();
    QVERIFY2(log.contains(QStringLiteral("T")), "next run must execute after aborted run");
    QCOMPARE(engine.state(), RunState::Idle);
    engine.clearModules();
}

void TestRunEngine::testStopDuringMaintenanceClearsStepState() {
    // 阶6 八轮（P2-6）：维护期间 stop 的单步清理在 releaseMaintenance 补做，
    // 下一次单步从新工程起点开始（不残留旧 step 状态）。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project p1;
    ModuleInstance m1;
    m1.id = QStringLiteral("M1");
    m1.moduleId = QStringLiteral("M1");
    ModuleInstance m2;
    m2.id = QStringLiteral("M2");
    m2.moduleId = QStringLiteral("M2");
    p1.addModule(m1);
    p1.addModule(m2);
    ModuleConnection control;
    control.fromModuleId = QStringLiteral("M1");
    control.toModuleId = QStringLiteral("M2");
    control.fromPort = QStringLiteral("next");
    control.toPort = QStringLiteral("control");
    control.edgeType = QStringLiteral("control");
    p1.addConnection(control);
    QStringList log1;
    QVERIFY(engine.loadProject(&p1, [&log1](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log1;
        return module;
    }));
    QVERIFY(engine.stepOnce()); // 执行 M1，step 状态指向 M2
    QVERIFY(log1.contains(QStringLiteral("M1")));
    QVERIFY(!log1.contains(QStringLiteral("M2")));

    Project p2;
    ModuleInstance s;
    s.id = QStringLiteral("S");
    s.moduleId = QStringLiteral("S");
    p2.addModule(s);
    QSemaphore factoryEntered;
    QSemaphore factoryRelease;
    bool loaded = false;
    QStringList log2;
    std::thread loader([&]() {
        loaded = engine.loadProject(&p2, [&](const ModuleInstance& instance) {
            factoryEntered.release();
            while (!factoryRelease.tryAcquire(1, 10)) {
            }
            auto* module = new TestExecutionModule(instance.id);
            module->executionLog = &log2;
            return module;
        });
    });
    QVERIFY(factoryEntered.tryAcquire(1, 5000));
    engine.stop(); // 维护期间停止
    factoryRelease.release();
    loader.join();
    QVERIFY(loaded);

    QVERIFY(engine.stepOnce()); // step 状态应已清除 → 从新工程起点 S 开始
    QVERIFY2(log2.contains(QStringLiteral("S")), "step must restart from new project start");
    engine.clearModules();
}

void TestRunEngine::testConsecutiveStepsShareRunIdAndIncrementFrameId() {
    // 阶6 九轮（P1-1）：同一流程连续单步共享同一 runId、frameId 递增；
    // RunIntent::Step 的 fresh 仅首步为 true，不每步重置上下文。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance m1;
    m1.id = QStringLiteral("M1");
    m1.moduleId = QStringLiteral("M1");
    ModuleInstance m2;
    m2.id = QStringLiteral("M2");
    m2.moduleId = QStringLiteral("M2");
    project.addModule(m1);
    project.addModule(m2);
    ModuleConnection control;
    control.fromModuleId = QStringLiteral("M1");
    control.toModuleId = QStringLiteral("M2");
    control.fromPort = QStringLiteral("next");
    control.toPort = QStringLiteral("control");
    control.edgeType = QStringLiteral("control");
    project.addConnection(control);

    QMutex mutex;
    QStringList runIds;
    QList<qint64> frames;
    QVERIFY(engine.loadProject(&project, [&](const ModuleInstance& instance) {
        return new RunIdRecordingModule(instance.id, &mutex, &runIds, &frames);
    }));

    QVERIFY(engine.stepOnce()); // 首步：M1，fresh 重置上下文
    QVERIFY(engine.stepOnce()); // 次步：M2，共享 runId

    QMutexLocker locker(&mutex);
    QCOMPARE(runIds.size(), 2);
    QCOMPARE(frames.size(), 2);
    QCOMPARE(runIds.at(0), runIds.at(1));     // 同一流程连续单步同 runId
    QCOMPARE(frames.at(1), frames.at(0) + 1); // frameId 递增
    engine.clearModules();
}

void TestRunEngine::testValidateFlowReportsMissingRequiredInput() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    auto source = std::make_unique<TypedPortModule>("src", DataType::Point2D, true);
    auto consumer = std::make_unique<TypedPortModule>("consumer", DataType::Point2D, false);
    ClearEngineModulesOnExit clearOnExit{engine};

    source->initialize();
    consumer->initialize();
    engine.addModule(source.get());
    engine.addModule(consumer.get());

    // 无连接：consumer 必需输入 value 无上游 → 预检报错
    Project empty;
    QString err;
    QVERIFY(engine.buildExecutionOrder(&empty, err));
    QStringList problems = engine.validateFlow();
    QVERIFY2(!problems.isEmpty(), "expected pre-run error for missing required input");
    QVERIFY(problems.join("; ").contains("consumer"));
    QSignalSpy finishedSpy(&engine, &RunEngine::runFinished);
    QString rejectedRunId;
    QVERIFY(engine.runOnceAsync(&rejectedRunId));
    QTRY_COMPARE(finishedSpy.count(), 1);
    const RunResult rejected = finishedSpy.at(0).at(0).value<RunResult>();
    QCOMPARE(rejected.runId, rejectedRunId);
    QCOMPARE(rejected.failedModule, QStringLiteral("consumer"));
    QCOMPARE(rejected.failedPort, QStringLiteral("value"));
    QVERIFY(rejected.diagnostics.contains(QStringLiteral("consumer")));

    // 有名称匹配的连接 src.value->consumer.value：预检通过。
    Project linked;
    ModuleInstance s;
    s.id = "src";
    s.moduleId = "src";
    ModuleInstance c;
    c.id = "consumer";
    c.moduleId = "consumer";
    linked.addModule(s);
    linked.addModule(c);
    ModuleConnection conn;
    conn.fromModuleId = "src";
    conn.toModuleId = "consumer";
    conn.fromPort = "value";
    conn.toPort = "value";
    linked.addConnection(conn);
    QString err2;
    QVERIFY(engine.buildExecutionOrder(&linked, err2));
    QVERIFY2(engine.validateFlow().isEmpty(), "expected no pre-run error when connected");

    engine.clearModules();
}

void TestRunEngine::testSkippedBranchEmitsSkippedNotFailed() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    QStringList skipped;
    QMetaObject::Connection conn =
        connect(&engine, &RunEngine::moduleSkipped, [&](const QString& name) { skipped.append(name); });

    QStringList executionLog;
    auto* condition = new TestExecutionModule(QStringLiteral("While"));
    condition->controlType = ControlFlowType::While;
    condition->controlResultKey = QStringLiteral("while_result");
    condition->controlResult = false;
    condition->executionLog = &executionLog;
    auto* body = new TestExecutionModule(QStringLiteral("Body"));
    body->executionLog = &executionLog;
    auto* end = new TestExecutionModule(QStringLiteral("WhileEnd"));
    end->controlType = ControlFlowType::WhileEnd;
    auto* after = new TestExecutionModule(QStringLiteral("After"));
    after->executionLog = &executionLog;
    for (TestExecutionModule* m : {condition, body, end, after}) {
        m->initialize();
        engine.addModule(m);
    }

    engine.runOnce();

    // 未激活分支（Body/WhileEnd）应发射 Skipped，且未执行
    QVERIFY2(skipped.contains(QStringLiteral("Body")), qPrintable(skipped.join(",")));
    QVERIFY(!executionLog.contains(QStringLiteral("Body")));

    disconnect(conn);
    engine.clearModules();
    delete condition;
    delete body;
    delete end;
    delete after;
}

void TestRunEngine::testBreakpointRestoredOnLoad() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = "a";
    a.moduleId = "a";
    a.breakpoint = true;
    project.addModule(a);

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) { return new TestExecutionModule(inst.id); }));
    QVERIFY(engine.hasBreakpoint(QStringLiteral("a")));

    engine.clearModules();
}

void TestRunEngine::testDisabledModuleBypassesImage() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    QStringList skipped;
    QMetaObject::Connection conn =
        connect(&engine, &RunEngine::moduleSkipped, [&](const QString& n) { skipped.append(n); });

    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    b.enabled = false;
    ModuleInstance c;
    c.id = "C";
    c.moduleId = "C";
    project.addModule(a);
    project.addModule(b);
    project.addModule(c);
    ModuleConnection e1;
    e1.fromModuleId = "A";
    e1.toModuleId = "B";
    project.addConnection(e1);
    ModuleConnection e2;
    e2.fromModuleId = "B";
    e2.toModuleId = "C";
    project.addConnection(e2);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) {
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        m->outputTag = inst.id;
        return m;
    }));
    engine.runOnce();

    // B 禁用：被跳过，不执行；C 通过旁路收到 A 的输出
    QVERIFY(skipped.contains(QStringLiteral("B")));
    QVERIFY(!log.contains(QStringLiteral("B")));
    auto* downstream = qobject_cast<TestExecutionModule*>(engine.getModule(QStringLiteral("C")));
    QVERIFY(downstream != nullptr);
    QCOMPARE(downstream->receivedTag, QStringLiteral("A"));

    disconnect(conn);
    engine.clearModules();
}

void TestRunEngine::testDisabledDependedNodePreRunFail() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = "src";
    a.moduleId = "src";
    ModuleInstance b;
    b.id = "dis";
    b.moduleId = "dis";
    b.enabled = false;
    ModuleInstance c;
    c.id = "consumer";
    c.moduleId = "consumer";
    project.addModule(a);
    project.addModule(b);
    project.addModule(c);
    ModuleConnection e1;
    e1.fromModuleId = "src";
    e1.toModuleId = "dis";
    e1.fromPort = "value";
    e1.toPort = "value";
    project.addConnection(e1);
    ModuleConnection e2;
    e2.fromModuleId = "dis";
    e2.toModuleId = "consumer";
    e2.fromPort = "distance";
    e2.toPort = "distance";
    project.addConnection(e2);

    // dis 禁用且输出 distance(非 image, 不在其输入中)无法旁路，被 consumer 依赖 → 预检失败
    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == QLatin1String("src"))
            return new PortPairModule(inst.id, QString(), DataType::Any, "value", DataType::Point2D);
        if (inst.id == QLatin1String("dis"))
            return new PortPairModule(inst.id, "value", DataType::Point2D, "distance", DataType::Number);
        return new PortPairModule(inst.id, "distance", DataType::Number, QString(), DataType::Any);
    }));
    QStringList problems = engine.validateFlow();
    QVERIFY2(!problems.isEmpty(), "expected pre-run error for disabled non-bypassable node");
    QVERIFY(problems.join(";").contains("dis"));

    engine.clearModules();
}

void TestRunEngine::testStepOnceSkipsDisabledModule() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    b.enabled = false;
    ModuleInstance c;
    c.id = "C";
    c.moduleId = "C";
    project.addModule(a);
    project.addModule(b);
    project.addModule(c);
    ModuleConnection e1;
    e1.fromModuleId = "A";
    e1.toModuleId = "B";
    project.addConnection(e1);
    ModuleConnection e2;
    e2.fromModuleId = "B";
    e2.toModuleId = "C";
    project.addConnection(e2);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) {
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        m->outputTag = inst.id;
        return m;
    }));

    // 单步 1: A 执行
    QVERIFY(engine.stepOnce());
    // 单步 2: B 禁用 → 旁路跳过，推进到 C
    QVERIFY(engine.stepOnce());
    // 单步 3: C 执行
    QVERIFY(engine.stepOnce());

    QVERIFY(log.contains("A"));
    QVERIFY(!log.contains("B")); // 禁用不执行
    QVERIFY(log.contains("C"));

    engine.clearModules();
}

void TestRunEngine::testDisabledBypassCollectsByToPort() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = "src";
    s.moduleId = "src";
    ModuleInstance d;
    d.id = "dis";
    d.moduleId = "dis";
    d.enabled = false;
    ModuleInstance c;
    c.id = "consumer";
    c.moduleId = "consumer";
    project.addModule(s);
    project.addModule(d);
    project.addModule(c);
    // 上游输出 value → 禁用节点输入 in（重命名），禁用输出 in → consumer
    ModuleConnection e1;
    e1.fromModuleId = "src";
    e1.toModuleId = "dis";
    e1.fromPort = "value";
    e1.toPort = "in";
    project.addConnection(e1);
    ModuleConnection e2;
    e2.fromModuleId = "dis";
    e2.toModuleId = "consumer";
    e2.fromPort = "in";
    e2.toPort = "in";
    project.addConnection(e2);

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == QLatin1String("src"))
            return new PortPairModule(inst.id, QString(), DataType::Any, "value", DataType::Number);
        if (inst.id == QLatin1String("dis"))
            return new PortPairModule(inst.id, "in", DataType::Number, "in", DataType::Number);
        return new PortPairModule(inst.id, "in", DataType::Number, QString(), DataType::Any);
    }));
    // 重命名端口(value→in)同名 in/in 类型兼容 → 可旁路，预检不应报错
    QVERIFY2(engine.validateFlow().isEmpty(), "renamed-port bypass should be accepted");

    QStringList skipped;
    QMetaObject::Connection sk =
        connect(&engine, &RunEngine::moduleSkipped, [&](const QString& n) { skipped.append(n); });
    engine.clearModules();
    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == QLatin1String("src"))
            return new PortPairModule(inst.id, QString(), DataType::Any, "value", DataType::Number);
        if (inst.id == QLatin1String("dis"))
            return new PortPairModule(inst.id, "in", DataType::Number, "in", DataType::Number);
        return new PortPairModule(inst.id, "in", DataType::Number, QString(), DataType::Any);
    }));
    engine.runOnce();
    // 禁用节点按 toPort 旁路并被跳过，不执行
    QVERIFY2(skipped.contains("dis"), "disabled node should be skipped via toPort bypass");
    disconnect(sk);

    engine.clearModules();
}

void TestRunEngine::testDisabledBypassRejectsTypeIncompatible() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = "src";
    s.moduleId = "src";
    ModuleInstance d;
    d.id = "dis";
    d.moduleId = "dis";
    d.enabled = false;
    ModuleInstance c;
    c.id = "consumer";
    c.moduleId = "consumer";
    project.addModule(s);
    project.addModule(d);
    project.addModule(c);
    ModuleConnection e1;
    e1.fromModuleId = "src";
    e1.toModuleId = "dis";
    e1.fromPort = "value";
    e1.toPort = "value";
    project.addConnection(e1);
    ModuleConnection e2;
    e2.fromModuleId = "dis";
    e2.toModuleId = "consumer";
    e2.fromPort = "value";
    e2.toPort = "value";
    project.addConnection(e2);

    // dis 输入 value=Point2D、输出 value=Number：同名但类型不兼容 → 不可旁路 → 预检报错
    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == QLatin1String("src"))
            return new PortPairModule(inst.id, QString(), DataType::Any, "value", DataType::Point2D);
        if (inst.id == QLatin1String("dis"))
            return new PortPairModule(inst.id, "value", DataType::Point2D, "value", DataType::Number);
        return new PortPairModule(inst.id, "value", DataType::Number, QString(), DataType::Any);
    }));
    QStringList problems = engine.validateFlow();
    QVERIFY2(!problems.isEmpty(), "expected type-incompatible bypass to be rejected");

    engine.clearModules();
}

void TestRunEngine::testBreakpointHitPauseResume() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    a.breakpoint = true; // 断点在 A
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    project.addModule(a);
    project.addModule(b);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) {
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));

    // 断点持久化与删除清理
    QVERIFY(engine.hasBreakpoint(QStringLiteral("A")));
    engine.removeModule(QStringLiteral("A"));
    QVERIFY(!engine.hasBreakpoint(QStringLiteral("A")));

    engine.clearModules();
}

void TestRunEngine::testBreakpointDoesNotBlockRun() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    a.breakpoint = true;
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    project.addModule(a);
    project.addModule(b);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) {
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));

    QSignalSpy hitSpy(&engine, &RunEngine::breakpointHit);
    QSignalSpy finishedSpy(&engine, &RunEngine::runFinished);
    RunResult result{};
    QObject breakpointContext;
    const QMetaObject::Connection resultConnection = connect(&engine, &RunEngine::runFinished, &breakpointContext,
                                                             [&result](const RunResult& value) { result = value; });
    bool signalSawPausedState = false;
    const QMetaObject::Connection breakpointConnection =
        connect(&engine, &RunEngine::breakpointHit, &breakpointContext, [&engine, &signalSawPausedState]() {
            signalSawPausedState = engine.state() == RunState::Paused && engine.isPausedAtBreakpoint();
        });

    // 第一次运行：命中断点 A，暂停（A 尚未执行），runOnce 返回（非阻塞）
    engine.runOnce();
    QCOMPARE(hitSpy.count(), 1);
    QCOMPARE(hitSpy.first().first().toString(), QStringLiteral("A"));
    QVERIFY2(!log.contains("A"), "breakpoint should pause before A executes");
    QVERIFY2(engine.isPausedAtBreakpoint(), "should be paused at breakpoint");
    QCOMPARE(engine.state(), RunState::Paused);
    QVERIFY(signalSawPausedState);
    QCOMPARE(finishedSpy.count(), 0);

    // 继续：恢复执行 A 和 B
    QTest::qWait(200);
    engine.resume();
    QVERIFY(log.contains("A"));
    QVERIFY(log.contains("B"));
    QVERIFY(!engine.isPausedAtBreakpoint());
    QCOMPARE(finishedSpy.count(), 1);
    QVERIFY2(result.elapsedMs < 150, "breakpoint wait time must not be counted as execution time");
    disconnect(resultConnection);
    disconnect(breakpointConnection);

    engine.clearModules();
}

void TestRunEngine::testBreakpointPreservesFailureAcrossResume() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance failing;
    failing.id = QStringLiteral("Failing");
    failing.moduleId = failing.id;
    ModuleInstance paused;
    paused.id = QStringLiteral("Paused");
    paused.moduleId = paused.id;
    paused.breakpoint = true;
    project.addModule(failing);
    project.addModule(paused);

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) {
        auto* module = new TestExecutionModule(inst.id);
        if (inst.id == QStringLiteral("Failing")) {
            module->executeResult = false;
            module->errorText = QStringLiteral("failure before breakpoint");
        }
        return module;
    }));

    QSignalSpy finishedSpy(&engine, &RunEngine::runFinished);
    RunResult result{};
    const QMetaObject::Connection resultConnection =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& value) { result = value; });
    engine.runOnce();
    QVERIFY(engine.isPausedAtBreakpoint());
    QCOMPARE(finishedSpy.count(), 0);

    engine.resume();
    QCOMPARE(finishedSpy.count(), 1);
    QVERIFY(!result.success);
    QCOMPARE(result.errorMessage, QStringLiteral("failure before breakpoint"));
    disconnect(resultConnection);
}

void TestRunEngine::testMultipleBreakpointsCanResumeAndStop() {
    RunEngine& engine = RunEngine::instance();
    Project project;
    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        instance.breakpoint = true;
        project.addModule(instance);
    }

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) {
        auto* module = new TestExecutionModule(inst.id);
        module->executionLog = &log;
        return module;
    }));

    QSignalSpy hitSpy(&engine, &RunEngine::breakpointHit);
    engine.runOnce();
    QCOMPARE(hitSpy.count(), 1);
    QCOMPARE(hitSpy.at(0).first().toString(), QStringLiteral("A"));

    engine.resume();
    QCOMPARE(log, QStringList({QStringLiteral("A")}));
    QCOMPARE(hitSpy.count(), 2);
    QCOMPARE(hitSpy.at(1).first().toString(), QStringLiteral("B"));
    QVERIFY(engine.isPausedAtBreakpoint());

    engine.stop();
    QCOMPARE(engine.state(), RunState::Stopped);
    QVERIFY(!engine.isPausedAtBreakpoint());
    QCOMPARE(log, QStringList({QStringLiteral("A")}));
}

void TestRunEngine::testResumeSnapshotRejectsEarlierPauseEpochWithinSameRun() {
    RunEngine& engine = RunEngine::instance();
    Project project;
    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        instance.breakpoint = true;
        project.addModule(instance);
    }

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));

    engine.runOnce();
    QCOMPARE(engine.state(), RunState::Paused);
    const RunResumeSnapshot pauseA = engine.resumeSnapshot();
    QVERIFY(!pauseA.runId.isEmpty());
    QVERIFY(pauseA.sessionId.isEmpty());
    QCOMPARE(pauseA.state, RunState::Paused);
    QVERIFY(log.isEmpty());

    QVERIFY(engine.resumeExpected(pauseA)); // resumes A and stops at breakpoint B
    QCOMPARE(engine.state(), RunState::Paused);
    QCOMPARE(log, QStringList({QStringLiteral("A")}));
    const RunResumeSnapshot pauseB = engine.resumeSnapshot();
    QCOMPARE(pauseB.runId, pauseA.runId); // same RunOnce
    QVERIFY(pauseB.sessionId.isEmpty());
    QCOMPARE(pauseB.state, RunState::Paused);
    QVERIFY(pauseB.lifecycleGeneration != pauseA.lifecycleGeneration);

    QVERIFY(!engine.resumeExpected(pauseA)); // stale confirmation cannot resume B
    QCOMPARE(engine.state(), RunState::Paused);
    QCOMPARE(log, QStringList({QStringLiteral("A")}));
    engine.stop();
    engine.clearModules();
}

void TestRunEngine::testRemoveModuleClearsTopology() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    project.addModule(a);
    project.addModule(b);
    ModuleConnection e;
    e.fromModuleId = "A";
    e.toModuleId = "B";
    project.addConnection(e);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) {
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));

    // 删除 A 后运行不应报 Module not found，且 B 仍执行
    engine.removeModule(QStringLiteral("A"));
    engine.runOnce();
    QVERIFY(!log.contains("A"));
    QVERIFY(log.contains("B"));

    engine.clearModules();
}

// ---------------------------------------------------------------------------
// 阶段 C: 显式控制边契约测试
// ---------------------------------------------------------------------------

void TestRunEngine::testDataEdgeToControlPortRejected() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = "src";
    s.moduleId = "src";
    ModuleInstance t;
    t.id = "tgt";
    t.moduleId = "tgt";
    project.addModule(s);
    project.addModule(t);
    ModuleConnection c;
    c.fromModuleId = "src";
    c.toModuleId = "tgt";
    c.fromPort = "image";
    c.toPort = "ctrl_in";
    c.edgeType = "data";
    project.addConnection(c);
    QVERIFY2(!engine.loadProject(&project,
                                 [](const ModuleInstance& inst) -> ModuleBase* {
                                     if (inst.id == QLatin1String("src"))
                                         return new ControlPortModule(inst.id, false, false);
                                     return new ControlPortModule(inst.id, false, true);
                                 }),
             "should reject data edge to control port");
    engine.clearModules();
}

void TestRunEngine::testControlEdgeToDataPortRejected() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = "src";
    s.moduleId = "src";
    ModuleInstance t;
    t.id = "tgt";
    t.moduleId = "tgt";
    project.addModule(s);
    project.addModule(t);
    ModuleConnection dataC;
    dataC.fromModuleId = "src";
    dataC.toModuleId = "tgt";
    dataC.fromPort = "image";
    dataC.toPort = "image";
    dataC.edgeType = "data";
    project.addConnection(dataC);
    ModuleConnection c;
    c.fromModuleId = "src";
    c.toModuleId = "tgt";
    c.fromPort = "ctrl_out";
    c.toPort = "image";
    c.edgeType = "control";
    project.addConnection(c);
    QVERIFY2(!engine.loadProject(&project,
                                 [](const ModuleInstance& inst) -> ModuleBase* {
                                     if (inst.id == QLatin1String("src"))
                                         return new ControlPortModule(inst.id, true, false);
                                     return new ControlPortModule(inst.id, false, false);
                                 }),
             "should reject control edge to data port");
    engine.clearModules();
}

void TestRunEngine::testControlEdgeValidAccepted() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = "src";
    s.moduleId = "src";
    ModuleInstance t;
    t.id = "tgt";
    t.moduleId = "tgt";
    project.addModule(s);
    project.addModule(t);
    ModuleConnection dataC;
    dataC.fromModuleId = "src";
    dataC.toModuleId = "tgt";
    dataC.fromPort = "image";
    dataC.toPort = "image";
    dataC.edgeType = "data";
    project.addConnection(dataC);
    ModuleConnection ctrlC;
    ctrlC.fromModuleId = "src";
    ctrlC.toModuleId = "tgt";
    ctrlC.fromPort = "ctrl_out";
    ctrlC.toPort = "ctrl_in";
    ctrlC.edgeType = "control";
    project.addConnection(ctrlC);
    QVERIFY2(engine.loadProject(
                 &project,
                 [](const ModuleInstance& inst) -> ModuleBase* { return new ControlPortModule(inst.id, true, true); }),
             "valid control edge should be accepted");
    engine.clearModules();
}

void TestRunEngine::testImplicitControlPortsAccepted() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = "src";
    s.moduleId = "src";
    ModuleInstance t;
    t.id = "tgt";
    t.moduleId = "tgt";
    project.addModule(s);
    project.addModule(t);
    ModuleConnection dataC;
    dataC.fromModuleId = "src";
    dataC.toModuleId = "tgt";
    dataC.fromPort = "image";
    dataC.toPort = "image";
    project.addConnection(dataC);
    ModuleConnection ctrlC;
    ctrlC.fromModuleId = "src";
    ctrlC.toModuleId = "tgt";
    ctrlC.fromPort = "next";
    ctrlC.toPort = "control";
    ctrlC.edgeType = "control";
    project.addConnection(ctrlC);
    QVERIFY2(engine.loadProject(&project,
                                [](const ModuleInstance& inst) {
                                    auto* m = new TestExecutionModule(inst.id);
                                    m->initialize();
                                    return m;
                                }),
             "implicit control ports should be accepted");
    engine.clearModules();
}

void TestRunEngine::testDuplicateFourTupleRejected() {
    // P1-fix: Project::addConnection 幂等去重，重复四元组不进入模型
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = "src";
    s.moduleId = "src";
    ModuleInstance t;
    t.id = "tgt";
    t.moduleId = "tgt";
    project.addModule(s);
    project.addModule(t);
    ModuleConnection c1;
    c1.fromModuleId = "src";
    c1.toModuleId = "tgt";
    c1.fromPort = "image";
    c1.toPort = "image";
    project.addConnection(c1);
    ModuleConnection c2 = c1;
    project.addConnection(c2); // 幂等——不会重复添加
    QCOMPARE(project.connections().size(), 1);
    QVERIFY2(engine.loadProject(&project,
                                [](const ModuleInstance& inst) {
                                    auto* m = new TestExecutionModule(inst.id);
                                    m->initialize();
                                    return m;
                                }),
             "idempotent duplicate should be accepted (silently dropped at model level)");
    engine.clearModules();
}

void TestRunEngine::testDifferentPortSameNodePairAccepted() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = "src";
    s.moduleId = "src";
    ModuleInstance t;
    t.id = "tgt";
    t.moduleId = "tgt";
    project.addModule(s);
    project.addModule(t);
    ModuleConnection c1;
    c1.fromModuleId = "src";
    c1.toModuleId = "tgt";
    c1.fromPort = "image";
    c1.toPort = "image";
    c1.edgeType = "data";
    project.addConnection(c1);
    ModuleConnection c2;
    c2.fromModuleId = "src";
    c2.toModuleId = "tgt";
    c2.fromPort = "ctrl_out";
    c2.toPort = "ctrl_in";
    c2.edgeType = "control";
    project.addConnection(c2);
    QVERIFY2(engine.loadProject(
                 &project,
                 [](const ModuleInstance& inst) -> ModuleBase* { return new ControlPortModule(inst.id, true, true); }),
             "different-port same-pair should be accepted");
    engine.clearModules();
}

void TestRunEngine::testControlEdgeCycleRejected() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    project.addModule(a);
    project.addModule(b);
    ModuleConnection dataA;
    dataA.fromModuleId = "A";
    dataA.toModuleId = "B";
    dataA.fromPort = "image";
    dataA.toPort = "image";
    dataA.edgeType = "data";
    project.addConnection(dataA);
    ModuleConnection ctrlBack;
    ctrlBack.fromModuleId = "B";
    ctrlBack.toModuleId = "A";
    ctrlBack.fromPort = "next";
    ctrlBack.toPort = "control";
    ctrlBack.edgeType = "control";
    project.addConnection(ctrlBack);
    QVERIFY2(!engine.loadProject(&project,
                                 [](const ModuleInstance& inst) {
                                     auto* m = new TestExecutionModule(inst.id);
                                     m->initialize();
                                     return m;
                                 }),
             "control edge cycle should be rejected");
    engine.clearModules();
}

void TestRunEngine::testNoControlEdgesBehaviorUnchanged() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    QStringList log;
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    project.addModule(a);
    project.addModule(b);
    ModuleConnection c;
    c.fromModuleId = "A";
    c.toModuleId = "B";
    c.fromPort = "image";
    c.toPort = "image";
    c.edgeType = "data";
    project.addConnection(c);
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) {
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));
    engine.runOnce();
    QCOMPARE(log, QStringList({"A", "B"}));
    engine.clearModules();
}

// ---------------------------------------------------------------------------
// 阶段 C 复核(P2): 回归测试
// ---------------------------------------------------------------------------

void TestRunEngine::testIllegalEdgeTypeRejected() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance s;
    s.id = "src";
    s.moduleId = "src";
    ModuleInstance t;
    t.id = "tgt";
    t.moduleId = "tgt";
    project.addModule(s);
    project.addModule(t);
    ModuleConnection c;
    c.fromModuleId = "src";
    c.toModuleId = "tgt";
    c.fromPort = "image";
    c.toPort = "image";
    c.edgeType = "bogus";
    project.addConnection(c);
    QVERIFY2(!engine.loadProject(&project,
                                 [](const ModuleInstance& inst) {
                                     auto* m = new TestExecutionModule(inst.id);
                                     m->initialize();
                                     return m;
                                 }),
             "illegal edgeType should be rejected");
    engine.clearModules();
}

void TestRunEngine::testNoDataEdgeBackwardControlAccepted() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    // 仅有控制边 B.next -> A.control，无数据边
    // A、B 无数据依赖，拓扑序可以是 [A, B] 或 [B, A]
    // 无论哪种顺序，B->A 控制边都不是环（不形成回路）
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    project.addModule(a);
    project.addModule(b);
    ModuleConnection ctrl;
    ctrl.fromModuleId = "B";
    ctrl.toModuleId = "A";
    ctrl.fromPort = "next";
    ctrl.toPort = "control";
    ctrl.edgeType = "control";
    project.addConnection(ctrl);
    QVERIFY2(engine.loadProject(&project,
                                [](const ModuleInstance& inst) {
                                    auto* m = new TestExecutionModule(inst.id);
                                    m->initialize();
                                    return m;
                                }),
             "backward control edge without data edges should be accepted (no cycle)");
    engine.clearModules();
}

void TestRunEngine::testControlSelfLoopRejected() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    // A.next -> A.control：控制自环
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    project.addModule(a);
    ModuleConnection ctrl;
    ctrl.fromModuleId = "A";
    ctrl.toModuleId = "A";
    ctrl.fromPort = "next";
    ctrl.toPort = "control";
    ctrl.edgeType = "control";
    project.addConnection(ctrl);
    QVERIFY2(!engine.loadProject(&project,
                                 [](const ModuleInstance& inst) {
                                     auto* m = new TestExecutionModule(inst.id);
                                     m->initialize();
                                     return m;
                                 }),
             "control self-loop should be rejected");
    engine.clearModules();
}

void TestRunEngine::testEdgeTypeRoundTripPreservesInference() {
    // 缺失 edgeType 的 next->control 连接：toJson 不写 edgeType，
    // fromJson 读回空字符串，引擎应重新推断为 control 而非 data
    ModuleConnection orig;
    orig.fromModuleId = "B";
    orig.toModuleId = "A";
    orig.fromPort = "next";
    orig.toPort = "control";
    // edgeType 为空——引擎应推断为 control

    const QJsonObject json = orig.toJson();
    // toJson 只在 edgeType 非空时写入，因此 JSON 中不应有 edgeType 字段
    QVERIFY2(!json.contains("edgeType"), "toJson should omit empty edgeType");
    QVERIFY2(json.contains("fromPort"), "fromPort should be present");

    ModuleConnection restored = ModuleConnection::fromJson(json);
    QVERIFY2(restored.edgeType.isEmpty(), "fromJson should preserve empty edgeType for engine inference");
    QCOMPARE(restored.fromPort, QString("next"));
    QCOMPARE(restored.toPort, QString("control"));

    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    project.addModule(a);
    project.addModule(b);
    project.addConnection(restored);

    RunEngine& engine = RunEngine::instance();
    QVERIFY2(engine.loadProject(&project, [](const ModuleInstance& inst) { return new TestExecutionModule(inst.id); }),
             "round-tripped next->control edge should be inferred as control");
    engine.clearModules();
}

// ---------------------------------------------------------------------------
// 阶段 D1: 顺序与 If（显式控制图）
// ---------------------------------------------------------------------------

// 带控制输出的 If-like 模块：输出 true/false 控制端口
class IfControlModule : public ModuleBase {
    Q_OBJECT
public:
    bool forceTrue = true;
    QStringList* execLog = nullptr;
    IfControlModule(const QString& name, bool forceTrueBranch) : forceTrue(forceTrueBranch) {
        m_moduleId = QStringLiteral("com.deeplux.test.if.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec t;
        t.id = "true";
        t.displayName = "true";
        t.type = DataType::Boolean;
        t.control = true;
        PortSpec f;
        f.id = "false";
        f.displayName = "false";
        f.type = DataType::Boolean;
        f.control = true;
        PortSpec img;
        img.id = "image";
        img.displayName = "image";
        img.type = DataType::Image2D;
        return {img, t, f};
    }
    ControlFlowType flowControlType() const override {
        return ControlFlowType::Conditional;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        output.setData("if_result", forceTrue);
        if (execLog)
            execLog->append(name());
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

void TestRunEngine::testExplicitControlTrueBranch() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    // If(true) -> true -> BodyTrue ; false -> BodyFalse (skipped)
    Project project;
    ModuleInstance cond;
    cond.id = "cond";
    cond.moduleId = "cond";
    ModuleInstance bt;
    bt.id = "bodyTrue";
    bt.moduleId = "bodyTrue";
    ModuleInstance bf;
    bf.id = "bodyFalse";
    bf.moduleId = "bodyFalse";
    bf.breakpoint = true;
    project.addModule(cond);
    project.addModule(bt);
    project.addModule(bf);
    // 数据边
    ModuleConnection dataCond;
    dataCond.fromModuleId = "cond";
    dataCond.toModuleId = "bodyTrue";
    dataCond.fromPort = "image";
    dataCond.toPort = "image";
    dataCond.edgeType = "data";
    project.addConnection(dataCond);
    ModuleConnection dataCond2;
    dataCond2.fromModuleId = "cond";
    dataCond2.toModuleId = "bodyFalse";
    dataCond2.fromPort = "image";
    dataCond2.toPort = "image";
    dataCond2.edgeType = "data";
    project.addConnection(dataCond2);
    // 控制边
    ModuleConnection ctrlTrue;
    ctrlTrue.fromModuleId = "cond";
    ctrlTrue.toModuleId = "bodyTrue";
    ctrlTrue.fromPort = "true";
    ctrlTrue.toPort = "control";
    ctrlTrue.edgeType = "control";
    project.addConnection(ctrlTrue);
    ModuleConnection ctrlFalse;
    ctrlFalse.fromModuleId = "cond";
    ctrlFalse.toModuleId = "bodyFalse";
    ctrlFalse.fromPort = "false";
    ctrlFalse.toPort = "control";
    ctrlFalse.edgeType = "control";
    project.addConnection(ctrlFalse);

    QStringList log;
    QStringList skipped;
    QSignalSpy hitSpy(&engine, &RunEngine::breakpointHit);
    QMetaObject::Connection skipConn =
        connect(&engine, &RunEngine::moduleSkipped, [&](const QString& n) { skipped.append(n); });
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == QLatin1String("cond")) {
            auto* m = new IfControlModule(inst.id, true);
            m->execLog = &log;
            return m;
        }
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));
    engine.runOnce();
    QVERIFY(log.contains("cond"));
    QVERIFY(log.contains("bodyTrue"));
    QVERIFY(!log.contains("bodyFalse"));
    QVERIFY(skipped.contains("bodyFalse"));
    QCOMPARE(hitSpy.count(), 0);
    QVERIFY(!engine.isPausedAtBreakpoint());
    disconnect(skipConn);
    engine.clearModules();
}

void TestRunEngine::testExplicitControlFalseBranch() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance cond;
    cond.id = "cond";
    cond.moduleId = "cond";
    ModuleInstance bt;
    bt.id = "bodyTrue";
    bt.moduleId = "bodyTrue";
    ModuleInstance bf;
    bf.id = "bodyFalse";
    bf.moduleId = "bodyFalse";
    project.addModule(cond);
    project.addModule(bt);
    project.addModule(bf);
    ModuleConnection dataCond;
    dataCond.fromModuleId = "cond";
    dataCond.toModuleId = "bodyTrue";
    dataCond.fromPort = "image";
    dataCond.toPort = "image";
    dataCond.edgeType = "data";
    project.addConnection(dataCond);
    ModuleConnection dataCond2;
    dataCond2.fromModuleId = "cond";
    dataCond2.toModuleId = "bodyFalse";
    dataCond2.fromPort = "image";
    dataCond2.toPort = "image";
    dataCond2.edgeType = "data";
    project.addConnection(dataCond2);
    ModuleConnection ctrlTrue;
    ctrlTrue.fromModuleId = "cond";
    ctrlTrue.toModuleId = "bodyTrue";
    ctrlTrue.fromPort = "true";
    ctrlTrue.toPort = "control";
    ctrlTrue.edgeType = "control";
    project.addConnection(ctrlTrue);
    ModuleConnection ctrlFalse;
    ctrlFalse.fromModuleId = "cond";
    ctrlFalse.toModuleId = "bodyFalse";
    ctrlFalse.fromPort = "false";
    ctrlFalse.toPort = "control";
    ctrlFalse.edgeType = "control";
    project.addConnection(ctrlFalse);

    QStringList log;
    QStringList skipped;
    QMetaObject::Connection skipConn =
        connect(&engine, &RunEngine::moduleSkipped, [&](const QString& n) { skipped.append(n); });
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == QLatin1String("cond")) {
            auto* m = new IfControlModule(inst.id, false);
            m->execLog = &log;
            return m;
        }
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));
    engine.runOnce();
    QVERIFY(log.contains("cond"));
    QVERIFY(!log.contains("bodyTrue"));
    QVERIFY(log.contains("bodyFalse"));
    QVERIFY(skipped.contains("bodyTrue"));
    disconnect(skipConn);
    engine.clearModules();
}

void TestRunEngine::testExplicitControlSkipsInactiveBranch() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    // Cond(true) -> bodyTrue; bodyFalse should be Skipped not failure
    Project project;
    ModuleInstance cond;
    cond.id = "cond";
    cond.moduleId = "cond";
    ModuleInstance bt;
    bt.id = "bodyTrue";
    bt.moduleId = "bodyTrue";
    ModuleInstance bf;
    bf.id = "bodyFalse";
    bf.moduleId = "bodyFalse";
    project.addModule(cond);
    project.addModule(bt);
    project.addModule(bf);
    ModuleConnection ctrlTrue;
    ctrlTrue.fromModuleId = "cond";
    ctrlTrue.toModuleId = "bodyTrue";
    ctrlTrue.fromPort = "true";
    ctrlTrue.toPort = "control";
    ctrlTrue.edgeType = "control";
    project.addConnection(ctrlTrue);
    ModuleConnection ctrlFalse;
    ctrlFalse.fromModuleId = "cond";
    ctrlFalse.toModuleId = "bodyFalse";
    ctrlFalse.fromPort = "false";
    ctrlFalse.toPort = "control";
    ctrlFalse.edgeType = "control";
    project.addConnection(ctrlFalse);

    QStringList skipped;
    bool finished = false;
    bool runSucceeded = false;
    const QMetaObject::Connection resultConn = connect(&engine, &RunEngine::runFinished, [&](const RunResult& result) {
        finished = true;
        runSucceeded = result.success;
    });
    QMetaObject::Connection skipConn =
        connect(&engine, &RunEngine::moduleSkipped, [&](const QString& n) { skipped.append(n); });
    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == QLatin1String("cond"))
            return new IfControlModule(inst.id, true);
        return new TestExecutionModule(inst.id);
    }));
    engine.runOnce();
    QVERIFY(skipped.contains("bodyFalse"));
    QVERIFY(finished);
    QVERIFY(runSucceeded);
    disconnect(resultConn);
    disconnect(skipConn);
    engine.clearModules();
}

void TestRunEngine::testExplicitControlMergeAfterIf() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    // cond(true) -> bodyTrue -> merge ; cond(false) -> bodyFalse -> merge
    Project project;
    ModuleInstance cond;
    cond.id = "cond";
    cond.moduleId = "cond";
    ModuleInstance bt;
    bt.id = "bodyTrue";
    bt.moduleId = "bodyTrue";
    ModuleInstance bf;
    bf.id = "bodyFalse";
    bf.moduleId = "bodyFalse";
    ModuleInstance merge;
    merge.id = "merge";
    merge.moduleId = "merge";
    project.addModule(cond);
    project.addModule(bt);
    project.addModule(bf);
    project.addModule(merge);
    // 数据边
    ModuleConnection dt;
    dt.fromModuleId = "bodyTrue";
    dt.toModuleId = "merge";
    dt.fromPort = "image";
    dt.toPort = "image";
    dt.edgeType = "data";
    project.addConnection(dt);
    ModuleConnection df;
    df.fromModuleId = "bodyFalse";
    df.toModuleId = "merge";
    df.fromPort = "image";
    df.toPort = "image";
    df.edgeType = "data";
    project.addConnection(df);
    // 控制边
    ModuleConnection ctrlT;
    ctrlT.fromModuleId = "cond";
    ctrlT.toModuleId = "bodyTrue";
    ctrlT.fromPort = "true";
    ctrlT.toPort = "control";
    ctrlT.edgeType = "control";
    project.addConnection(ctrlT);
    ModuleConnection ctrlF;
    ctrlF.fromModuleId = "cond";
    ctrlF.toModuleId = "bodyFalse";
    ctrlF.fromPort = "false";
    ctrlF.toPort = "control";
    ctrlF.edgeType = "control";
    project.addConnection(ctrlF);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == QLatin1String("cond")) {
            auto* m = new IfControlModule(inst.id, true);
            m->execLog = &log;
            return m;
        }
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));
    engine.runOnce();
    QVERIFY(log.contains("cond"));
    QVERIFY(log.contains("bodyTrue"));
    QVERIFY(log.contains("merge"));
    QVERIFY(!log.contains("bodyFalse"));
    engine.clearModules();
}

void TestRunEngine::testExplicitControlStepOnce() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    // cond(true) -> bodyTrue -> after
    Project project;
    ModuleInstance cond;
    cond.id = "cond";
    cond.moduleId = "cond";
    ModuleInstance bt;
    bt.id = "bodyTrue";
    bt.moduleId = "bodyTrue";
    ModuleInstance after;
    after.id = "after";
    after.moduleId = "after";
    project.addModule(cond);
    project.addModule(bt);
    project.addModule(after);
    // 控制边
    ModuleConnection ctrlT;
    ctrlT.fromModuleId = "cond";
    ctrlT.toModuleId = "bodyTrue";
    ctrlT.fromPort = "true";
    ctrlT.toPort = "control";
    ctrlT.edgeType = "control";
    project.addConnection(ctrlT);
    // next -> after (implicit)
    ModuleConnection ctrlAfter;
    ctrlAfter.fromModuleId = "bodyTrue";
    ctrlAfter.toModuleId = "after";
    ctrlAfter.fromPort = "next";
    ctrlAfter.toPort = "control";
    ctrlAfter.edgeType = "control";
    project.addConnection(ctrlAfter);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == QLatin1String("cond")) {
            auto* m = new IfControlModule(inst.id, true);
            m->execLog = &log;
            return m;
        }
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));
    // step 1: cond
    QVERIFY(engine.stepOnce());
    QVERIFY(log.contains("cond"));
    QVERIFY(!log.contains("bodyTrue"));
    // step 2: bodyTrue
    QVERIFY(engine.stepOnce());
    QVERIFY(log.contains("bodyTrue"));
    QVERIFY(!log.contains("after"));
    // step 3: after
    QVERIFY(engine.stepOnce());
    QVERIFY(log.contains("after"));
    engine.clearModules();
}

void TestRunEngine::testExplicitControlBackwardEdgeRunAndStep() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    project.addModule(a);
    project.addModule(b);
    ModuleConnection control;
    control.fromModuleId = "B";
    control.toModuleId = "A";
    control.fromPort = "next";
    control.toPort = "control";
    control.edgeType = "control";
    project.addConnection(control);

    QStringList log;
    const auto load = [&]() {
        return engine.loadProject(&project, [&log](const ModuleInstance& instance) {
            auto* module = new TestExecutionModule(instance.id);
            module->executionLog = &log;
            return module;
        });
    };

    QVERIFY(load());
    engine.runOnce();
    QCOMPARE(log, QStringList({QStringLiteral("B"), QStringLiteral("A")}));

    engine.clearModules();
    log.clear();
    QVERIFY(load());
    QVERIFY(engine.stepOnce());
    QCOMPARE(log, QStringList({QStringLiteral("B")}));
    QVERIFY(engine.stepOnce());
    QCOMPARE(log, QStringList({QStringLiteral("B"), QStringLiteral("A")}));
    engine.clearModules();
}

void TestRunEngine::testExplicitControlBreakpointResume() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    b.breakpoint = true;
    project.addModule(a);
    project.addModule(b);
    ModuleConnection control;
    control.fromModuleId = "A";
    control.toModuleId = "B";
    control.fromPort = "next";
    control.toPort = "control";
    control.edgeType = "control";
    project.addConnection(control);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));
    QSignalSpy hitSpy(&engine, &RunEngine::breakpointHit);

    engine.runOnce();
    QCOMPARE(log, QStringList({QStringLiteral("A")}));
    QCOMPARE(hitSpy.count(), 1);
    QVERIFY(engine.isPausedAtBreakpoint());

    engine.resume();
    QCOMPARE(log, QStringList({QStringLiteral("A"), QStringLiteral("B")}));
    QCOMPARE(hitSpy.count(), 1);
    QVERIFY(!engine.isPausedAtBreakpoint());
    engine.clearModules();
}

void TestRunEngine::testLegacyBreakpointPreservesPipelineData() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    ModuleInstance source;
    source.id = "source";
    source.moduleId = "source";
    ModuleInstance sink;
    sink.id = "sink";
    sink.moduleId = "sink";
    sink.breakpoint = true;
    project.addModule(source);
    project.addModule(sink);

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        if (instance.id == QLatin1String("source"))
            module->outputTag = QStringLiteral("preserved");
        return module;
    }));
    auto* sinkModule = qobject_cast<TestExecutionModule*>(engine.getModule(QStringLiteral("sink")));
    QVERIFY(sinkModule);

    engine.runOnce();
    QVERIFY(engine.isPausedAtBreakpoint());
    engine.resume();
    QCOMPARE(sinkModule->receivedTag, QStringLiteral("preserved"));
    engine.clearModules();
}

// ---------------------------------------------------------------------------
// 阶段 D2: Loop/While/StopWhile（显式控制图）
// ---------------------------------------------------------------------------

class LoopControlModule : public ModuleBase {
    Q_OBJECT
public:
    QStringList* execLog = nullptr;
    int loopCount = 3;
    LoopControlModule(const QString& name, int count) : loopCount(count) {
        m_moduleId = QStringLiteral("com.deeplux.test.loop.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec body;
        body.id = "body";
        body.displayName = "body";
        body.type = DataType::Boolean;
        body.control = true;
        PortSpec done;
        done.id = "done";
        done.displayName = "done";
        done.type = DataType::Boolean;
        done.control = true;
        PortSpec img;
        img.id = "image";
        img.displayName = "image";
        img.type = DataType::Image2D;
        return {img, body, done};
    }
    ControlFlowType flowControlType() const override {
        return ControlFlowType::Loop;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        if (execLog)
            execLog->append(name());
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class WhileControlModule : public ModuleBase {
    Q_OBJECT
public:
    QStringList* execLog = nullptr;
    bool forceTrue = true;
    WhileControlModule(const QString& name, bool forceTrueBranch) : forceTrue(forceTrueBranch) {
        m_moduleId = QStringLiteral("com.deeplux.test.while.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec body;
        body.id = "body";
        body.displayName = "body";
        body.type = DataType::Boolean;
        body.control = true;
        PortSpec done;
        done.id = "done";
        done.displayName = "done";
        done.type = DataType::Boolean;
        done.control = true;
        PortSpec img;
        img.id = "image";
        img.displayName = "image";
        img.type = DataType::Image2D;
        return {img, body, done};
    }
    ControlFlowType flowControlType() const override {
        return ControlFlowType::While;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        output.setData("while_result", forceTrue);
        if (execLog)
            execLog->append(name());
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class StopWhileControlModule : public ModuleBase {
    Q_OBJECT
public:
    QStringList* execLog = nullptr;
    StopWhileControlModule(const QString& name) {
        m_moduleId = QStringLiteral("com.deeplux.test.stopwhile.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec stop;
        stop.id = "stop";
        stop.displayName = "stop";
        stop.type = DataType::Boolean;
        stop.control = true;
        PortSpec img;
        img.id = "image";
        img.displayName = "image";
        img.type = DataType::Image2D;
        return {img, stop};
    }
    ControlFlowType flowControlType() const override {
        return ControlFlowType::StopLoop;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        if (execLog)
            execLog->append(name());
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class NumberFlowModule : public ModuleBase {
public:
    NumberFlowModule(const QString& name, const QStringList& inputs = {}, const QString& output = QString(),
                     bool inputsRequired = true, QStringList* observations = nullptr, double outputValue = 1.0)
        : m_inputs(inputs), m_output(output), m_inputsRequired(inputsRequired), m_observations(observations),
          m_outputValue(outputValue) {
        m_moduleId = QStringLiteral("com.deeplux.test.number.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        setPorts(inputPorts(), outputPorts());
    }

    QList<PortSpec> inputPorts() const override {
        QList<PortSpec> ports;
        for (const QString& id : m_inputs) {
            PortSpec port;
            port.id = id;
            port.displayName = id;
            port.type = DataType::Number;
            port.required = m_inputsRequired;
            ports.append(port);
        }
        return ports;
    }

    QList<PortSpec> outputPorts() const override {
        if (m_output.isEmpty())
            return {};
        PortSpec port;
        port.id = m_output;
        port.displayName = m_output;
        port.type = DataType::Number;
        return {port};
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        if (m_observations) {
            QString presence;
            for (const QString& id : m_inputs)
                presence.append(input.hasData(id) ? QLatin1Char('1') : QLatin1Char('0'));
            m_observations->append(presence);
        }
        if (!m_output.isEmpty())
            output.setData(m_output, m_outputValue);
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    QStringList m_inputs;
    QString m_output;
    bool m_inputsRequired;
    QStringList* m_observations;
    double m_outputValue;
};

class AlternatingConditionModule : public ModuleBase {
public:
    explicit AlternatingConditionModule(const QString& name) {
        m_moduleId = QStringLiteral("com.deeplux.test.alternating.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        setPorts({}, outputPorts());
    }

    QList<PortSpec> outputPorts() const override {
        PortSpec truePort;
        truePort.id = QStringLiteral("true");
        truePort.displayName = QStringLiteral("true");
        truePort.type = DataType::Boolean;
        truePort.control = true;
        PortSpec falsePort = truePort;
        falsePort.id = QStringLiteral("false");
        falsePort.displayName = QStringLiteral("false");
        return {truePort, falsePort};
    }

    ControlFlowType flowControlType() const override {
        return ControlFlowType::Conditional;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        output.setData(QStringLiteral("if_result"), m_iteration++ == 0);
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    int m_iteration = 0;
};

static ModuleConnection controlConnection(const QString& from, const QString& port, const QString& to,
                                          const QString& toPort = QStringLiteral("control")) {
    ModuleConnection connection;
    connection.fromModuleId = from;
    connection.fromPort = port;
    connection.toModuleId = to;
    connection.toPort = toPort;
    connection.edgeType = QStringLiteral("control");
    return connection;
}

static ModuleConnection dataConnection(const QString& from, const QString& fromPort, const QString& to,
                                       const QString& toPort) {
    ModuleConnection connection;
    connection.fromModuleId = from;
    connection.fromPort = fromPort;
    connection.toModuleId = to;
    connection.toPort = toPort;
    connection.edgeType = QStringLiteral("data");
    return connection;
}

void TestRunEngine::testExplicitDataFanInWaitsForAllInputs() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("D"), QStringLiteral("C")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        project.addModule(instance);
    }
    project.addConnection(dataConnection("A", "a", "C", "a"));
    project.addConnection(dataConnection("B", "b", "D", "b"));
    project.addConnection(dataConnection("D", "d", "C", "d"));
    project.addConnection(controlConnection("A", "next", "C"));
    project.addConnection(controlConnection("B", "next", "D"));
    project.addConnection(controlConnection("D", "next", "C"));

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("A"))
            return new NumberFlowModule(instance.id, {}, QStringLiteral("a"));
        if (instance.id == QLatin1String("B"))
            return new NumberFlowModule(instance.id, {}, QStringLiteral("b"));
        if (instance.id == QLatin1String("D"))
            return new NumberFlowModule(instance.id, {QStringLiteral("b")}, QStringLiteral("d"));
        return new NumberFlowModule(instance.id, {QStringLiteral("a"), QStringLiteral("d")});
    }));

    QObject signalContext;
    QStringList executionOrder;
    connect(&engine, &RunEngine::moduleStarted, &signalContext,
            [&executionOrder](const QString& moduleName) { executionOrder.append(moduleName); });
    engine.runOnce();

    QCOMPARE(executionOrder, QStringList({"A", "B", "D", "C"}));
    engine.clearModules();
}

void TestRunEngine::testExplicitFailureDoesNotActivateSuccessor() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("Fail"), QStringLiteral("Next")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("Fail", "next", "Next"));

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) {
        auto* module = new TestExecutionModule(instance.id);
        module->executeResult = instance.id != QLatin1String("Fail");
        return module;
    }));

    QObject signalContext;
    QStringList executionOrder;
    QStringList skipped;
    RunResult result;
    connect(&engine, &RunEngine::moduleStarted, &signalContext,
            [&executionOrder](const QString& moduleName) { executionOrder.append(moduleName); });
    connect(&engine, &RunEngine::moduleSkipped, &signalContext,
            [&skipped](const QString& moduleName) { skipped.append(moduleName); });
    connect(&engine, &RunEngine::runFinished, &signalContext,
            [&result](const RunResult& runResult) { result = runResult; });
    engine.runOnce();

    QCOMPARE(executionOrder, QStringList({"Fail"}));
    QVERIFY(skipped.contains(QStringLiteral("Next")));
    QVERIFY(!result.success);
    engine.clearModules();
}

void TestRunEngine::testExplicitLoopClearsInactiveBranchOutputs() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("Loop"), QStringLiteral("Cond"), QStringLiteral("True"),
                              QStringLiteral("False"), QStringLiteral("Merge"), QStringLiteral("After")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        if (id == QLatin1String("Loop"))
            instance.params[QStringLiteral("loopCount")] = 2;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("Loop", "body", "Cond"));
    project.addConnection(controlConnection("Cond", "true", "True"));
    project.addConnection(controlConnection("Cond", "false", "False"));
    project.addConnection(controlConnection("True", "next", "Merge"));
    project.addConnection(controlConnection("False", "next", "Merge"));
    project.addConnection(controlConnection("Merge", "next", "Loop"));
    project.addConnection(controlConnection("Loop", "done", "After"));
    project.addConnection(dataConnection("True", "value", "Merge", "trueValue"));
    project.addConnection(dataConnection("False", "value", "Merge", "falseValue"));

    QStringList observations;
    QVERIFY(engine.loadProject(&project, [&observations](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("Loop"))
            return new LoopControlModule(instance.id, 2);
        if (instance.id == QLatin1String("Cond"))
            return new AlternatingConditionModule(instance.id);
        if (instance.id == QLatin1String("True") || instance.id == QLatin1String("False"))
            return new NumberFlowModule(instance.id, {}, QStringLiteral("value"));
        if (instance.id == QLatin1String("Merge")) {
            return new NumberFlowModule(instance.id, {QStringLiteral("trueValue"), QStringLiteral("falseValue")},
                                        QString(), false, &observations);
        }
        return new TestExecutionModule(instance.id);
    }));

    engine.runOnce();

    QCOMPARE(observations, QStringList({"10", "01"}));
    engine.clearModules();
}

// 同步路径回归专用控制流模块：sync 对控制边做端口声明校验（loadProject 不校验），
// 故显式声明控制输入/输出端口；独立建类，不影响共享测试模块的既有行为。
class SyncLoopControlModule : public ModuleBase {
    Q_OBJECT
public:
    QStringList* execLog = nullptr;
    explicit SyncLoopControlModule(const QString& name) {
        m_moduleId = QStringLiteral("com.deeplux.test.syncloop.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
    }
    QList<PortSpec> inputPorts() const override {
        PortSpec img;
        img.id = QStringLiteral("image");
        img.displayName = QStringLiteral("image");
        img.type = DataType::Image2D;
        PortSpec ctrl;
        ctrl.id = QStringLiteral("control");
        ctrl.displayName = QStringLiteral("control");
        ctrl.type = DataType::Boolean;
        ctrl.control = true;
        return {img, ctrl};
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec img;
        img.id = QStringLiteral("image");
        img.displayName = QStringLiteral("image");
        img.type = DataType::Image2D;
        PortSpec body;
        body.id = QStringLiteral("body");
        body.displayName = QStringLiteral("body");
        body.type = DataType::Boolean;
        body.control = true;
        PortSpec done;
        done.id = QStringLiteral("done");
        done.displayName = QStringLiteral("done");
        done.type = DataType::Boolean;
        done.control = true;
        return {img, body, done};
    }
    ControlFlowType flowControlType() const override {
        return ControlFlowType::Loop;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        if (execLog)
            execLog->append(name());
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class SyncBranchModule : public TestExecutionModule {
public:
    explicit SyncBranchModule(const QString& name) : TestExecutionModule(name) {}
    QList<PortSpec> inputPorts() const override {
        PortSpec img;
        img.id = QStringLiteral("image");
        img.displayName = QStringLiteral("image");
        img.type = DataType::Image2D;
        PortSpec ctrl;
        ctrl.id = QStringLiteral("control");
        ctrl.displayName = QStringLiteral("control");
        ctrl.type = DataType::Boolean;
        ctrl.control = true;
        return {img, ctrl};
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec img;
        img.id = QStringLiteral("image");
        img.displayName = QStringLiteral("image");
        img.type = DataType::Image2D;
        PortSpec next;
        next.id = QStringLiteral("next");
        next.displayName = QStringLiteral("next");
        next.type = DataType::Boolean;
        next.control = true;
        return {img, next};
    }
};

void TestRunEngine::testLoopIterationThenDownstreamInsertionPreservesStepCursor() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("Loop"), QStringLiteral("Body"), QStringLiteral("After")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        if (id == QLatin1String("Loop"))
            instance.params[QStringLiteral("loopCount")] = 2;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("Loop", "body", "Body"));
    project.addConnection(controlConnection("Body", "next", "Loop"));
    project.addConnection(controlConnection("Loop", "done", "After"));

    QStringList executionLog;
    QVERIFY(engine.loadProject(&project, [&executionLog](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("Loop")) {
            auto* module = new SyncLoopControlModule(instance.id);
            module->execLog = &executionLog;
            return module;
        }
        auto* module = new SyncBranchModule(instance.id);
        module->executionLog = &executionLog;
        return module;
    }));

    // 单步推进：停在第二次 Loop 执行后——此时循环体刚被迭代标记且尚未重跑，
    // 失效标记处于悬挂态（executeModule 会在模块执行时清除标记，错过此时机便观察不到差异）
    int steps = 0;
    while (!(executionLog.count(QStringLiteral("Loop")) >= 2 &&
             executionLog.value(executionLog.size() - 1) == QLatin1String("Loop")) &&
           steps < 12) {
        QVERIFY(engine.stepOnce());
        ++steps;
    }
    QVERIFY2(executionLog.count(QStringLiteral("Loop")) >= 2 &&
                 executionLog.value(executionLog.size() - 1) == QLatin1String("Loop"),
             qPrintable(executionLog.join(QLatin1Char(','))));

    RunEngineTestAccess access(engine);
    // 循环正常迭代不是用户编辑：不得把循环模块标记为单步失效
    const QSet<QString> invalidatedAfterIteration = access.invalidatedInStepForTest();
    QStringList invalidList;
    for (const QString& name : invalidatedAfterIteration)
        invalidList.append(name);
    QVERIFY2(invalidatedAfterIteration.isEmpty(),
             qPrintable(QStringLiteral("loop iteration must not mark modules invalidated: ") +
                        invalidList.join(QLatin1Char(','))));
    const QString cursorBefore = access.stepCurrentModuleNameForTest();
    QVERIFY(!cursorBefore.isEmpty());

    // 中途插入下游节点（数据边 After→Tail；控制边集合保持不变）并增量同步
    ModuleInstance tail;
    tail.id = QStringLiteral("Tail");
    tail.moduleId = QStringLiteral("Tail");
    project.addModule(tail);
    project.addConnection(dataConnection("After", "image", "Tail", "image"));
    QList<ModuleBase*> modules;
    for (const ModuleInstance& instance : project.modules()) {
        ModuleBase* module = nullptr;
        if (instance.id == QLatin1String("Loop")) {
            auto* loopModule = new SyncLoopControlModule(instance.id);
            module = loopModule;
        } else {
            auto* branch = new SyncBranchModule(instance.id);
            module = branch;
        }
        module->setInstanceName(instance.id);
        module->setProperty("deeplux.pluginId", instance.moduleId);
        QVERIFY(module->initialize());
        modules.append(module);
    }
    QString syncError;
    m_syncBorrowedModules += modules; // 先登记：无论 sync 成败，模块都由 cleanup() 统一释放
    QVERIFY2(engine.synchronizeProjectModules(&project, modules, syncError), qPrintable(syncError));

    // 游标与控制状态必须保留（旧行为：循环误标脏 → processedClean=false → 控制态连同游标丢失）
    QVERIFY(!access.stepCurrentModuleNameForTest().isEmpty());
    QCOMPARE(access.stepCurrentModuleNameForTest(), cursorBefore);
    QVERIFY(access.invalidatedInStepForTest().isEmpty());

    engine.clearModules();
}

void TestRunEngine::testFrontInsertionClearsStepPipelineData() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        project.addModule(instance);
    }
    project.addConnection(dataConnection("A", "image", "B", "image"));
    project.addConnection(dataConnection("B", "image", "C", "image"));
    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) -> ModuleBase* {
        auto* module = new TestExecutionModule(instance.id);
        if (instance.id == QLatin1String("A"))
            module->outputTag = QStringLiteral("img"); // 产出真实图像，保证流水线数据非空
        return module;
    }));

    RunEngineTestAccess access(engine);
    QVERIFY(engine.stepOnce()); // A 产出图像
    QVERIFY(engine.stepOnce()); // B 透传
    QVERIFY2(access.stepPipelineDataForTest().isValid(),
             qPrintable(QStringLiteral("pipeline data should be valid before sync")));
    // 游标语义为「下一个待执行模块」，此处只断言已进入单步状态，不锁定具体值
    QVERIFY(!access.stepCurrentModuleNameForTest().isEmpty());

    // 流程最前端插入新节点 X（X→A）
    ModuleInstance front;
    front.id = QStringLiteral("X");
    front.moduleId = QStringLiteral("X");
    project.addModule(front);
    project.addConnection(dataConnection("X", "image", "A", "image"));
    QList<ModuleBase*> modules;
    for (const ModuleInstance& instance : project.modules()) { // 插入序 [A,B,C,X]
        auto* module = new TestExecutionModule(instance.id);
        module->setInstanceName(instance.id);
        module->setProperty("deeplux.pluginId", instance.moduleId);
        QVERIFY(module->initialize());
        modules.append(module);
    }
    QString syncError;
    m_syncBorrowedModules += modules; // 先登记：无论 sync 成败，模块都由 cleanup() 统一释放
    QVERIFY2(engine.synchronizeProjectModules(&project, modules, syncError), qPrintable(syncError));

    // 前端新节点：游标回退到 X，流水线数据清空（旧行为：保留陈旧流水线数据）
    QCOMPARE(access.stepCurrentModuleNameForTest(), QStringLiteral("X"));
    QVERIFY2(!access.stepPipelineDataForTest().isValid(),
             qPrintable(QStringLiteral("front insertion must clear step pipeline data")));

    engine.clearModules();
}

void TestRunEngine::testInvalidatedModuleDisplayFrameNotRestoredAfterSync() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        project.addModule(instance);
    }
    project.addConnection(dataConnection("A", "image", "B", "image"));
    QMutex frameMutex;
    QStringList runSink;
    QVERIFY(engine.loadProject(&project, [&frameMutex, &runSink](const ModuleInstance& instance) -> ModuleBase* {
        // publishDisplayFrame 仅由 IDisplayPort 显示节点驱动；enableSyntheticImage 让 process 产出真实图像
        auto* module = new RunIdRecordingModule(instance.id, &frameMutex, &runSink);
        if (instance.id == QLatin1String("A"))
            module->enableSyntheticImage(true);
        return module;
    }));

    engine.setDisplayCaptureEnabled(true);
    QVERIFY(engine.stepOnce()); // A 产出图像并发布显示帧
    const DisplayFrame frame = engine.latestDisplayFrame(QStringLiteral("main"));
    QVERIFY2(!frame.image.isNull(),
             qPrintable(QStringLiteral("stepping should publish a display frame when capture is enabled")));
    QCOMPARE(frame.moduleId, QStringLiteral("A"));

    // 单步中失效 A（模拟中途改参），随后以未变更的工程增量同步
    engine.invalidateModuleOutput(QStringLiteral("A"));
    QList<ModuleBase*> modules;
    for (const ModuleInstance& instance : project.modules()) {
        ModuleBase* module = nullptr;
        if (instance.id == QLatin1String("A")) {
            auto* displayModule = new RunIdRecordingModule(instance.id, &frameMutex, &runSink);
            module = displayModule;
        } else {
            auto* plain = new TestExecutionModule(instance.id);
            module = plain;
        }
        module->setInstanceName(instance.id);
        module->setProperty("deeplux.pluginId", instance.moduleId);
        QVERIFY(module->initialize());
        modules.append(module);
    }
    QString syncError;
    m_syncBorrowedModules += modules; // 先登记：无论 sync 成败，模块都由 cleanup() 统一释放
    QVERIFY2(engine.synchronizeProjectModules(&project, modules, syncError), qPrintable(syncError));

    // A 的旧帧不得残留（来源失效过滤；同步重建后过滤结果即最终状态）
    const DisplayFrame afterSync = engine.latestDisplayFrame(QStringLiteral("main"));
    QVERIFY2(afterSync.image.isNull(),
             qPrintable(QStringLiteral("invalidated module's display frame must not survive incremental sync")));

    engine.setDisplayCaptureEnabled(false);
    engine.clearModules();
}

void TestRunEngine::testUpstreamDeletionDoesNotReuseStalePipelineData() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        project.addModule(instance);
    }
    project.addConnection(dataConnection("A", "image", "B", "image"));
    project.addConnection(dataConnection("B", "image", "C", "image"));
    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) -> ModuleBase* {
        auto* module = new TestExecutionModule(instance.id);
        if (instance.id == QLatin1String("A"))
            module->outputTag = QStringLiteral("img");
        return module;
    }));

    RunEngineTestAccess access(engine);
    QVERIFY(engine.stepOnce()); // A 产出图像
    QCOMPARE(access.stepCurrentModuleNameForTest(), QStringLiteral("B"));
    QVERIFY2(access.stepPipelineDataForTest().isValid(), "pipeline should hold A's output before deletion");

    // 删除游标 B 的唯一上游（A 及边 A→B），保留 B→C——新执行顺序 [B,C] 非空
    project.removeConnection("A", "B");
    project.removeModule("A");
    QList<ModuleBase*> modules;
    for (const ModuleInstance& instance : project.modules()) {
        auto* module = new TestExecutionModule(instance.id);
        module->setInstanceName(instance.id);
        module->setProperty("deeplux.pluginId", instance.moduleId);
        QVERIFY(module->initialize());
        modules.append(module);
    }
    QString syncError;
    m_syncBorrowedModules += modules; // 先登记：无论 sync 成败，模块都由 cleanup() 统一释放
    QVERIFY2(engine.synchronizeProjectModules(&project, modules, syncError), qPrintable(syncError));

    // 旧行为：复用删除前保存的陈旧流水线数据（A 的输出——A 已不存在）；
    // 修复后：游标无可靠上游，流水线数据置空
    QCOMPARE(access.stepCurrentModuleNameForTest(), QStringLiteral("B"));
    QVERIFY2(!access.stepPipelineDataForTest().isValid(),
             qPrintable(QStringLiteral("upstream deletion must not reuse stale step pipeline data")));

    engine.clearModules();
}

void TestRunEngine::testExplicitWhileStopsAtMaxIterations() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("While"), QStringLiteral("Body"), QStringLiteral("After")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        if (id == QLatin1String("While"))
            instance.params[QStringLiteral("maxIterations")] = 2;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("While", "body", "Body"));
    project.addConnection(controlConnection("Body", "next", "While"));
    project.addConnection(controlConnection("While", "done", "After"));

    QStringList executionLog;
    QVERIFY(engine.loadProject(&project, [&executionLog](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("While")) {
            auto* module = new WhileControlModule(instance.id, true);
            module->execLog = &executionLog;
            return module;
        }
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &executionLog;
        return module;
    }));

    engine.runOnce();

    QCOMPARE(executionLog, QStringList({"While", "Body", "While", "Body", "While", "After"}));
    engine.clearModules();
}

void TestRunEngine::testExplicitLoopStepOnceTraversesIterations() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("Loop"), QStringLiteral("Body"), QStringLiteral("After")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        if (id == QLatin1String("Loop"))
            instance.params[QStringLiteral("loopCount")] = 2;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("Loop", "body", "Body"));
    project.addConnection(controlConnection("Body", "next", "Loop"));
    project.addConnection(controlConnection("Loop", "done", "After"));

    QStringList executionLog;
    QVERIFY(engine.loadProject(&project, [&executionLog](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("Loop")) {
            auto* module = new LoopControlModule(instance.id, 2);
            module->execLog = &executionLog;
            return module;
        }
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &executionLog;
        return module;
    }));

    const QStringList expected = {"Loop", "Body", "Loop", "Body", "Loop", "After"};
    for (int step = 0; step < expected.size(); ++step) {
        QVERIFY(engine.stepOnce());
        QCOMPARE(executionLog, expected.mid(0, step + 1));
    }
    engine.clearModules();
}

void TestRunEngine::testExplicitLoopCancellationStopsRun() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("Loop"), QStringLiteral("Body"), QStringLiteral("After")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        if (id == QLatin1String("Loop"))
            instance.params[QStringLiteral("loopCount")] = 100;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("Loop", "body", "Body"));
    project.addConnection(controlConnection("Body", "next", "Loop"));
    project.addConnection(controlConnection("Loop", "done", "After"));

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("Loop"))
            return new LoopControlModule(instance.id, 100);
        if (instance.id == QLatin1String("Body"))
            return new StopAwareModule;
        return new TestExecutionModule(instance.id);
    }));
    auto* body = qobject_cast<StopAwareModule*>(engine.getModule(QStringLiteral("Body")));
    QVERIFY(body);

    QObject signalContext;
    QStringList executionOrder;
    RunResult result;
    connect(&engine, &RunEngine::moduleStarted, &signalContext,
            [&executionOrder](const QString& moduleName) { executionOrder.append(moduleName); });
    connect(&engine, &RunEngine::runFinished, &signalContext,
            [&result](const RunResult& runResult) { result = runResult; });
    engine.runOnce();

    QCOMPARE(executionOrder, QStringList({"Loop", "Body"}));
    QVERIFY(body->hadCancellationToken);
    QVERIFY(body->sawCancellation);
    QVERIFY(!result.success);
    engine.clearModules();
}

// ---------------------------------------------------------------------------
// 阶段 E1: 多输入聚合测试
// ---------------------------------------------------------------------------

// 多输入聚合模块：两个 Number 上游 -> 聚合为 QVariantList
class MultiInputAggregatorModule : public ModuleBase {
    Q_OBJECT
public:
    QStringList* observedValues = nullptr;
    explicit MultiInputAggregatorModule(const QString& name, QStringList* obs = nullptr) : observedValues(obs) {
        m_moduleId = QStringLiteral("com.deeplux.test.agg.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        PortSpec in;
        in.id = "values";
        in.displayName = "values";
        in.type = DataType::Number;
        in.required = true;
        in.multiple = true;
        PortSpec out;
        out.id = "result";
        out.displayName = "result";
        out.type = DataType::Number;
        setPorts({in}, {out});
    }
    QList<PortSpec> inputPorts() const override {
        PortSpec in;
        in.id = "values";
        in.displayName = "values";
        in.type = DataType::Number;
        in.required = true;
        in.multiple = true;
        return {in};
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec out;
        out.id = "result";
        out.displayName = "result";
        out.type = DataType::Number;
        return {out};
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        if (observedValues) {
            const QVariant v = input.data("values");
            if (v.type() == QVariant::List) {
                const QVariantList list = v.toList();
                QStringList parts;
                for (const QVariant& item : list)
                    parts.append(item.toString());
                observedValues->append(parts.join(","));
            } else {
                observedValues->append(v.toString());
            }
        }
        output.setData("result", 42.0);
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

void TestRunEngine::testMultiInputCollectsOrderedList() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    // A(1) -> C, B(2) -> C, C 聚合 values 端口（multiple=true）
    Project project;
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance c;
    c.id = "C";
    c.moduleId = "C";
    // 就绪顺序为 B、A；连接插入顺序故意为 A、B，验证聚合遵循执行顺序。
    project.addModule(b);
    project.addModule(a);
    project.addModule(c);
    // A -> C.values, B -> C.values（fromPort="val" 非 "image"）
    project.addConnection(dataConnection("A", "val", "C", "values"));
    project.addConnection(dataConnection("B", "val", "C", "values"));

    QStringList observed;
    QVERIFY(engine.loadProject(&project, [&observed](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "C")
            return new MultiInputAggregatorModule("C", &observed);
        return new NumberFlowModule(inst.id, {}, "val", true, nullptr, inst.id == "A" ? 1.0 : 2.0);
    }));

    RunResult result;
    QMetaObject::Connection resultConn =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& r) { result = r; });
    engine.runOnce();
    disconnect(resultConn);

    QVERIFY(result.success);
    QCOMPARE(observed.size(), 1);
    QCOMPARE(observed.first(), QStringLiteral("2,1"));
    engine.clearModules();
}

void TestRunEngine::testMultiInputTypeMismatchFails() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    // A(Image2D via "image") -> C.values(Number, multiple=true) → 类型不匹配
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance c;
    c.id = "C";
    c.moduleId = "C";
    project.addModule(a);
    project.addModule(c);
    // TestExecutionModule 输出 image 端口（Image2D），C 期望 Number
    project.addConnection(dataConnection("A", "image", "C", "values"));

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "C")
            return new MultiInputAggregatorModule("C");
        auto* m = new TestExecutionModule(inst.id);
        m->initialize();
        return m;
    }));

    RunResult result;
    QMetaObject::Connection resultConn =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& r) { result = r; });
    engine.runOnce();
    disconnect(resultConn);
    // 应失败（类型不匹配：TestExecutionModule 输出 Image2D，不是 Number）
    QVERIFY(!result.success);
    engine.clearModules();
}

void TestRunEngine::testMultiInputWaitsForAllUpstreams() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    // A -> C, B -> C(multiple). C 不应在 A 完成前执行
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    ModuleInstance c;
    c.id = "C";
    c.moduleId = "C";
    project.addModule(a);
    project.addModule(b);
    project.addModule(c);
    project.addConnection(dataConnection("A", "val", "C", "values"));
    project.addConnection(dataConnection("B", "val", "C", "values"));

    QStringList observed;
    QVERIFY(engine.loadProject(&project, [&observed](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "C")
            return new MultiInputAggregatorModule("C", &observed);
        return new NumberFlowModule(inst.id, {}, "val");
    }));

    QStringList execLog;
    QMetaObject::Connection logConn =
        connect(&engine, &RunEngine::moduleStarted, this, [&execLog](const QString& name) { execLog.append(name); });
    RunResult result;
    QMetaObject::Connection resultConn =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& r) { result = r; });
    engine.runOnce();
    disconnect(logConn);
    disconnect(resultConn);

    QVERIFY(result.success);
    QVERIFY(execLog.indexOf("A") < execLog.indexOf("C"));
    QVERIFY(execLog.indexOf("B") < execLog.indexOf("C"));
    QCOMPARE(observed.size(), 1);
    QVERIFY(observed.first().split(",").size() == 2);
    engine.clearModules();
}

// 控制汇合 All 策略模块
class ControlJoinAllModule : public ModuleBase {
    Q_OBJECT
public:
    QStringList* execLog = nullptr;
    explicit ControlJoinAllModule(const QString& name, QStringList* log = nullptr) : execLog(log) {
        m_moduleId = QStringLiteral("com.deeplux.test.joinall.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        PortSpec ctrl;
        ctrl.id = "control";
        ctrl.displayName = "control";
        ctrl.type = DataType::Boolean;
        ctrl.control = true;
        ctrl.multiple = true;
        ctrl.joinPolicy = ControlJoinPolicy::All;
        PortSpec out;
        out.id = "image";
        out.displayName = "image";
        out.type = DataType::Image2D;
        setPorts({ctrl}, {out});
    }
    QList<PortSpec> inputPorts() const override {
        PortSpec ctrl;
        ctrl.id = "control";
        ctrl.displayName = "control";
        ctrl.type = DataType::Boolean;
        ctrl.control = true;
        ctrl.multiple = true;
        ctrl.joinPolicy = ControlJoinPolicy::All;
        return {ctrl};
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec out;
        out.id = "image";
        out.displayName = "image";
        out.type = DataType::Image2D;
        return {out};
    }
    ControlFlowType flowControlType() const override {
        return ControlFlowType::Sequential;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        if (execLog)
            execLog->append(name());
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class ControlJoinMixedModule : public ModuleBase {
    Q_OBJECT
public:
    QStringList* execLog = nullptr;
    explicit ControlJoinMixedModule(const QString& name, QStringList* log = nullptr) : execLog(log) {
        m_moduleId = QStringLiteral("com.deeplux.test.joinmixed.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        setPorts(inputPorts(), outputPorts());
    }
    QList<PortSpec> inputPorts() const override {
        PortSpec all;
        all.id = QStringLiteral("all");
        all.displayName = all.id;
        all.type = DataType::Boolean;
        all.control = true;
        all.multiple = true;
        all.joinPolicy = ControlJoinPolicy::All;
        PortSpec any = all;
        any.id = QStringLiteral("any");
        any.displayName = any.id;
        any.joinPolicy = ControlJoinPolicy::Any;
        return {all, any};
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec out;
        out.id = QStringLiteral("image");
        out.displayName = out.id;
        out.type = DataType::Image2D;
        return {out};
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        if (execLog)
            execLog->append(name());
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class ParallelForkModule : public ModuleBase {
    Q_OBJECT
public:
    explicit ParallelForkModule(const QString& name) {
        m_moduleId = QStringLiteral("com.deeplux.test.parallelfork.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        setPorts({}, outputPorts());
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec branch;
        branch.id = QStringLiteral("branch");
        branch.displayName = branch.id;
        branch.type = DataType::Boolean;
        branch.control = true;
        return {branch};
    }
    ControlFlowType flowControlType() const override {
        return ControlFlowType::Parallel;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

void TestRunEngine::testControlJoinAllWaitsForAllSources() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    // A.next -> C.control, B.next -> C.control, C 声明 joinPolicy=All
    // C 不应在两个控制边都触发前执行
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    ModuleInstance c;
    c.id = "C";
    c.moduleId = "C";
    project.addModule(a);
    project.addModule(b);
    project.addModule(c);
    project.addConnection(controlConnection("A", "next", "C"));
    project.addConnection(controlConnection("B", "next", "C"));

    QStringList execLog;
    QVERIFY(engine.loadProject(&project, [&execLog](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "C")
            return new ControlJoinAllModule("C", &execLog);
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &execLog;
        return m;
    }));

    RunResult result;
    QMetaObject::Connection resultConn =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& r) { result = r; });
    engine.runOnce();
    disconnect(resultConn);

    QVERIFY(result.success);
    QVERIFY(execLog.contains("A"));
    QVERIFY(execLog.contains("B"));
    QVERIFY(execLog.contains("C"));
    QVERIFY(execLog.indexOf("A") < execLog.indexOf("C"));
    QVERIFY(execLog.indexOf("B") < execLog.indexOf("C"));
    engine.clearModules();
}

void TestRunEngine::testControlJoinTracksEdgesNotSources() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    ModuleInstance source;
    source.id = QStringLiteral("Source");
    source.moduleId = source.id;
    ModuleInstance join;
    join.id = QStringLiteral("Join");
    join.moduleId = join.id;
    project.addModule(source);
    project.addModule(join);
    project.addConnection(controlConnection("Source", "next", "Join", "allA"));
    project.addConnection(controlConnection("Source", "next", "Join", "allB"));

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("Join")) {
            class TwoAllPortsModule : public ControlJoinMixedModule {
            public:
                using ControlJoinMixedModule::ControlJoinMixedModule;
                QList<PortSpec> inputPorts() const override {
                    QList<PortSpec> ports = ControlJoinMixedModule::inputPorts();
                    ports[0].id = QStringLiteral("allA");
                    ports[0].displayName = ports[0].id;
                    ports[1].id = QStringLiteral("allB");
                    ports[1].displayName = ports[1].id;
                    ports[1].joinPolicy = ControlJoinPolicy::All;
                    return ports;
                }
            };
            return new TwoAllPortsModule(instance.id, &log);
        }
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));

    engine.runOnce();
    QCOMPARE(log, QStringList({QStringLiteral("Source"), QStringLiteral("Join")}));
    engine.clearModules();
}

void TestRunEngine::testControlJoinPoliciesArePerPort() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id :
         {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("Cond"), QStringLiteral("Join")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("A", "next", "Join", "all"));
    project.addConnection(controlConnection("B", "next", "Join", "all"));
    project.addConnection(controlConnection("Cond", "true", "Join", "any"));
    project.addConnection(controlConnection("Cond", "false", "Join", "any"));

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("Join"))
            return new ControlJoinMixedModule(instance.id, &log);
        if (instance.id == QLatin1String("Cond")) {
            auto* module = new IfControlModule(instance.id, true);
            module->execLog = &log;
            return module;
        }
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));

    engine.runOnce();
    QVERIFY(log.contains(QStringLiteral("Join")));
    QVERIFY(log.indexOf(QStringLiteral("A")) < log.indexOf(QStringLiteral("Join")));
    QVERIFY(log.indexOf(QStringLiteral("B")) < log.indexOf(QStringLiteral("Join")));
    QVERIFY(log.indexOf(QStringLiteral("Cond")) < log.indexOf(QStringLiteral("Join")));
    engine.clearModules();
}

// ---------------------------------------------------------------------------
// 阶段 E2: Parallel 接入主循环测试
// ---------------------------------------------------------------------------

struct ParallelBatchBarrier {
    QSemaphore releaseBoth;
    std::atomic<int> entered{0};
    std::atomic<int> completed{0};
    std::atomic<bool> overlapProven{false};
};

class ThreadSafeBarrierModule : public ModuleBase {
    Q_OBJECT
public:
    ThreadSafeBarrierModule(const QString& name, std::shared_ptr<ParallelBatchBarrier> barrier)
        : m_barrier(std::move(barrier)) {
        m_moduleId = QStringLiteral("com.deeplux.test.parallel-barrier.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        setThreadSafe(true);
        PortSpec out;
        out.id = "image";
        out.displayName = "image";
        out.type = DataType::Image2D;
        setPorts({}, {out});
    }

    QList<PortSpec> outputPorts() const override {
        PortSpec out;
        out.id = "image";
        out.displayName = "image";
        out.type = DataType::Image2D;
        return {out};
    }

    ControlFlowType flowControlType() const override {
        return ControlFlowType::Sequential;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        if (m_barrier->entered.fetch_add(1, std::memory_order_acq_rel) + 1 == 2) {
            m_barrier->overlapProven.store(true, std::memory_order_release);
            m_barrier->releaseBoth.release(2);
        }
        if (!m_barrier->releaseBoth.tryAcquire(1, 10000))
            return false;
        m_barrier->completed.fetch_add(1, std::memory_order_relaxed);
        output = input;
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    std::shared_ptr<ParallelBatchBarrier> m_barrier;
};

// 线程安全的 sleep 模块（用于验证并发）
class ThreadSafeSleepModule : public ModuleBase {
    Q_OBJECT
public:
    int sleepMs = 50;
    QStringList* execLog = nullptr;
    bool sawCancellation = false;
    explicit ThreadSafeSleepModule(const QString& name, int ms = 50, QStringList* log = nullptr)
        : sleepMs(ms), execLog(log) {
        m_moduleId = QStringLiteral("com.deeplux.test.sleep.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        setThreadSafe(true);
        PortSpec out;
        out.id = "image";
        out.displayName = "image";
        out.type = DataType::Image2D;
        setPorts({}, {out});
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec out;
        out.id = "image";
        out.displayName = "image";
        out.type = DataType::Image2D;
        return {out};
    }
    ControlFlowType flowControlType() const override {
        return ControlFlowType::Sequential;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        // 协作式取消：分片 sleep，检查取消令牌
        int remaining = sleepMs;
        while (remaining > 0) {
            int chunk = qMin(remaining, 10);
            QThread::msleep(chunk);
            remaining -= chunk;
            auto* tok = cancellationToken();
            if (tok && tok->isCancelledFast()) {
                sawCancellation = true;
                output = input;
                return true;
            }
        }
        output = input;
        if (execLog)
            execLog->append(name());
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

// G3-fix2: 线程安全但阻塞的模块（模拟文件 I/O）——不应进入并行批次
class BlockingSleepModule : public ModuleBase {
    Q_OBJECT
public:
    int sleepMs = 50;
    explicit BlockingSleepModule(const QString& name, int ms = 50) : sleepMs(ms) {
        m_moduleId = QStringLiteral("com.deeplux.test.blocking.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        setThreadSafe(true);
        setBlocking(true); // 关键：阻塞标记
        PortSpec out;
        out.id = "image";
        out.displayName = "image";
        out.type = DataType::Image2D;
        setPorts({}, {out});
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec out;
        out.id = "image";
        out.displayName = "image";
        out.type = DataType::Image2D;
        return {out};
    }
    ControlFlowType flowControlType() const override {
        return ControlFlowType::Sequential;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        QThread::msleep(sleepMs);
        output = input;
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

void TestRunEngine::testParallelBatchExecutesConcurrently() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(2);
    auto barrier = std::make_shared<ParallelBatchBarrier>();

    // Parallel 显式分叉到 A、B；屏障证明两个分支在任一分支继续前都已进入 process。
    Project project;
    ModuleInstance fork;
    fork.id = QStringLiteral("Fork");
    fork.moduleId = fork.id;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    ModuleInstance c;
    c.id = "C";
    c.moduleId = "C";
    project.addModule(fork);
    project.addModule(a);
    project.addModule(b);
    project.addModule(c);
    project.addConnection(controlConnection("Fork", "branch", "A"));
    project.addConnection(controlConnection("Fork", "branch", "B"));
    project.addConnection(controlConnection("A", "next", "C"));
    project.addConnection(controlConnection("B", "next", "C"));

    QVERIFY(engine.loadProject(&project, [barrier](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "Fork")
            return new ParallelForkModule(inst.id);
        if (inst.id == "C")
            return new ControlJoinAllModule(inst.id);
        return new ThreadSafeBarrierModule(inst.id, barrier);
    }));
    // 后台执行（设计 §6.3）：并行分支 A/B 必须 worker 亲和才可进入并行批次。
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("A"), ExecutionAffinity::Worker);
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("B"), ExecutionAffinity::Worker);

    RunResult result;
    QMetaObject::Connection conn =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& r) { result = r; });
    engine.runOnce();
    disconnect(conn);

    QVERIFY(result.success);
    QVERIFY2(barrier->overlapProven.load(std::memory_order_acquire), "both branches must reach the barrier together");
    QCOMPARE(barrier->completed.load(std::memory_order_relaxed), 2);
    QVERIFY2(engine.lastParallelMaxConcurrency() >= 2,
             qPrintable(QString("max concurrency should be >= 2, got %1").arg(engine.lastParallelMaxConcurrency())));
    engine.clearModules();
    engine.setParallelThreadCount(1);
}

void TestRunEngine::testParallelBatchExcludesBlockingModules() {
    // G3-fix2: 阻塞模块（即使线程安全）不得进入并行批次，必须串行执行。
    // 同样的 Fork→A,B→C 结构，但 A、B 为 blocking：并发度应 <=1，耗时为串行之和。
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(2);

    Project project;
    ModuleInstance fork;
    fork.id = QStringLiteral("Fork");
    fork.moduleId = fork.id;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    ModuleInstance c;
    c.id = "C";
    c.moduleId = "C";
    project.addModule(fork);
    project.addModule(a);
    project.addModule(b);
    project.addModule(c);
    project.addConnection(controlConnection("Fork", "branch", "A"));
    project.addConnection(controlConnection("Fork", "branch", "B"));
    project.addConnection(controlConnection("A", "next", "C"));
    project.addConnection(controlConnection("B", "next", "C"));

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "Fork")
            return new ParallelForkModule(inst.id);
        if (inst.id == "C")
            return new ControlJoinAllModule(inst.id);
        // A、B 线程安全但阻塞：不应并行
        return new BlockingSleepModule(inst.id, 100);
    }));

    RunResult result;
    QMetaObject::Connection conn =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& r) { result = r; });
    engine.runOnce();
    disconnect(conn);

    QVERIFY(result.success);
    // 阻塞模块串行：A(100)+B(100) 应约 200ms，不应并行成 100ms
    QVERIFY2(engine.lastParallelMaxConcurrency() <= 1,
             qPrintable(QString("blocking modules must not be parallelized, max concurrency=%1")
                            .arg(engine.lastParallelMaxConcurrency())));
    engine.clearModules();
    engine.setParallelThreadCount(1);
}

// 线程安全的快速失败模块
class ThreadSafeFailModule : public ModuleBase {
    Q_OBJECT
public:
    explicit ThreadSafeFailModule(const QString& name) {
        m_moduleId = QStringLiteral("com.deeplux.test.fail.") + name;
        m_name = name;
        m_category = QStringLiteral("test");
        setThreadSafe(true);
        PortSpec out;
        out.id = "image";
        out.displayName = "image";
        out.type = DataType::Image2D;
        setPorts({}, {out});
    }
    QList<PortSpec> outputPorts() const override {
        PortSpec out;
        out.id = "image";
        out.displayName = "image";
        out.type = DataType::Image2D;
        return {out};
    }
    ControlFlowType flowControlType() const override {
        return ControlFlowType::Sequential;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        output = input;
        return false; // 总是失败
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

void TestRunEngine::testParallelFailureCancelsRemaining() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(2);

    // A fails immediately, B sleeps 200ms — B should be cancelled
    // 控制边汇合到 C
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    ModuleInstance c;
    c.id = "C";
    c.moduleId = "C";
    project.addModule(a);
    project.addModule(b);
    project.addModule(c);
    project.addConnection(controlConnection("A", "next", "C"));
    project.addConnection(controlConnection("B", "next", "C"));

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "A")
            return new ThreadSafeFailModule("A");
        if (inst.id == "B")
            return new ThreadSafeSleepModule("B", 200);
        return new ThreadSafeSleepModule("C", 10);
    }));
    // 后台执行（设计 §6.3）：A/B 需要进入并行批次才能验证失败取消同组。
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("A"), ExecutionAffinity::Worker);
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("B"), ExecutionAffinity::Worker);

    RunResult result;
    QMetaObject::Connection conn =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& r) { result = r; });
    engine.runOnce();
    disconnect(conn);

    QVERIFY(!result.success);
    // A 失败后取消 B（200ms），B 协作退出，总耗时应远小于 200ms
    QVERIFY2(result.elapsedMs < 150,
             qPrintable(QString("should not wait for B's 200ms, got %1").arg(result.elapsedMs)));
    engine.clearModules();
    engine.setParallelThreadCount(1);
}

void TestRunEngine::testParallelNonThreadSafeFallsBackSequential() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    // 两个模块标记为非线程安全，控制边汇合到 C → 顺序执行
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "B";
    ModuleInstance c;
    c.id = "C";
    c.moduleId = "C";
    project.addModule(a);
    project.addModule(b);
    project.addModule(c);
    project.addConnection(controlConnection("A", "next", "C"));
    project.addConnection(controlConnection("B", "next", "C"));

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        auto* m = new ThreadSafeSleepModule(inst.id, 50, &log);
        m->setThreadSafe(false);
        return m;
    }));

    RunResult result;
    QMetaObject::Connection conn =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& r) { result = r; });
    engine.runOnce();
    disconnect(conn);

    QVERIFY(result.success);
    // 顺序执行 A+B：总耗时应 >= 100ms（50+50）
    QVERIFY2(result.elapsedMs >= 95, qPrintable(QString("sequential should be >= 95ms, got %1").arg(result.elapsedMs)));
    engine.clearModules();
}

void TestRunEngine::testParallelMixedThreadSafetyFallsBackSequential() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(2);

    Project project;
    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("Join")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("A", "next", "Join"));
    project.addConnection(controlConnection("B", "next", "Join"));

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("Join"))
            return new ControlJoinAllModule(instance.id);
        auto* module = new ThreadSafeSleepModule(instance.id, 60);
        if (instance.id == QLatin1String("A"))
            module->setThreadSafe(false);
        return module;
    }));

    QElapsedTimer timer;
    timer.start();
    engine.runOnce();
    QVERIFY2(timer.elapsed() >= 110, "unsafe first module must not overlap a thread-safe sibling");
    QVERIFY(engine.lastParallelMaxConcurrency() <= 1);
    engine.clearModules();
}

void TestRunEngine::testParallelSingleThreadFailureDoesNotDeadlock() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(1);

    Project project;
    for (const QString& id : {QStringLiteral("Fail"), QStringLiteral("Slow"), QStringLiteral("Join")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("Fail", "next", "Join"));
    project.addConnection(controlConnection("Slow", "next", "Join"));

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("Fail"))
            return new ThreadSafeFailModule(instance.id);
        if (instance.id == QLatin1String("Slow"))
            return new ThreadSafeSleepModule(instance.id, 200);
        return new ControlJoinAllModule(instance.id);
    }));

    RunResult result;
    const QMetaObject::Connection resultConnection =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& value) { result = value; });
    QElapsedTimer timer;
    timer.start();
    engine.runOnce();
    disconnect(resultConnection);
    QVERIFY(!result.success);
    QVERIFY2(timer.elapsed() < 500, "single-thread failure must return instead of deadlocking");
    engine.clearModules();
}

void TestRunEngine::testParallelBatchHonorsDisabledModule() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(2);

    Project project;
    ModuleInstance a;
    a.id = QStringLiteral("A");
    a.moduleId = a.id;
    ModuleInstance disabled;
    disabled.id = QStringLiteral("Disabled");
    disabled.moduleId = disabled.id;
    disabled.enabled = false;
    ModuleInstance join;
    join.id = QStringLiteral("Join");
    join.moduleId = join.id;
    project.addModule(a);
    project.addModule(disabled);
    project.addModule(join);
    project.addConnection(controlConnection("A", "next", "Join"));
    project.addConnection(controlConnection("Disabled", "next", "Join"));

    QStringList executionLog;
    QVERIFY(engine.loadProject(&project, [&executionLog](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("Join"))
            return new ControlJoinAllModule(instance.id);
        return new ThreadSafeSleepModule(instance.id, 20, &executionLog);
    }));
    QSignalSpy skippedSpy(&engine, &RunEngine::moduleSkipped);

    engine.runOnce();
    QVERIFY(!executionLog.contains(QStringLiteral("Disabled")));
    QCOMPARE(skippedSpy.count(), 1);
    QCOMPARE(skippedSpy.first().first().toString(), QStringLiteral("Disabled"));
    engine.clearModules();
}

void TestRunEngine::testParallelBatchHonorsBreakpoint() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(2);

    Project project;
    ModuleInstance a;
    a.id = QStringLiteral("A");
    a.moduleId = a.id;
    ModuleInstance paused;
    paused.id = QStringLiteral("Paused");
    paused.moduleId = paused.id;
    paused.breakpoint = true;
    ModuleInstance join;
    join.id = QStringLiteral("Join");
    join.moduleId = join.id;
    project.addModule(a);
    project.addModule(paused);
    project.addModule(join);
    project.addConnection(controlConnection("A", "next", "Join"));
    project.addConnection(controlConnection("Paused", "next", "Join"));

    QStringList executionLog;
    QVERIFY(engine.loadProject(&project, [&executionLog](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("Join"))
            return new ControlJoinAllModule(instance.id, &executionLog);
        return new ThreadSafeSleepModule(instance.id, 20, &executionLog);
    }));
    QSignalSpy hitSpy(&engine, &RunEngine::breakpointHit);

    engine.runOnce();
    QCOMPARE(hitSpy.count(), 1);
    QVERIFY(engine.isPausedAtBreakpoint());
    QVERIFY(!executionLog.contains(QStringLiteral("Paused")));

    engine.resume();
    QVERIFY(executionLog.contains(QStringLiteral("Paused")));
    QVERIFY(executionLog.contains(QStringLiteral("Join")));
    engine.clearModules();
}

void TestRunEngine::testExplicitLoopZeroIterations() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    // Loop(count=0) -> body(should not execute) -> done -> after
    Project project;
    ModuleInstance loop;
    loop.id = "loop";
    loop.moduleId = "loop";
    loop.params["loopCount"] = 0;
    ModuleInstance body;
    body.id = "body";
    body.moduleId = "body";
    ModuleInstance after;
    after.id = "after";
    after.moduleId = "after";
    project.addModule(loop);
    project.addModule(body);
    project.addModule(after);
    // Control edges: loop.body -> body, loop.done -> after, body.next -> loop (back-edge)
    ModuleConnection ctrlBody;
    ctrlBody.fromModuleId = "loop";
    ctrlBody.toModuleId = "body";
    ctrlBody.fromPort = "body";
    ctrlBody.toPort = "control";
    ctrlBody.edgeType = "control";
    project.addConnection(ctrlBody);
    ModuleConnection ctrlDone;
    ctrlDone.fromModuleId = "loop";
    ctrlDone.toModuleId = "after";
    ctrlDone.fromPort = "done";
    ctrlDone.toPort = "control";
    ctrlDone.edgeType = "control";
    project.addConnection(ctrlDone);
    ModuleConnection ctrlBack;
    ctrlBack.fromModuleId = "body";
    ctrlBack.toModuleId = "loop";
    ctrlBack.fromPort = "next";
    ctrlBack.toPort = "control";
    ctrlBack.edgeType = "control";
    project.addConnection(ctrlBack);

    QStringList log;
    QStringList skipped;
    QMetaObject::Connection skipConn =
        connect(&engine, &RunEngine::moduleSkipped, [&](const QString& n) { skipped.append(n); });
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "loop") {
            auto* m = new LoopControlModule(inst.id, inst.params["loopCount"].toInt(3));
            m->execLog = &log;
            return m;
        }
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));
    engine.runOnce();
    QCOMPARE(log, QStringList({"loop", "after"}));
    QVERIFY(skipped.contains("body"));
    disconnect(skipConn);
    engine.clearModules();
}

void TestRunEngine::testExplicitLoopThreeIterations() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    // Loop(count=3) -> body x3 -> done -> after
    Project project;
    ModuleInstance loop;
    loop.id = "loop";
    loop.moduleId = "loop";
    loop.params["loopCount"] = 3;
    ModuleInstance body;
    body.id = "body";
    body.moduleId = "body";
    ModuleInstance after;
    after.id = "after";
    after.moduleId = "after";
    project.addModule(loop);
    project.addModule(body);
    project.addModule(after);
    ModuleConnection ctrlBody;
    ctrlBody.fromModuleId = "loop";
    ctrlBody.toModuleId = "body";
    ctrlBody.fromPort = "body";
    ctrlBody.toPort = "control";
    ctrlBody.edgeType = "control";
    project.addConnection(ctrlBody);
    ModuleConnection ctrlDone;
    ctrlDone.fromModuleId = "loop";
    ctrlDone.toModuleId = "after";
    ctrlDone.fromPort = "done";
    ctrlDone.edgeType = "control";
    ctrlDone.toPort = "control";
    project.addConnection(ctrlDone);
    ModuleConnection ctrlBack;
    ctrlBack.fromModuleId = "body";
    ctrlBack.toModuleId = "loop";
    ctrlBack.fromPort = "next";
    ctrlBack.toPort = "control";
    ctrlBack.edgeType = "control";
    project.addConnection(ctrlBack);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "loop") {
            auto* m = new LoopControlModule(inst.id, inst.params["loopCount"].toInt(3));
            m->execLog = &log;
            return m;
        }
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));
    engine.runOnce();
    QCOMPARE(log, QStringList({"loop", "body", "loop", "body", "loop", "body", "loop", "after"}));
    engine.clearModules();
}

void TestRunEngine::testExplicitWhileFalseZeroIterations() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    // While(false) -> body(0 times) -> done -> after
    Project project;
    ModuleInstance whileMod;
    whileMod.id = "whileMod";
    whileMod.moduleId = "whileMod";
    whileMod.params["maxIterations"] = 100;
    ModuleInstance body;
    body.id = "body";
    body.moduleId = "body";
    ModuleInstance after;
    after.id = "after";
    after.moduleId = "after";
    project.addModule(whileMod);
    project.addModule(body);
    project.addModule(after);
    ModuleConnection ctrlBody;
    ctrlBody.fromModuleId = "whileMod";
    ctrlBody.toModuleId = "body";
    ctrlBody.fromPort = "body";
    ctrlBody.toPort = "control";
    ctrlBody.edgeType = "control";
    project.addConnection(ctrlBody);
    ModuleConnection ctrlDone;
    ctrlDone.fromModuleId = "whileMod";
    ctrlDone.toModuleId = "after";
    ctrlDone.fromPort = "done";
    ctrlDone.toPort = "control";
    ctrlDone.edgeType = "control";
    project.addConnection(ctrlDone);
    ModuleConnection ctrlBack;
    ctrlBack.fromModuleId = "body";
    ctrlBack.toModuleId = "whileMod";
    ctrlBack.fromPort = "next";
    ctrlBack.toPort = "control";
    ctrlBack.edgeType = "control";
    project.addConnection(ctrlBack);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "whileMod") {
            auto* m = new WhileControlModule(inst.id, false); // condition false
            m->execLog = &log;
            return m;
        }
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));
    engine.runOnce();
    // While executes once (done), body 0 times, after 1 time
    QVERIFY(log.contains("whileMod"));
    QVERIFY(!log.contains("body"));
    QVERIFY(log.contains("after"));
    engine.clearModules();
}

void TestRunEngine::testExplicitStopWhileTerminatesLoop() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    // While(true) -> body -> StopWhile -> done (loop terminated by StopWhile)
    Project project;
    ModuleInstance whileMod;
    whileMod.id = "whileMod";
    whileMod.moduleId = "whileMod";
    whileMod.params["maxIterations"] = 100;
    ModuleInstance body;
    body.id = "body";
    body.moduleId = "body";
    ModuleInstance stopMod;
    stopMod.id = "stopMod";
    stopMod.moduleId = "stopMod";
    ModuleInstance after;
    after.id = "after";
    after.moduleId = "after";
    project.addModule(whileMod);
    project.addModule(body);
    project.addModule(stopMod);
    project.addModule(after);
    // while.body -> body, body.next -> stopMod, stopMod.stop -> whileMod(done target = after)
    ModuleConnection ctrlBody;
    ctrlBody.fromModuleId = "whileMod";
    ctrlBody.toModuleId = "body";
    ctrlBody.fromPort = "body";
    ctrlBody.toPort = "control";
    ctrlBody.edgeType = "control";
    project.addConnection(ctrlBody);
    ModuleConnection ctrlToStop;
    ctrlToStop.fromModuleId = "body";
    ctrlToStop.toModuleId = "stopMod";
    ctrlToStop.fromPort = "next";
    ctrlToStop.toPort = "control";
    ctrlToStop.edgeType = "control";
    project.addConnection(ctrlToStop);
    // StopWhile.stop -> after (jumps to after, skipping back-edge to whileMod)
    ModuleConnection ctrlStop;
    ctrlStop.fromModuleId = "stopMod";
    ctrlStop.toModuleId = "after";
    ctrlStop.fromPort = "stop";
    ctrlStop.toPort = "control";
    ctrlStop.edgeType = "control";
    project.addConnection(ctrlStop);
    // while.done -> after (normal exit path)
    ModuleConnection ctrlDone;
    ctrlDone.fromModuleId = "whileMod";
    ctrlDone.toModuleId = "after";
    ctrlDone.fromPort = "done";
    ctrlDone.toPort = "control";
    ctrlDone.edgeType = "control";
    project.addConnection(ctrlDone);

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "whileMod") {
            auto* m = new WhileControlModule(inst.id, true); // condition true
            m->execLog = &log;
            return m;
        }
        if (inst.id == "stopMod") {
            auto* m = new StopWhileControlModule(inst.id);
            m->execLog = &log;
            return m;
        }
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));
    engine.runOnce();
    // While executes once (body), StopWhile executes, after executes
    // Body only runs once (StopWhile terminates the loop)
    QVERIFY(log.contains("whileMod"));
    QCOMPARE(log.count("body"), 1);
    QVERIFY(log.contains("stopMod"));
    QVERIFY(log.contains("after"));
    engine.clearModules();
}

void TestRunEngine::testDisabledExplicitLoopExitsThroughDone() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    ModuleInstance loop;
    loop.id = QStringLiteral("loop");
    loop.moduleId = QStringLiteral("loop");
    loop.enabled = false;
    loop.params[QStringLiteral("loopCount")] = 3;
    ModuleInstance body;
    body.id = QStringLiteral("body");
    body.moduleId = QStringLiteral("body");
    ModuleInstance after;
    after.id = QStringLiteral("after");
    after.moduleId = QStringLiteral("after");
    project.addModule(loop);
    project.addModule(body);
    project.addModule(after);
    project.addConnection(controlConnection("loop", "body", "body"));
    project.addConnection(controlConnection("body", "next", "loop"));
    project.addConnection(controlConnection("loop", "done", "after"));

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("loop")) {
            auto* module = new LoopControlModule(instance.id, 3);
            module->execLog = &log;
            return module;
        }
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));
    engine.runOnce();

    QCOMPARE(log, QStringList({QStringLiteral("after")}));
    engine.clearModules();
}

void TestRunEngine::testExplicitLoopMultiModuleBody() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id :
         {QStringLiteral("loop"), QStringLiteral("first"), QStringLiteral("second"), QStringLiteral("after")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        if (id == QLatin1String("loop"))
            instance.params[QStringLiteral("loopCount")] = 3;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("loop", "body", "first"));
    project.addConnection(controlConnection("first", "next", "second"));
    project.addConnection(controlConnection("second", "next", "loop"));
    project.addConnection(controlConnection("loop", "done", "after"));

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("loop")) {
            auto* module = new LoopControlModule(instance.id, 3);
            module->execLog = &log;
            return module;
        }
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));
    engine.runOnce();

    QCOMPARE(log, QStringList({"loop", "first", "second", "loop", "first", "second", "loop", "first", "second", "loop",
                               "after"}));
    engine.clearModules();
}

void TestRunEngine::testExplicitLoopAfterPredecessor() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id :
         {QStringLiteral("start"), QStringLiteral("loop"), QStringLiteral("body"), QStringLiteral("after")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        if (id == QLatin1String("loop"))
            instance.params[QStringLiteral("loopCount")] = 1;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("start", "next", "loop"));
    project.addConnection(controlConnection("loop", "body", "body"));
    project.addConnection(controlConnection("body", "next", "loop"));
    project.addConnection(controlConnection("loop", "done", "after"));

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("loop")) {
            auto* module = new LoopControlModule(instance.id, 1);
            module->execLog = &log;
            return module;
        }
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));
    engine.runOnce();

    QCOMPARE(log, QStringList({"start", "loop", "body", "loop", "after"}));
    engine.clearModules();
}

void TestRunEngine::testLoopSelfEdgeRejected() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    ModuleInstance loop;
    loop.id = QStringLiteral("loop");
    loop.moduleId = QStringLiteral("loop");
    loop.params[QStringLiteral("loopCount")] = 0;
    project.addModule(loop);
    project.addConnection(controlConnection("loop", "next", "loop"));

    QVERIFY(!engine.loadProject(&project,
                                [](const ModuleInstance& instance) { return new LoopControlModule(instance.id, 0); }));
    engine.clearModules();
}

void TestRunEngine::testLoopDoneBackEdgeRejected() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("loop"), QStringLiteral("body"), QStringLiteral("after")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("loop", "body", "body"));
    project.addConnection(controlConnection("loop", "done", "after"));
    project.addConnection(controlConnection("after", "next", "loop"));

    QVERIFY(!engine.loadProject(&project, [](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("loop"))
            return new LoopControlModule(instance.id, 1);
        return new TestExecutionModule(instance.id);
    }));
    engine.clearModules();
}

void TestRunEngine::testNestedStopLoopPreservesOuterCounter() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    Project project;
    for (const QString& id : {QStringLiteral("outer"), QStringLiteral("inner"), QStringLiteral("stop"),
                              QStringLiteral("tail"), QStringLiteral("after")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        if (id == QLatin1String("outer"))
            instance.params[QStringLiteral("loopCount")] = 2;
        if (id == QLatin1String("inner"))
            instance.params[QStringLiteral("maxIterations")] = 100;
        project.addModule(instance);
    }
    project.addConnection(controlConnection("outer", "body", "inner"));
    project.addConnection(controlConnection("inner", "body", "stop"));
    project.addConnection(controlConnection("stop", "stop", "tail"));
    project.addConnection(controlConnection("tail", "next", "outer"));
    project.addConnection(controlConnection("outer", "done", "after"));

    QStringList log;
    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& instance) -> ModuleBase* {
        if (instance.id == QLatin1String("outer")) {
            auto* module = new LoopControlModule(instance.id, 2);
            module->execLog = &log;
            return module;
        }
        if (instance.id == QLatin1String("inner")) {
            auto* module = new WhileControlModule(instance.id, true);
            module->execLog = &log;
            return module;
        }
        if (instance.id == QLatin1String("stop")) {
            auto* module = new StopWhileControlModule(instance.id);
            module->execLog = &log;
            return module;
        }
        auto* module = new TestExecutionModule(instance.id);
        module->executionLog = &log;
        return module;
    }));
    engine.runOnce();

    QCOMPARE(log, QStringList({"outer", "inner", "stop", "tail", "outer", "inner", "stop", "tail", "outer", "after"}));
    engine.clearModules();
}

// ---------------------------------------------------------------------------
// 步5: 压力与线程归属测试
// ---------------------------------------------------------------------------

void TestRunEngine::testLongLoopNoFramePollution() {
    // 步5: 长循环（200 次）无上一帧污染：每次迭代 body 计数正确，done 后 after 仅一次
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    const int iterations = 200;
    QStringList log;
    Project project;
    ModuleInstance loop;
    loop.id = "loop";
    loop.moduleId = "loop";
    loop.params["loopCount"] = iterations;
    ModuleInstance body;
    body.id = "body";
    body.moduleId = "body";
    ModuleInstance after;
    after.id = "after";
    after.moduleId = "after";
    project.addModule(loop);
    project.addModule(body);
    project.addModule(after);
    project.addConnection(controlConnection("loop", "body", "body"));
    project.addConnection(controlConnection("body", "next", "loop"));
    project.addConnection(controlConnection("loop", "done", "after"));

    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "loop") {
            auto* m = new LoopControlModule(inst.id, inst.params["loopCount"].toInt(3));
            m->execLog = &log;
            return m;
        }
        auto* m = new TestExecutionModule(inst.id);
        m->executionLog = &log;
        return m;
    }));

    RunResult result;
    QMetaObject::Connection conn =
        connect(&engine, &RunEngine::runFinished, this, [&result](const RunResult& r) { result = r; });
    engine.runOnce();
    disconnect(conn);

    QVERIFY(result.success);
    const int bodyCount = log.count("body");
    const int afterCount = log.count("after");
    QCOMPARE(bodyCount, iterations);
    QCOMPARE(afterCount, 1);
    engine.clearModules();
}

void TestRunEngine::testStopDuringLoopRun() {
    // 步5: 长循环中 stop() 应中止执行，不完成全部迭代
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();

    QStringList log;
    Project project;
    ModuleInstance loop;
    loop.id = "loop";
    loop.moduleId = "loop";
    loop.params["loopCount"] = 5000;
    ModuleInstance body;
    body.id = "body";
    body.moduleId = "body";
    project.addModule(loop);
    project.addModule(body);
    project.addConnection(controlConnection("loop", "body", "body"));
    project.addConnection(controlConnection("body", "next", "loop"));

    QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "loop") {
            auto* m = new LoopControlModule(inst.id, inst.params["loopCount"].toInt(3));
            m->execLog = &log;
            return m;
        }
        // body 每次睡 2ms，5000 次约 10s，保证 stop 能在中途触发
        return new ThreadSafeSleepModule(inst.id, 2, &log);
    }));
    // 后台执行（设计 §6.2）：后台线程运行期间主线程只做 msleep/stop，不服务
    // BlockingQueuedConnection，故探针模块标记 worker 以保持内联执行语义。
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("loop"), ExecutionAffinity::Worker);
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("body"), ExecutionAffinity::Worker);

    // runOnce 同步阻塞事件循环，故在后台线程运行，主线程延迟 stop
    std::thread runner([&engine]() { engine.runOnce(); });
    QThread::msleep(30);
    engine.stop();
    runner.join();

    // stop 后 body 执行次数应远小于 5000
    QVERIFY2(log.count("body") < 5000, "stop() must abort the long loop");
    engine.clearModules();
}

void TestRunEngine::testCancelDuringParallelBatch() {
    // 步5: 并行批次中取消应中止剩余模块
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(2);

    Project project;
    ModuleInstance fork;
    fork.id = "Fork";
    fork.moduleId = "Fork";
    for (const QString& id : {"A", "B"}) {
        ModuleInstance m;
        m.id = id;
        m.moduleId = id;
        project.addModule(m);
    }
    project.addModule(fork);
    project.addConnection(controlConnection("Fork", "branch", "A"));
    project.addConnection(controlConnection("Fork", "branch", "B"));

    QVERIFY(engine.loadProject(&project, [](const ModuleInstance& inst) -> ModuleBase* {
        if (inst.id == "Fork")
            return new ParallelForkModule(inst.id);
        // 模块睡 300ms 且支持协作取消
        return new ThreadSafeSleepModule(inst.id, 300);
    }));
    // 后台执行（设计 §6.2/§6.3）：后台线程运行 + 并行分支，全部需要 worker 亲和。
    for (const QString& name : {QStringLiteral("Fork"), QStringLiteral("A"), QStringLiteral("B")})
        RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(name, ExecutionAffinity::Worker);

    // runOnce 同步阻塞事件循环，QTimer 不会按时触发。
    // 故在后台线程运行，主线程 30ms 后 stop()（取消令牌），验证协作取消真实中止。
    QElapsedTimer wall;
    wall.start();
    std::thread runner([&engine]() { engine.runOnce(); });
    QThread::msleep(30);
    engine.stop();
    runner.join();
    const qint64 elapsed = wall.elapsed();

    // 若无取消，两模块并行需约 300ms；取消后应远小于该值，证明取消真实发生
    QVERIFY2(elapsed < 250, qPrintable(QString("cancel did not abort early; elapsed=%1ms").arg(elapsed)));
    QVERIFY(engine.state() != RunState::Running);
    engine.clearModules();
    engine.setParallelThreadCount(1);
}

void TestRunEngine::testStopStability50Repeats() {
    // 阶2: 后台执行+主线程 stop()，测试模块用可取消短间隔循环；重复 50 次无偶发失败。
    RunEngine& engine = RunEngine::instance();

    for (int rep = 0; rep < 50; ++rep) {
        engine.clearModules();
        QStringList log;
        Project project;
        ModuleInstance loop;
        loop.id = "loop";
        loop.moduleId = "loop";
        loop.params["loopCount"] = 100000;
        ModuleInstance body;
        body.id = "body";
        body.moduleId = "body";
        ModuleInstance after;
        after.id = "after";
        after.moduleId = "after";
        project.addModule(loop);
        project.addModule(body);
        project.addModule(after);
        project.addConnection(controlConnection("loop", "body", "body"));
        project.addConnection(controlConnection("body", "next", "loop"));
        project.addConnection(controlConnection("loop", "done", "after"));

        QVERIFY(engine.loadProject(&project, [&log](const ModuleInstance& inst) -> ModuleBase* {
            if (inst.id == "loop") {
                auto* m = new LoopControlModule(inst.id, inst.params["loopCount"].toInt(3));
                m->execLog = &log;
                return m;
            }
            if (inst.id == "after") {
                auto* m = new TestExecutionModule(inst.id);
                m->executionLog = &log;
                return m;
            }
            // 可取消短间隔循环（1ms 分片检查令牌），非一次长睡
            return new ThreadSafeSleepModule(inst.id, 1, &log);
        }));
        // 后台执行（设计 §6.2）：后台线程运行，主线程仅 msleep/stop，故标记 worker。
        for (const QString& name : {QStringLiteral("loop"), QStringLiteral("body"), QStringLiteral("after")})
            RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(name, ExecutionAffinity::Worker);

        std::thread runner([&engine]() { engine.runOnce(); });
        QThread::msleep(5);
        engine.stop();
        runner.join();

        // 停止契约：循环被中止（body 远小于上限），且后续 after 未执行
        QVERIFY2(log.count("body") < 100000, qPrintable(QString("rep %1: stop must abort loop").arg(rep)));
        QVERIFY2(!log.contains("after"), qPrintable(QString("rep %1: after must not run after stop").arg(rep)));
        QVERIFY(engine.state() != RunState::Running);
    }
    engine.clearModules();
}

// L5：并发快照替代 TSan——运行期间多线程读取快照不崩溃；忙时返回空；停止后非空
void TestRunEngine::testSnapshotConcurrentWithRun() {
    RunEngine& engine = RunEngine::instance();
    engine.stop();
    engine.clearModules();

    auto source = std::make_unique<TypedPortModule>(QStringLiteral("SnapSource"), DataType::Point2D, true);
    QVERIFY(source->initialize());
    engine.addModule(source.get());
    std::atomic<int> running{0};
    std::atomic<int> maxConc{0};
    auto slow = std::make_unique<ParallelSleepModule>(QStringLiteral("SnapSlow"), &running, &maxConc, 80);
    QVERIFY(slow->initialize());
    engine.addModule(slow.get());
    ClearEngineModulesOnExit clearOnExit{engine};
    // 后台执行（设计 §6.2）：runOnceAsync 在运行池线程执行，探针标记 worker 保持内联语义。
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("SnapSource"),
                                                                  ExecutionAffinity::Worker);
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("SnapSlow"),
                                                                  ExecutionAffinity::Worker);

    std::atomic<int> reads{0};
    std::thread reader([&engine, &reads]() {
        for (int i = 0; i < 1000; ++i) {
            (void) engine.nodePortOutputs(QStringLiteral("SnapSource"));
            ++reads;
        }
    });
    for (int i = 0; i < 50; ++i)
        engine.runOnce();
    reader.join();
    QCOMPARE(reads.load(), 1000);
    QVERIFY2(!engine.nodePortOutputs(QStringLiteral("SnapSource")).isEmpty(), "停止后快照必须非空（锁内深拷贝）");

    // 忙时返回空（L5-I2 防御分支）
    QVERIFY(engine.runOnceAsync());
    QVERIFY(engine.isBusy());
    QVERIFY2(engine.nodePortOutputs(QStringLiteral("SnapSource")).isEmpty(), "忙时快照必须返回空");
    QTRY_VERIFY_WITH_TIMEOUT(!engine.isBusy(), 10000);
    QVERIFY(!engine.nodePortOutputs(QStringLiteral("SnapSource")).isEmpty());
    engine.clearModules();
}

void TestRunEngine::testRunOutputSnapshotConcurrentWithClearModules() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    auto module = std::make_unique<TestExecutionModule>(QStringLiteral("OutputSnapshotClear"));
    module->outputTag = QStringLiteral("snapshot-value");
    if (!module->initialize()) {
        QFAIL("test module initialization failed");
        return;
    }
    engine.addModule(module.get());
    engine.runOnce();

    const QString runId = engine.runObservation(QString()).runId;
    const QString moduleName = module->name();
    if (runId.isEmpty() || !RunEngineTestAccess(engine).hasCompletedOutputSnapshotForTest()) {
        engine.clearModules();
        QFAIL("completed output snapshot was not recorded");
        return;
    }

    RunEngineTestAccess access(engine);
    auto observationLock = access.lockRunObservationForTest();
    QSemaphore clearStarted;
    QSemaphore clearAtSnapshotBoundary;
    QSemaphore allowSnapshotClear;
    QSemaphore clearReturned;
    access.setBeforeCompletedSnapshotClearHookForTest([&] {
        clearAtSnapshotBoundary.release();
        allowSnapshotClear.acquire();
    });
    std::thread clearer([&] {
        clearStarted.release();
        engine.clearModules();
        clearReturned.release();
    });

    const bool started = clearStarted.tryAcquire(1, 1000);
    const bool reachedBoundary = started && clearAtSnapshotBoundary.tryAcquire(1, 1000);
    const bool currentStateCleared =
        reachedBoundary && engine.modules().isEmpty() && !engine.getOutput(moduleName, QStringLiteral("tag")).isValid();
    const bool completedSnapshotPreserved = reachedBoundary && access.hasCompletedOutputSnapshotForTest();
    allowSnapshotClear.release();
    const bool returnedBeforeUnlock = clearReturned.tryAcquire(1, 100);
    const bool snapshotPreservedUntilUnlock = access.hasCompletedOutputSnapshotForTest();
    observationLock.unlock();
    const bool returned = returnedBeforeUnlock || clearReturned.tryAcquire(1, 1000);
    clearer.join();
    access.clearBeforeCompletedSnapshotClearHookForTest();
    module.reset();

    if (!started)
        QFAIL("module clearing thread did not start");
    if (!reachedBoundary || !currentStateCleared)
        QFAIL("module clearing did not reach the output-snapshot boundary");
    if (!completedSnapshotPreserved || !snapshotPreservedUntilUnlock || returnedBeforeUnlock)
        QFAIL("completed snapshot was cleared before the observation lock was released");
    if (!returned || access.hasCompletedOutputSnapshotForTest())
        QFAIL("module clearing did not remove completed output snapshots");
    if (!engine.modules().isEmpty())
        QFAIL("module list was not cleared");
}

static ModuleBase* createLegacyFixtureModule(const ModuleInstance& instance) {
    const QString id = instance.id;
    if (id == QLatin1String("cond") || id == QLatin1String("outer") || id == QLatin1String("inner"))
        return new IfControlModule(id, true);
    if (id == QLatin1String("loop"))
        return new LoopControlModule(id, 3);
    if (id == QLatin1String("while"))
        return new WhileControlModule(id, true);
    if (id == QLatin1String("fork"))
        return new ParallelForkModule(id);
    return new TestExecutionModule(id);
}

void TestRunEngine::testExecutionOrderFifoMatchesLegacy() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    Project project;
    for (const QString& id : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")}) {
        ModuleInstance instance;
        instance.id = id;
        instance.moduleId = id;
        instance.name = id;
        project.addModule(instance);
    }
    project.addConnection(legacyEdge("A", "B"));
    QVERIFY2(engine.loadProject(&project, createLegacyFixtureModule), "load should succeed");
    QCOMPARE(RunEngineTestAccess(engine).executionOrderForTest(), (QStringList{"A", "C", "B"}));
    engine.clearModules();
}

void TestRunEngine::testLegacyFixturesFreezeEngineBehavior() {
    const QList<LegacyFixture> fixtures = legacyFixtures();
    QVERIFY(!fixtures.isEmpty());
    for (const LegacyFixture& fixture : fixtures) {
        const QString context = QStringLiteral("fixture: %1").arg(fixture.name);

        const LegacyFlowPlan legacy = legacyExecutionOrder(fixture.moduleOrder, fixture.flowTypes, fixture.connections);
        QVERIFY2(legacy.valid, qPrintable(context + QStringLiteral(" legacy invalid: ") + legacy.error));
        QCOMPARE(legacy.executionOrder, fixture.expectedExecutionOrder);
        QStringList legacyControlKeys;
        for (const ModuleConnection& connection : legacy.controlEdges)
            legacyControlKeys.append(legacyConnectionKey(connection));
        QCOMPARE(legacyControlKeys, fixture.expectedControlEdges);
        QCOMPARE(legacy.loopBackEdges, fixture.expectedLoopBackEdges);
        QCOMPARE(legacy.reentrantModules, fixture.expectedReentrantModules);
        QCOMPARE(legacy.loopRegions, fixture.expectedLoopRegions);

        RunEngine& engine = RunEngine::instance();
        engine.clearModules();
        Project project;
        for (const QString& id : fixture.moduleOrder) {
            ModuleInstance instance;
            instance.id = id;
            instance.moduleId = id;
            instance.name = id;
            project.addModule(instance);
        }
        for (const ModuleConnection& connection : fixture.connections)
            project.addConnection(connection);

        QVERIFY2(engine.loadProject(&project, createLegacyFixtureModule), qPrintable(context + ": load failed"));

        QCOMPARE(RunEngineTestAccess(engine).executionOrderForTest(), fixture.expectedExecutionOrder);
        QStringList engineControlKeys;
        for (const ModuleConnection& connection : RunEngineTestAccess(engine).controlEdgesForTest())
            engineControlKeys.append(legacyConnectionKey(connection));
        QCOMPARE(engineControlKeys, fixture.expectedControlEdges);

        const QVariantMap metadata = RunEngineTestAccess(engine).loopMetadataForTest();
        QCOMPARE(metadata.value(QStringLiteral("loopBackEdges")).toStringList(), fixture.expectedLoopBackEdges);
        QCOMPARE(metadata.value(QStringLiteral("reentrantModules")).toStringList(), fixture.expectedReentrantModules);
        const QVariantMap regions = metadata.value(QStringLiteral("loopRegions")).toMap();
        QMap<QString, QStringList> engineRegions;
        for (auto it = regions.constBegin(); it != regions.constEnd(); ++it)
            engineRegions.insert(it.key(), it.value().toStringList());
        QCOMPARE(engineRegions, fixture.expectedLoopRegions);

        engine.clearModules();
    }
}

// ==== T2.9（2026-11-10 评审裁定）：runId 跨线程快照，预防性加固 ====
//
// T2.9 的早期静态排查没有发现串行入口的真实竞态；后续时序探针证明，执行租约释放后、
// 最终帧发布前启动下一轮时，旧发布路径会与新一轮写 m_runId 并发。修复应在释放租约前
// 快照身份，并让最终帧发布只使用该快照；并行池任务仍使用既有 batchRunId 值拷贝。
//
// 本用例守的是加固后的不变式：**模块执行期看到的 runId 必须与最终发布帧的 runId 同源**。
// 若将来有人在 executeModule 内改用别处的值、或让发布帧重新读成员而与执行期脱节，
// 本条即失败。
//
// **T2.9（2026-11-11 复核 P2 整改）：必须真正覆盖图像帧发布路径**
//
// 复核指出的缺口：上一版用例的模块只传递空图像和元数据，于是
// publishDisplayFrame() 在 `frameImage.isNull()` 处直接返回——**本轮修改的图像帧赋值
// 根本没有执行**。独立观测为「图像帧 0 个、最终快照帧 1 个」，现有断言却仍通过；
// 因此第 13.8 节把首轮反证无效归因于「最终帧覆盖」并不准确：真实原因是一处都没跑到。
// 只改 publishFinalDisplayFrame() 能变红，并不证明新增的快照传参受到保护。
//
// 现在的做法：
//   ① 模块产出**真实小图**，使 publishDisplayFrame 真的走到 frame.runId = runId；
//   ② 用 displayFrameReady 信号在**每帧发布时**捕获该帧的 runId 与图像，
//      不依赖 latestDisplayFrame()（它会被最终快照帧覆盖，无法区分中间帧）；
//   ③ 分别断言：模块图像帧的 runId == 执行期 runId；最终快照帧的 runId 也同源。
// 这样**只破坏本轮改动的赋值就必须失败**——最终快照帧的断言兜不住它。
void TestRunEngine::testSerialRunIdMatchesPublishedFrameRunId() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(1);      // 强制走串行路径
    engine.setDisplayCaptureEnabled(true); // 发布帧默认不采集，需显式开启才能验证 runId

    QMutex mutex;
    QStringList sink;
    QList<QPair<QString, bool>> published; // (runId, 是否有图像)，按发布顺序记录
    QMetaObject::Connection frameConn = QObject::connect(
        &engine, &RunEngine::displayFrameReady, &engine,
        [&](const QString& viewportId, quint64, const QString& runId) {
            const DisplayFrame f = engine.latestDisplayFrame(viewportId);
            QMutexLocker locker(&mutex);
            published.append(qMakePair(runId, f.hasImage()));
        },
        Qt::DirectConnection);

    Project project;
    buildParallelBatchProject(project, 1); // 单模块工程：entry → runid0 串行链
    QVERIFY(engine.loadProject(&project, [&](const ModuleInstance& inst) -> ModuleBase* {
        auto* mod = new RunIdRecordingModule(inst.id, &mutex, &sink);
        mod->setThreadSafe(inst.id != QLatin1String("entry"));
        // 让模块产出真实图像：这是覆盖 publishDisplayFrame 的前提。
        mod->enableSyntheticImage(true);
        return mod;
    }));
    markWorkerAffinity(1);

    engine.runOnce();
    QTRY_VERIFY_WITH_TIMEOUT(!engine.isBusy(), 5000);

    QObject::disconnect(frameConn);

    QStringList observed;
    QList<QPair<QString, bool>> frames;
    {
        QMutexLocker locker(&mutex);
        observed = sink;
        frames = published;
    }
    QVERIFY2(!observed.isEmpty(), "the serial run must actually execute at least one module");
    for (const QString& id : observed) {
        QVERIFY2(!id.isEmpty(), "a serial execution must carry a non-empty runId");
        QCOMPARE(id, observed.first());
    }

    // ① 必须真的产生了**带图像的模块帧**——否则本用例又退回到"一处都没跑到"。
    int imageFrames = 0;
    for (const auto& f : frames) {
        if (f.second) {
            ++imageFrames;
        }
    }
    QVERIFY2(imageFrames >= 1,
             qPrintable(QStringLiteral("the run must publish at least one image frame so that "
                                       "publishDisplayFrame() actually runs (imageFrames=%1, totalFrames=%2): "
                                       "without it the runId assignment under test never executes")
                            .arg(imageFrames)
                            .arg(frames.size())));

    // ② 每个**带图像**的模块帧，其 runId 必须等于执行期 runId。
    //    这一条直接守住本轮改动（publishDisplayFrame 收到的 runId 参数）。
    int labelledImageFrames = 0;
    for (const auto& f : frames) {
        if (!f.second) {
            continue;
        }
        ++labelledImageFrames;
        QVERIFY2(!f.first.isEmpty(), "an image frame must carry a non-empty runId");
        QCOMPARE(f.first, observed.first());
    }
    QCOMPARE(labelledImageFrames, imageFrames);

    // ③ 最终快照帧另行断言：它可能不带图像（本轮无图像时也要发布身份），
    //    但 runId 必须同样同源。此处与 ② 分开，避免再次出现"用最终帧掩盖中间帧"。
    const DisplayFrame frame = engine.latestDisplayFrame();
    QVERIFY2(!frame.runId.isEmpty(), "the published display frame must carry the runId");
    QCOMPARE(frame.runId, observed.first());

    engine.setDisplayCaptureEnabled(false);
    engine.clearModules();
}

void TestRunEngine::testFinalDisplayFrameKeepsCompletedRunIdWhenNextRunStarts() {
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.setParallelThreadCount(1);
    engine.setDisplayCaptureEnabled(true);

    QSemaphore firstFinalPublishEntered;
    QSemaphore releaseFirstFinalPublish;
    QSemaphore secondFinalPublishEntered;
    QSemaphore releaseSecondFinalPublish;
    QSemaphore secondFinalPublished;
    std::atomic<int> finalPublishCalls{0};
    RunEngineTestAccess(engine).setBeforeFinalDisplayFrameHookForTest([&] {
        const int call = finalPublishCalls.fetch_add(1, std::memory_order_relaxed);
        if (call == 0) {
            firstFinalPublishEntered.release();
            releaseFirstFinalPublish.acquire();
        } else if (call == 1) {
            secondFinalPublishEntered.release();
            releaseSecondFinalPublish.acquire();
        }
    });

    QMutex recordsMutex;
    QStringList moduleRunIds;
    QMutex publishedMutex;
    QStringList publishedRunIds;
    std::atomic<bool> firstRunFinished{false};
    std::atomic<bool> secondRunStarted{false};
    std::atomic<int> runFinishedCount{0};
    const QMetaObject::Connection finishConnection = connect(
        &engine, &RunEngine::runFinished, &engine, [&] { runFinishedCount.fetch_add(1, std::memory_order_release); },
        Qt::DirectConnection);
    const QMetaObject::Connection frameConnection = connect(
        &engine, &RunEngine::displayFrameReady, &engine,
        [&](const QString& viewportId, quint64, const QString& runId) {
            {
                QMutexLocker locker(&publishedMutex);
                publishedRunIds.append(runId);
            }
            const DisplayFrame frame = engine.latestDisplayFrame(viewportId);
            if (frame.runId == runId && frame.hasSnapshot()) {
                secondFinalPublished.release();
            }
        },
        Qt::DirectConnection);

    std::thread firstRun;
    struct Cleanup {
        RunEngine& engine;
        QSemaphore& releaseFirstFinalPublish;
        QSemaphore& releaseSecondFinalPublish;
        std::thread& firstRun;
        std::atomic<bool>& firstRunFinished;
        std::atomic<bool>& secondRunStarted;
        std::atomic<int>& runFinishedCount;
        QMetaObject::Connection finishConnection;
        QMetaObject::Connection frameConnection;

        ~Cleanup() {
            RunEngineTestAccess(engine).clearBeforeFinalDisplayFrameHookForTest();
            releaseFirstFinalPublish.release();
            releaseSecondFinalPublish.release();
            engine.stop();
            QElapsedTimer cleanupTimer;
            cleanupTimer.start();
            const int expectedFinished =
                (firstRun.joinable() ? 1 : 0) + (secondRunStarted.load(std::memory_order_acquire) ? 1 : 0);
            while ((firstRun.joinable() && !firstRunFinished.load(std::memory_order_acquire)) || engine.isBusy() ||
                   runFinishedCount.load(std::memory_order_acquire) < expectedFinished) {
                engine.stop();
                if (cleanupTimer.elapsed() >= 60000) {
                    qCritical("T2.9 regression cleanup: execution did not quiesce within 60s; "
                              "terminating rather than unwinding captured test state");
                    std::abort();
                }
                QThread::msleep(5);
            }
            if (firstRun.joinable()) {
                firstRun.join();
            }
            QObject::disconnect(finishConnection);
            QObject::disconnect(frameConnection);
            engine.setDisplayCaptureEnabled(false);
            engine.clearModules();
        }
    } cleanup{engine,           releaseFirstFinalPublish, releaseSecondFinalPublish, firstRun,       firstRunFinished,
              secondRunStarted, runFinishedCount,         finishConnection,          frameConnection};

    Project project;
    buildParallelBatchProject(project, 1);
    QVERIFY(engine.loadProject(&project, [&](const ModuleInstance& instance) -> ModuleBase* {
        auto* module = new RunIdRecordingModule(instance.id, &recordsMutex, &moduleRunIds);
        module->enableSyntheticImage(true);
        return module;
    }));
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("entry"), ExecutionAffinity::Worker);
    markWorkerAffinity(1);

    firstRun = std::thread([&] {
        engine.runOnce();
        firstRunFinished.store(true, std::memory_order_release);
    });
    QVERIFY(firstFinalPublishEntered.tryAcquire(1, 5000));
    QVERIFY(!engine.isBusy());

    QString expectedFirstRunId;
    {
        QMutexLocker locker(&recordsMutex);
        QVERIFY(!moduleRunIds.isEmpty());
        expectedFirstRunId = moduleRunIds.first();
    }

    QVERIFY(engine.runOnceAsync());
    secondRunStarted.store(true, std::memory_order_release);
    QVERIFY(secondFinalPublishEntered.tryAcquire(1, 5000));

    QString expectedSecondRunId;
    {
        QMutexLocker locker(&recordsMutex);
        QVERIFY(moduleRunIds.size() >= 2);
        expectedSecondRunId = moduleRunIds.last();
    }
    QVERIFY(expectedSecondRunId != expectedFirstRunId);
    releaseSecondFinalPublish.release();
    QVERIFY2(secondFinalPublished.tryAcquire(1, 5000),
             "second run final frame must publish before releasing the first");
    QTRY_COMPARE_WITH_TIMEOUT(runFinishedCount.load(std::memory_order_acquire), 1, 5000);

    int frameCountBeforeFirstPublish;
    {
        QMutexLocker locker(&publishedMutex);
        frameCountBeforeFirstPublish = publishedRunIds.size();
    }
    const DisplayFrame expectedSecondFrame = engine.latestDisplayFrame();
    QCOMPARE(expectedSecondFrame.runId, expectedSecondRunId);
    QVERIFY(expectedSecondFrame.hasSnapshot());
    releaseFirstFinalPublish.release();

    QTRY_VERIFY_WITH_TIMEOUT(firstRunFinished.load(std::memory_order_acquire), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(runFinishedCount.load(std::memory_order_acquire), 2, 5000);
    {
        QMutexLocker locker(&publishedMutex);
        QCOMPARE(publishedRunIds.size(), frameCountBeforeFirstPublish);
    }
    const DisplayFrame latestFrame = engine.latestDisplayFrame();
    QCOMPARE(latestFrame.jobId, expectedSecondFrame.jobId);
    QCOMPARE(latestFrame.runId, expectedSecondFrame.runId);
    QCOMPARE(latestFrame.frameId, expectedSecondFrame.frameId);
    QCOMPARE(latestFrame.moduleId, expectedSecondFrame.moduleId);
    QCOMPARE(latestFrame.viewportId, expectedSecondFrame.viewportId);
    QCOMPARE(latestFrame.image, expectedSecondFrame.image);
    QCOMPARE(latestFrame.moduleDataSnapshot, expectedSecondFrame.moduleDataSnapshot);
    firstRun.join();
}

void TestRunEngine::testThrowingModuleFailsCleanlyWithoutDeadlock() {
    class ThrowingModule final : public ModuleBase {
    public:
        explicit ThrowingModule(const QString& id) {
            m_moduleId = QStringLiteral("com.deeplux.test.throwing");
            m_name = id;
            setInstanceName(id);
        }

        ExecutionResult execute(const PortValueMap&, PortValueMap&, ExecutionContext&) override {
            throw std::runtime_error("boom from plugin");
        }

    protected:
        bool process(const ImageData&, ImageData&) override {
            return true;
        }
        IModule* cloneImpl() const override {
            return new ThrowingModule(instanceName());
        }
        QWidget* createConfigWidget() override {
            return nullptr;
        }
    };

    resetEngine();
    RunEngine& engine = RunEngine::instance();

    // 1) 串行 executeModule 抛异常应安全返回失败且自动断开 errorOccurred 临时槽（不悬空栈引用）。
    ThrowingModule serialMod(QStringLiteral("throw_serial"));
    QVERIFY(serialMod.initialize());
    engine.addModule(&serialMod);
    QSignalSpy finishSpy(&engine, &RunEngine::moduleFinished);
    engine.runOnce();
    QCOMPARE(finishSpy.count(), 1);
    QCOMPARE(finishSpy.first().at(1).toBool(), false);
    // 执行返回后再次触发 errorOccurred，若栈上 lambda 未断开会 UAF。
    emit serialMod.errorOccurred(QStringLiteral("post-exception error"));
    engine.clearModules();

    // 2) 并行 executeParallel 抛异常不得死锁或调用 std::terminate。
    ThrowingModule parMod(QStringLiteral("throw_parallel"));
    QVERIFY(parMod.initialize());
    engine.addModule(&parMod);
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("throw_parallel"),
                                                                  ExecutionAffinity::Worker);
    const ExecutionResult parResult = engine.executeParallel({QStringLiteral("throw_parallel")}, PortValueMap());
    QVERIFY(!parResult.success);
    QCOMPARE(parResult.errorCode, ExecError::Processing);
    QCOMPARE(parResult.diagnostics, QStringLiteral("module_exception"));
    engine.clearModules();
}

void TestRunEngine::testInteractiveUserInputPauseAndResume() {
    class FakeCropModule : public ModuleBase {
    public:
        explicit FakeCropModule(const QString& instName) {
            m_moduleId = QStringLiteral("com.deeplux.plugin.cropimage");
            m_name = QStringLiteral("CropImage");
            setInstanceName(instName);
            m_defaultParams =
                QJsonObject{{QStringLiteral("rectangles"), QJsonArray{}}, {QStringLiteral("outputFirstAsImage"), true}};
            m_params = m_defaultParams;
        }
        int executeCount = 0;

    protected:
        bool process(const ImageData& input, ImageData& output) override {
            ++executeCount;
            output = input;
            if (currentParams().value(QStringLiteral("rectangles")).toArray().isEmpty()) {
                emit errorOccurred(QStringLiteral("未设置裁剪区域"));
                return false;
            }
            output.setData(QStringLiteral("cropped"), true);
            return true;
        }
        QWidget* createConfigWidget() override {
            return nullptr;
        }
    };

    resetEngine();
    RunEngine& engine = RunEngine::instance();

    TestExecutionModule upstream(QStringLiteral("grab_in"));
    upstream.setInstanceName(QStringLiteral("grab_in"));
    upstream.outputTag = QStringLiteral("source_frame");
    QVERIFY(upstream.initialize());

    FakeCropModule crop(QStringLiteral("crop_need_input"));
    QVERIFY(crop.initialize());

    TestExecutionModule downstream(QStringLiteral("after_crop"));
    downstream.setInstanceName(QStringLiteral("after_crop"));
    QVERIFY(downstream.initialize());

    engine.addModule(&upstream);
    engine.addModule(&crop);
    engine.addModule(&downstream);

    // 1) 默认关闭交互暂停（CLI/Agent 无人值守模式）：不挂起，执行到空 CropImage 直接失败返回
    engine.setInteractiveInputPauseEnabled(false);
    QSignalSpy pauseSpy(&engine, &RunEngine::pauseHit);
    QSignalSpy finishSpy(&engine, &RunEngine::runFinished);
    engine.runOnce();
    QCOMPARE(pauseSpy.count(), 0);
    QCOMPARE(finishSpy.count(), 1);
    QCOMPARE(finishSpy.last().first().value<RunResult>().success, false);
    QVERIFY(!engine.isPaused());

    // 2) 开启 GUI 交互暂停：先运行上游 GrabImage，到达空 CropImage 时以 PauseReason::UserInput 暂停
    upstream.executeCount = 0;
    crop.executeCount = 0;
    downstream.executeCount = 0;
    pauseSpy.clear();
    finishSpy.clear();
    engine.setInteractiveInputPauseEnabled(true);
    struct ResetFlag {
        RunEngine& engine;
        ~ResetFlag() {
            engine.setInteractiveInputPauseEnabled(false);
        }
    } guard{engine};

    engine.runOnce();
    QCOMPARE(upstream.executeCount, 1);
    QCOMPARE(crop.executeCount, 0);
    QCOMPARE(downstream.executeCount, 0);
    QVERIFY(engine.isPaused());
    QCOMPARE(engine.pauseReason(), PauseReason::UserInput);
    QCOMPARE(pauseSpy.count(), 1);
    QCOMPARE(pauseSpy.first().at(0).toString(), QStringLiteral("crop_need_input"));
    QCOMPARE(pauseSpy.first().at(1).value<PauseReason>(), PauseReason::UserInput);
    QCOMPARE(finishSpy.count(), 0);

    // 3) 若未补齐裁剪框就点继续，应再次在 CropImage 边界暂停而不是崩溃或跳过
    engine.resume();
    QVERIFY(engine.isPaused());
    QCOMPARE(engine.pauseReason(), PauseReason::UserInput);
    QCOMPARE(crop.executeCount, 0);

    // 4) 补齐裁剪框后继续：CropImage 与下游完整执行并成功收尾
    crop.setParam(QStringLiteral("rectangles"), QVariantList{QVariantList{100.0, 100.0, 40.0, 40.0, 0.0}});
    engine.resume();
    QVERIFY(!engine.isPaused());
    QCOMPARE(crop.executeCount, 1);
    QCOMPARE(downstream.executeCount, 1);
    QCOMPARE(finishSpy.count(), 1);
    QCOMPARE(finishSpy.last().first().value<RunResult>().success, true);

    engine.clearModules();
}

QTEST_MAIN(TestRunEngine)
#include "test_runengine.moc"

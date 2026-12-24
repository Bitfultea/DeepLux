#include "RunEngine.h"

#include "FlowGraphAnalyzer.h"
#include "RunEngineInternal.h"
#include "base/ModuleBase.h"
#include "common/CancellationToken.h"
#include "common/Logger.h"
#include "display/DisplayData.h"
#include "display/IDisplayPort.h"
#include "interface/IModule.h"
#include "manager/GlobalVarManager.h"
#include "manager/PluginManager.h"
#include "model/Project.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutexLocker>
#include <QRandomGenerator>
#include <QSemaphore>
#include <QSet>
#include <QSharedPointer>
#include <QThread>
#include <QWaitCondition>
#include <algorithm>
#include <exception>
#include <functional>
#include <limits>

namespace DeepLux {

using namespace RunEngineDetail;

#ifdef DEEPLUX_BUILD_TESTS
namespace {
QMutex g_beforeFinalDisplayFrameHookMutex;
std::function<void()> g_beforeFinalDisplayFrameHook;
} // namespace

namespace RunEngineDetail {
std::atomic<int> g_parallelPoolStartCountForTest{0};

void invokeBeforeFinalDisplayFrameHookForTest() {
    std::function<void()> hook;
    {
        QMutexLocker locker(&g_beforeFinalDisplayFrameHookMutex);
        hook = g_beforeFinalDisplayFrameHook;
    }
    if (hook) {
        hook();
    }
}
} // namespace RunEngineDetail
#endif

#ifdef DEEPLUX_BUILD_TESTS
void resetParallelPoolStartCountForTest() {
    g_parallelPoolStartCountForTest.store(0, std::memory_order_release);
}

int parallelPoolStartCountForTest() {
    return g_parallelPoolStartCountForTest.load(std::memory_order_acquire);
}
#endif

RunEngine& RunEngine::instance() {
    static RunEngine instance;
    return instance;
}

std::unique_ptr<RunEngine> RunEngine::createInstance(const QString& flowId) {
    std::unique_ptr<RunEngine> engine(new RunEngine());
    engine->setFlowId(flowId);
    return engine;
}

void RunEngine::setFlowId(const QString& flowId) {
    m_flowId = flowId.isEmpty() ? QStringLiteral("main") : flowId;
}

bool RunEngine::loadedProjectMatches(const Project* project) const {
    if (!project)
        return false;
    QMutexLocker observationLocker(&m_runObservationMutex);
    return m_loadedProject == project && m_loadedProjectFingerprint == projectDigest(project);
}

RunEngine::RunEngine() : QObject(nullptr), m_cancellationToken(new CancellationToken(this)) {
    qRegisterMetaType<RunResult>("RunResult");
    qRegisterMetaType<RunResult>("DeepLux::RunResult");
    connect(
        this, &RunEngine::moduleStarted, this,
        [this](const QString& moduleId) {
            QMutexLocker locker(&m_runObservationMutex);
            if (!m_runObservation.finished)
                m_runObservation.currentModule = moduleId;
        },
        Qt::DirectConnection);
    connect(
        this, &RunEngine::moduleSkipped, this,
        [this](const QString& moduleId) {
            {
                QMutexLocker locker(&m_runObservationMutex);
                m_runPortOutputs.remove(moduleId);
            }
            invalidateModuleOutput(moduleId, /*markDirtyInStep=*/false);
        },
        Qt::DirectConnection);
    connect(
        this, &RunEngine::stateChanged, this,
        [this](RunState runState) {
            QMutexLocker locker(&m_runObservationMutex);
            if (!m_runObservation.runId.isEmpty() && !m_runObservation.finished && runState != RunState::Idle)
                m_runObservation.state = runState;
            if (!m_cycleSessionObservation.runId.isEmpty() && !m_cycleSessionObservation.finished) {
                m_cycleSessionObservation.state = runState;
                if (runState == RunState::Stopped) {
                    m_cycleSessionObservation.finished = true;
                    m_cycleSessionObservation.result.success = false;
                    m_cycleSessionObservation.result.errorCode = ExecError::Cancelled;
                    m_cycleSessionObservation.result.finishedTime = QDateTime::currentDateTime();
                }
            }
        },
        Qt::DirectConnection);
    connect(
        this, &RunEngine::runFinished, this, [this](const RunResult&) { clearActiveAgentFolderDeleteAuthorization(); },
        Qt::DirectConnection);
    connect(
        this, &RunEngine::runFinished, this,
        [this](const RunResult& result) {
            if (result.runId.isEmpty())
                return;
            QMutexLocker locker(&m_runObservationMutex);
            RunObservation finished =
                m_runObservation.runId == result.runId
                    ? m_runObservation
                    : (m_lastFinishedRun.runId == result.runId ? m_lastFinishedRun : RunObservation{});
            if (finished.runId.isEmpty())
                return;
            finished.runId = result.runId;
            finished.result = result;
            if (!finished.finished)
                finished.state = state();
            finished.finished = true;
            m_lastFinishedRun = finished;
            if (m_runObservation.runId == result.runId)
                m_runObservation = finished;
            if (m_cycleSessionObservation.runId == finished.sessionId && !m_cycleSessionObservation.finished &&
                state() != RunState::Running && state() != RunState::Paused) {
                m_cycleSessionObservation.finished = true;
                m_cycleSessionObservation.result = result;
                m_cycleSessionObservation.state = state();
            }
        },
        Qt::DirectConnection);
    // 后台执行（设计 §5.3）：PauseReason 在首次跨线程 queued 连接（Service/UI 的 pauseHit）
    // 之前完成注册，兼容 Qt5.15 的非自动注册行为。
    qRegisterMetaType<PauseReason>("PauseReason");
    qRegisterMetaType<PauseReason>("DeepLux::PauseReason");
    // 后台执行（设计 §4.2）：进程内随机盐，使 job token 不可伪造。
    m_jobSalt = QRandomGenerator::global()->generate64();
    m_cycleTimer = new QTimer(this);
    m_cycleTimer->setInterval(100);
    connect(m_cycleTimer, &QTimer::timeout, this, &RunEngine::onTimerTick);
    m_runPool.setMaxThreadCount(1);
    setParallelThreadCount(0);
    Logger::instance().info("Run engine initialized", "Run");
}

RunEngine::~RunEngine() {
    stop();
    // T2.1：有界诊断 + 继续等待。禁止 terminate/detach：池线程可能仍在访问模块与引擎。
    constexpr int kShutdownDiagnosticMs = 10000;
    if (!m_runPool.waitForDone(kShutdownDiagnosticMs)) {
        Logger::instance().warning(QString("Run pool did not finish within %1 ms during shutdown; continuing to wait")
                                       .arg(kShutdownDiagnosticMs),
                                   "Run");
        m_runPool.waitForDone(-1);
    }
    if (!m_parallelPool.waitForDone(kShutdownDiagnosticMs)) {
        Logger::instance().warning(
            QString("Parallel pool did not finish within %1 ms during shutdown; continuing to wait")
                .arg(kShutdownDiagnosticMs),
            "Run");
        m_parallelPool.waitForDone(-1);
    }
    releaseVariableExecutionLease();
    clearModuleTree();
    clearModules();
}

void RunEngine::setCycleMode(bool enabled) {
    m_runMode.store(static_cast<int>(enabled ? RunMode::RunCycle : RunMode::None), std::memory_order_release);
}

void RunEngine::clearActiveAgentFolderDeleteAuthorization() {
    QMutexLocker locker(&m_agentFolderDeleteAuthorizationMutex);
    m_activeAgentFolderDeleteAuthorization = {};
}

void RunEngine::clearActiveAgentFolderDeleteAuthorizationForPause() {
    QMutexLocker locker(&m_agentFolderDeleteAuthorizationMutex);
    const QJsonObject authorization = !m_activeAgentFolderDeleteAuthorization.isEmpty()
                                          ? m_activeAgentFolderDeleteAuthorization
                                          : m_cycleAgentFolderDeleteAuthorization;
    if (authorizationRequiresFreshResume(authorization)) {
        m_pausedAgentFolderDeleteConfirmationRequired = true;
        m_pausedAgentFolderDeleteAuthorizationId =
            authorization.value(QStringLiteral("executionAuthorizationId")).toString();
    }
    m_activeAgentFolderDeleteAuthorization = {};
}

QJsonObject RunEngine::folderDeleteAuthorizationForModule(const QString& moduleId) const {
    QMutexLocker locker(&m_agentFolderDeleteAuthorizationMutex);
    if (m_activeAgentFolderDeleteAuthorization.isEmpty())
        return {};

    const QJsonObject folders = m_activeAgentFolderDeleteAuthorization.value(QStringLiteral("folders")).toObject();
    const QJsonObject folder = folders.value(moduleId).toObject();
    QJsonObject authorization = m_activeAgentFolderDeleteAuthorization;
    authorization.remove(QStringLiteral("folders"));
    authorization.insert(QStringLiteral("active"), true);
    authorization.insert(QStringLiteral("authorized"), folders.contains(moduleId));
    authorization.insert(QStringLiteral("authorizedModuleId"), moduleId);
    authorization.insert(QStringLiteral("approvedOperation"), folder.value(QStringLiteral("operation")));
    authorization.insert(QStringLiteral("approvedConfiguredPath"), folder.value(QStringLiteral("configuredPath")));
    authorization.insert(QStringLiteral("targetExistsAtApproval"),
                         folder.value(QStringLiteral("targetExistsAtApproval")));
    authorization.insert(QStringLiteral("resolvedTarget"), folder.value(QStringLiteral("resolvedTarget")));
    return authorization;
}

QJsonObject RunEngine::fileOutputAuthorizationForModule(const QString& moduleId) const {
    QMutexLocker locker(&m_agentFolderDeleteAuthorizationMutex);
    if (m_activeAgentFolderDeleteAuthorization.isEmpty())
        return {};

    const QJsonObject fileOutputs =
        m_activeAgentFolderDeleteAuthorization.value(QStringLiteral("fileOutputs")).toObject();
    const QJsonObject fileOutput = fileOutputs.value(moduleId).toObject();
    QJsonObject authorization = m_activeAgentFolderDeleteAuthorization;
    authorization.remove(QStringLiteral("fileOutputs"));
    authorization.insert(QStringLiteral("active"), true);
    authorization.insert(QStringLiteral("authorized"), fileOutputs.contains(moduleId));
    authorization.insert(QStringLiteral("authorizedModuleId"), moduleId);
    authorization.insert(QStringLiteral("approvedPluginId"), fileOutput.value(QStringLiteral("pluginId")));
    authorization.insert(QStringLiteral("approvedParams"), fileOutput.value(QStringLiteral("params")));
    authorization.insert(QStringLiteral("approvedConfiguredPath"), fileOutput.value(QStringLiteral("configuredPath")));
    authorization.insert(QStringLiteral("resolvedTarget"), fileOutput.value(QStringLiteral("resolvedTarget")));
    return authorization;
}

void RunEngine::stopCycleTimer() {
    QTimer* timer = nullptr;
    {
        QMutexLocker locker(&m_lifecycleMutex);
        timer = m_cycleTimer;
    }
    if (!timer)
        return;
    if (QThread::currentThread() == timer->thread())
        timer->stop();
    else
        QMetaObject::invokeMethod(timer, "stop", Qt::QueuedConnection);
}

void RunEngine::setParallelThreadCount(int n) {
    // 默认上限 max(1, cores-1)
    const int cap = qMax(1, QThread::idealThreadCount() - 1);
    int threads = (n <= 0) ? cap : qBound(1, n, qMax(1, QThread::idealThreadCount()));
    QMutexLocker locker(&m_parallelMutex);
    m_parallelThreads = threads;
    m_parallelPool.setMaxThreadCount(threads);
}

int RunEngine::parallelThreadCount() const {
    QMutexLocker locker(&m_parallelMutex);
    return m_parallelThreads;
}

ExecutionResult RunEngine::executeParallel(const QStringList& names, const PortValueMap& sharedInput) {
    // 阶6 复核（四轮 P0-1）：公开并行原语与执行/维护共享排他租约——取租约期间
    // clearModules/loadProject 被拒绝（无 UAF），且不再无条件重置全局 token 撤销
    // 他人停止；token 重置在租约临界区内（此时无其它运行）。
    if (!tryAcquireLease()) {
        return ExecutionResult::fail(ExecError::Processing, tr("executeParallel: engine busy or stop pending"),
                                     QStringLiteral("lease"));
    }

    // 阶6 复核（三轮）：始终生成自己的局部 runId（不读 m_runId），连续独立调用不共享。
    const QString parallelRunId = QString::number(QDateTime::currentMSecsSinceEpoch()) + QLatin1Char('-') +
                                  QString::number(m_runSeq.fetch_add(1, std::memory_order_relaxed));
    CancellationToken* const parallelToken = m_cancellationToken;

    std::atomic<int> running{0};
    std::atomic<int> maxConcurrent{0};
    QMutex errMutex;
    bool haveError = false;
    ExecutionResult firstError;
    QMutex doneMutex;
    QWaitCondition doneCond;
    int finished = 0;

    QStringList validNames;
    QSet<ModuleBase*> selectedModules;
    for (const QString& name : names) {
        ModuleBase* module = getModule(name);
        if (!module)
            continue;
        if (selectedModules.contains(module)) {
            releaseLease();
            const QString diagnostic = QStringLiteral("duplicate_module_in_batch module=%1").arg(name);
            return ExecutionResult::fail(ExecError::DuplicateModuleInBatch,
                                         tr("并行批次包含重复模块实例：%1").arg(name), diagnostic);
        }
        selectedModules.insert(module);
        validNames.append(name);
    }

    QStringList parallelNames;
    QStringList serialNames;
    for (const QString& name : validNames) {
        (isParallelEligible(getModule(name)) ? parallelNames : serialNames).append(name);
    }

    // 不合资格模块留在线性回退路径，避免 GUI 亲和/阻塞/非线程安全模块进入池。
    for (const QString& name : parallelNames) {
        ModuleBase* mod = getModule(name);
        // 同一实例同刻仅一次：每个任务持有独立输入/输出副本
        // 每任务独立输入/输出副本（in/out 均为局部值）；sharedInput 只读。
#ifdef DEEPLUX_BUILD_TESTS
        g_parallelPoolStartCountForTest.fetch_add(1, std::memory_order_relaxed);
#endif
        m_parallelPool.start([this, mod, name, parallelRunId, parallelToken, &sharedInput, &running, &maxConcurrent,
                              &errMutex, &haveError, &firstError, &doneMutex, &doneCond, &finished]() {
            const int cur = ++running;
            int expected = maxConcurrent.load();
            while (cur > expected && !maxConcurrent.compare_exchange_weak(expected, cur)) {
            }

            PortValueMap in = sharedInput;
            PortValueMap out;
            ExecutionContext ctx;
            ctx.runId = parallelRunId;
            ctx.frameId = m_frameId.load(std::memory_order_relaxed);
            ctx.cancellationToken = parallelToken;
            logWorkerExecutionThread(name);
            const ExecutionResult r = executeModuleSafe(mod, in, out, ctx);
            --running;

            if (!r.success) {
                QMutexLocker locker(&errMutex);
                if (!haveError) {
                    haveError = true;
                    firstError = r;
                }
                if (parallelToken)
                    parallelToken->cancel(); // 取消同组剩余任务
            }

            QMutexLocker doneLocker(&doneMutex);
            ++finished;
            doneCond.wakeAll();
        });
    }

    {
        QMutexLocker locker(&doneMutex);
        while (finished < parallelNames.size())
            doneCond.wait(&doneMutex);
    }

    m_lastParallelMaxConcurrency.store(maxConcurrent.load(), std::memory_order_release);

    if (haveError) {
        releaseLease();
        return firstError;
    }

    QCoreApplication* app = QCoreApplication::instance();
    auto executeSerial = [&](ModuleBase* module, const QString& name) {
        PortValueMap inputs = sharedInput;
        PortValueMap outputs;
        ExecutionContext context;
        context.runId = parallelRunId;
        context.frameId = m_frameId.fetch_add(1, std::memory_order_relaxed);
        context.timestampMs = QDateTime::currentMSecsSinceEpoch();
        context.cancellationToken = parallelToken;
        const ExecutionAffinity affinity = executionAffinityFor(name, module);
        auto executeInline = [&]() {
            if (affinity == ExecutionAffinity::Worker && app && QThread::currentThread() != app->thread())
                logWorkerExecutionThread(name);
            return executeModuleSafe(module, inputs, outputs, context);
        };
        if (affinity == ExecutionAffinity::Worker || !app || QThread::currentThread() == app->thread())
            return executeInline();

        auto record = QSharedPointer<GuiDispatchRecord>::create();
#ifdef DEEPLUX_BUILD_TESTS
        const int timeoutMs = m_guiDispatchTimeoutMs.load(std::memory_order_acquire);
#else
        constexpr int timeoutMs = 5000;
#endif
        const quint64 generation = m_dispatchGeneration.load(std::memory_order_acquire);
        auto callback = [this, record, module, inputs, ctx = context, generation]() mutable {
            if (m_dispatchGeneration.load(std::memory_order_acquire) != generation) {
                record->phase.store(GuiDispatchRecord::Cancelled, std::memory_order_release);
#ifdef DEEPLUX_BUILD_TESTS
                m_guiDispatchLateDrops.fetch_add(1, std::memory_order_relaxed);
#endif
                record->done.release();
                return;
            }
            int expected = GuiDispatchRecord::Pending;
            if (!record->phase.compare_exchange_strong(expected, GuiDispatchRecord::Running)) {
#ifdef DEEPLUX_BUILD_TESTS
                m_guiDispatchLateDrops.fetch_add(1, std::memory_order_relaxed);
#endif
                record->done.release();
                return;
            }
            record->result = executeModuleSafe(module, inputs, record->outputs, ctx);
            record->phase.store(GuiDispatchRecord::Finished, std::memory_order_release);
            record->done.release();
        };
        if (!QMetaObject::invokeMethod(app, callback, Qt::QueuedConnection)) {
            const QString message = tr("GUI-thread module dispatch failed: %1").arg(name);
            Logger::instance().warning(message, "Run");
#ifdef DEEPLUX_BUILD_TESTS
            QMutexLocker locker(&m_guiDispatchMutex);
            m_lastGuiDispatchErrorCode = QStringLiteral("affinity_dispatch_failed");
#endif
            return ExecutionResult::fail(ExecError::Processing, message, QStringLiteral("affinity_dispatch_failed"));
        }
        if (record->done.tryAcquire(1, timeoutMs)) {
            if (record->phase.load(std::memory_order_acquire) == GuiDispatchRecord::Finished)
                return record->result;
#ifdef DEEPLUX_BUILD_TESTS
            QMutexLocker locker(&m_guiDispatchMutex);
            m_lastGuiDispatchErrorCode = QStringLiteral("affinity_dispatch_cancelled");
#endif
            return ExecutionResult::fail(ExecError::Processing,
                                         tr("GUI-thread module dispatch cancelled: %1").arg(name),
                                         QStringLiteral("affinity_dispatch_cancelled"));
        }

#ifdef DEEPLUX_BUILD_TESTS
        m_guiDispatchTimeoutHits.fetch_add(1, std::memory_order_relaxed);
#endif
        int expected = GuiDispatchRecord::Pending;
        const bool cancelled = record->phase.compare_exchange_strong(expected, GuiDispatchRecord::Cancelled);
        if (!cancelled && record->phase.load(std::memory_order_acquire) == GuiDispatchRecord::Running) {
#ifdef DEEPLUX_BUILD_TESTS
            m_guiDispatchRunningWaitHits.fetch_add(1, std::memory_order_relaxed);
#endif
            record->done.acquire();
        }
        const QString message = tr("GUI-thread module dispatch timed out: %1").arg(name);
        Logger::instance().warning(
            QString("GUI-thread module dispatch timed out after %1 ms: %2").arg(timeoutMs).arg(name), "Run");
#ifdef DEEPLUX_BUILD_TESTS
        QMutexLocker locker(&m_guiDispatchMutex);
        m_lastGuiDispatchErrorCode = QStringLiteral("affinity_dispatch_timeout");
#endif
        return ExecutionResult::fail(ExecError::Processing, message, QStringLiteral("affinity_dispatch_timeout"));
    };

    for (const QString& name : serialNames) {
        if (parallelToken && parallelToken->isCancelledFast()) {
            releaseLease();
            return ExecutionResult::fail(ExecError::Cancelled, tr("Parallel batch cancelled before serial fallback"),
                                         QStringLiteral("parallel_fallback_cancelled"));
        }
        ModuleBase* module = getModule(name);
        if (!module) {
            releaseLease();
            return ExecutionResult::fail(ExecError::Processing, tr("Parallel module is unavailable: %1").arg(name));
        }
        const ExecutionResult result = executeSerial(module, name);
        if (!result.success) {
            if (parallelToken)
                parallelToken->cancel();
            releaseLease();
            return result;
        }
    }

    releaseLease();
    return ExecutionResult::ok();
}

void RunEngine::runOnce() {
    if (isBusy()) {
        return;
    }

    QString reason;
    runOnceChecked(&reason);
}

bool RunEngine::runOnceChecked(QString* reason) {
    // 后台执行（设计 §4.2）：非所有者入口——external job 活跃时一律拒绝并给出原因。
    if (reason) {
        reason->clear();
    }
    if (m_externalJobActive.load(std::memory_order_acquire)) {
        if (reason) {
            *reason = QStringLiteral("external_job_active");
        }
        return false;
    }
    if (isBusy()) {
        if (reason) {
            *reason = QStringLiteral("engine_busy");
        }
        return false;
    }

    Logger::instance().info(tr("Starting single run"), "Run");
    // 阶6 八轮：Single 意图在锁内校验 Idle/Stopped。
    bool resuming = false;
    QString resumeModule;
    ImageData resumeData;
    RunMode mode = RunMode::RunOnce;
    if (!tryBeginForRun(RunIntent::Single, resuming, resumeModule, resumeData, mode)) {
        if (reason) {
            *reason = QStringLiteral("start_rejected");
        }
        return false;
    }
    executeAcquiredRun(resuming, resumeModule, resumeData, mode);
    return true;
}

bool RunEngine::runOnceAsync(QString* acceptedRunId, const QJsonObject& agentFolderAuthorization) {
    if (m_externalJobActive.load(std::memory_order_acquire) || isBusy())
        return false;
    if (acceptedRunId)
        acceptedRunId->clear();
    if (!executeRunAsync(RunIntent::Single, acceptedRunId, agentFolderAuthorization))
        return false;
    Logger::instance().info(tr("Starting single run"), "Run");
    return true;
}

bool RunEngine::stepOnce() {
    return stepOnce({});
}

bool RunEngine::stepOnce(const QJsonObject& authorization) {
    return stepOnceImpl(nullptr, authorization);
}

bool RunEngine::stepOnceForJob(const JobToken& token, QString* reason) {
    return stepOnceImpl(&token, {}, reason);
}

bool RunEngine::stepOnceForJob(const JobToken& token, const QJsonObject& authorization, const QString& requestedRunId,
                               const QString& sessionId, int maxCycles, QString* acceptedRunId, QString* reason) {
    return stepOnceImpl(&token, authorization, reason, acceptedRunId, sessionId, requestedRunId, maxCycles);
}

bool RunEngine::stepOnceImpl(const JobToken* token, const QJsonObject& authorization, QString* rejectReason,
                             QString* acceptedRunId, const QString& sessionId, const QString& requestedRunId,
                             int maxCycles) {
    if (acceptedRunId)
        acceptedRunId->clear();
    if (!token && (m_externalJobActive.load(std::memory_order_acquire) || isBusy()))
        return false;

    const QStringList validationErrors = validateFlow();
    if (!validationErrors.isEmpty()) {
        emit errorOccurred(validationErrors.join(QStringLiteral("\n")));
        return false;
    }

    {
        QReadLocker locker(&m_moduleLock);
        if (m_modules.isEmpty()) {
            RunResult result;
            result.success = false;
            result.runId = m_runId;
            result.errorCode = -1;
            result.errorMessage = tr("No modules to run");
            result.elapsedMs = 0;
            result.finishedTime = QDateTime::currentDateTime();
            emit runFinished(result);
            return false;
        }
    }

    // 阶6 复核（五轮 P1-3）：单步使用与完整运行相同的原子启动协议
    // （tryBeginExecution 在锁内提交 runMode/state/token），stop() 无法插在取权与
    // 提交之间；取权后才修改单步/控制状态。
    bool ignResuming = false;
    QString ignModule;
    ImageData ignData;
    RunMode ignMode = RunMode::RunOnce;
    if (!tryBeginForRun(RunIntent::Step, ignResuming, ignModule, ignData, ignMode, {}, {}, 0, authorization, token,
                        rejectReason, sessionId, requestedRunId, maxCycles)) {
        if (rejectReason && rejectReason->isEmpty())
            *rejectReason = QStringLiteral("start_rejected");
        return false;
    }
    if (acceptedRunId)
        *acceptedRunId = m_runId;
    // 后台执行（设计 §5.3）：单步与完整运行共用同一 RAII 收尾器（终态 Idle/Stopped，
    // Paused 不适用于单步），保证提前返回/异常也释放执行权；单步必须保留跨步控制图状态。
    ExecutionFinalizer finalizer(this, ExecutionOutcome::Failed, /*clearControlGraph=*/false,
                                 /*resetStepStateOnStop=*/true);
    emit stateChanged(state());
    emit runStarted();

    if (m_stepCurrentModuleName.isEmpty()) {
        clearOutputs();
        clearModuleOutputs();
        {
            QMutexLocker nodeOutputsLocker(&m_lifecycleMutex);
            m_nodeOutputs.clear();
        }
        buildModuleTree();
        if (!m_controlEdges.isEmpty()) {
            initializeControlQueue();
            m_stepCurrentModuleName = m_controlQueue.value(0);
        } else {
            QReadLocker locker(&m_moduleLock);
            m_stepCurrentModuleName =
                m_executionOrder.isEmpty() ? runtimeModuleName(m_modules.first()) : m_executionOrder.first();
        }
        m_stepPipelineData = ImageData();
    }

    if (m_stepCurrentModuleName.isEmpty()) {
        resetStepState();
        finalizer.finish(ExecutionOutcome::Failed);
        releaseVariableExecutionLease();
        return false;
    }

    const QString moduleToRun = m_stepCurrentModuleName;
    const bool usesControlGraph = !m_controlEdges.isEmpty();
    if (usesControlGraph && !m_controlQueue.isEmpty()) {
        m_controlQueue.takeFirst();
        if (m_reentrantModules.contains(moduleToRun))
            m_controlActivated.remove(moduleToRun);
    }
    m_currentModuleName = moduleToRun;
    // 阶段 B 复核: 单步与完整运行共用"执行或禁用旁路"入口
    executeOrBypassModule(moduleToRun, m_stepPipelineData);

    const bool success = m_lastExecuteResult;
    if (success) {
        if (usesControlGraph) {
            m_controlProcessed.insert(moduleToRun);
            activateControlSuccessors(moduleToRun);
            m_stepCurrentModuleName = m_controlQueue.value(0);
        } else {
            m_stepCurrentModuleName = getNextModule(moduleToRun, m_lastControlResult);
        }
        m_currentModuleName = m_stepCurrentModuleName;
        if (m_stepCurrentModuleName.isEmpty()) {
            if (usesControlGraph) {
                emitInactiveControlModules();
            }
            resetStepState();
        }
    } else {
        resetStepState();
    }

    const int elapsedMs = m_runStartTime.msecsTo(QDateTime::currentDateTime());
    updateStatistics(success, elapsedMs);

    RunResult result;
    result.runId = m_runId;
    result.success = success;
    result.errorCode = success ? 0 : -1;
    result.errorMessage =
        success ? QString()
                : (m_lastModuleError.isEmpty() ? tr("Step execution failed: %1").arg(moduleToRun) : m_lastModuleError);
    result.elapsedMs = elapsedMs;
    result.finishedTime = QDateTime::currentDateTime();
    // 阶6 复核（五轮 P1-3）：若停止发生在单步期间，终态保持 Stopped 并重置单步状态
    // （下次从流程起点开始）；否则保留跨步位置并置 Idle。
    // 后台执行（设计 §5.3）：stop 判定与单步态重置统一在 finalizeExecution 同一临界区完成
    // （t3 审查 O6，resetStepStateOnStop），不再在调用侧预先判定，消除检查后 stop 的窗口。
    std::optional<DisplayFrame> finalFrame = snapshotFinalDisplayFrame(m_runId);
    finalizer.finish(ExecutionOutcome::Completed);
    // 后台执行（设计 §7.1）：单步收尾同样在 runFinished 前发布带快照的最终帧。
    publishFinalDisplayFrame(std::move(finalFrame));
    if (!success) {
        const RunObservation failedObservation = runObservation(m_runId);
        result.failedModule = failedObservation.result.failedModule;
        result.failedPort = failedObservation.result.failedPort;
        result.diagnostics = failedObservation.result.diagnostics;
        if (failedObservation.result.errorCode != 0)
            result.errorCode = failedObservation.result.errorCode;
    }
    finalizer.finish(ExecutionOutcome::Completed);
    recordCompletedObservation(result, state());
    publishFinalDisplayFrame(std::move(finalFrame));
    emit runFinished(result);
    emit stateChanged(state());
    releaseVariableExecutionLease();
    return true;
}

void RunEngine::resetStepState() {
    m_stepCurrentModuleName.clear();
    m_stepPipelineData = ImageData();
    m_currentModuleName.clear();
    m_loopIndices.clear();
    clearControlQueue();
}

void RunEngine::start() {
    // 原生循环由引擎自身续跑；MainWindow 的 runFinished 回调不再负责重入。
    startCycle(nullptr, 100, true, true);
}

bool RunEngine::startCycle(QString* acceptedSessionId, int intervalMs, bool runFirstIterationImmediately,
                           bool scheduleNextAfterRunFinished, bool deferFirstIteration, int maxCycles,
                           const QJsonObject& agentFolderAuthorization) {
    if (acceptedSessionId)
        acceptedSessionId->clear();
    if (maxCycles < 0)
        return false;
    if (!agentFolderAuthorization.isEmpty() &&
        (maxCycles <= 0 ||
         agentFolderAuthorization.value(QStringLiteral("executionAuthorizationId")).toString().isEmpty() ||
         agentFolderAuthorization.value(QStringLiteral("confirmationId")).toString().isEmpty() ||
         agentFolderAuthorization.value(QStringLiteral("callId")).toString().isEmpty()))
        return false;
    QString startedSessionId;
    {
        QReadLocker locker(&m_moduleLock);
        if (m_modules.isEmpty()) {
            RunResult result;
            result.success = false;
            result.errorCode = -1;
            result.errorMessage = tr("No modules to run");
            result.elapsedMs = 0;
            result.finishedTime = QDateTime::currentDateTime();
            emit errorOccurred(result.errorMessage);
            emit runFinished(result);
            return false;
        }
    }

    // 阶6 复核（五轮）：检查+runMode/state 提交+resetStepState 全在同一临界区，
    // stop() 无法与清理交错；定时器仅在提交后仍为 Running 时启动（stop 介入则不启）。
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (m_externalJobActive.load(std::memory_order_acquire) || m_executing.load(std::memory_order_acquire) ||
            m_maintenance.load(std::memory_order_acquire) || m_stopPending || m_cycleFailureNotificationPending ||
            state() == RunState::Running || state() == RunState::Paused) {
            return false;
        }
        if (!GlobalVarManager::instance().beginExecutionLease())
            return false;
        m_variableExecutionLeaseHeld.store(true, std::memory_order_release);
        m_runMode.store(static_cast<int>(RunMode::RunCycle), std::memory_order_release);
        m_state.store(static_cast<int>(RunState::Running), std::memory_order_release);
        m_cycleMaxIterations = maxCycles;
        m_cycleAgentFolderDeleteAuthorization = agentFolderAuthorization;
        m_cycleSessionId = QString::number(QDateTime::currentMSecsSinceEpoch()) + QLatin1Char('-') +
                           QString::number(m_runSeq.fetch_add(1, std::memory_order_relaxed));
        startedSessionId = m_cycleSessionId;
        {
            QMutexLocker observationLocker(&m_runObservationMutex);
            m_cycleSessionObservation = RunObservation{};
            m_cycleSessionObservation.runId = m_cycleSessionId;
            m_cycleSessionObservation.sessionId = m_cycleSessionId;
            m_cycleSessionObservation.state = RunState::Running;
            m_cycleSessionObservation.maxCycles = maxCycles;
            m_cycleSessionObservation.startedTime = QDateTime::currentDateTime();
            m_cycleSessionObservation.project = m_loadedProject;
            m_cycleSessionObservation.projectFingerprint = m_loadedProjectFingerprint;
        }
        resetStepState();
    }
    // Each session owns its timer callback identity, so an already-posted timeout from a
    // stopped session cannot be mistaken for a tick in a newly-started session.
    auto* timer = new QTimer(this);
    timer->setObjectName(QStringLiteral("RunEngineCycleTimer"));
    timer->setInterval(qMax(1, intervalMs));
    timer->setSingleShot(scheduleNextAfterRunFinished);
    connect(timer, &QTimer::timeout, this, [this, startedSessionId]() { executeCycleTick(startedSessionId); });

    // 阶6 九轮：定时器启动+cycleStarted+日志与状态提交同转换；stop 介入则不启动、
    // 不发出误导信号/日志。
    bool started = false;
    int gen = 0;
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (state() == RunState::Running && m_cycleSessionId == startedSessionId && runMode() == RunMode::RunCycle) {
            if (m_cycleTimer) {
                m_cycleTimer->stop();
                m_cycleTimer->deleteLater();
            }
            m_cycleTimer = timer;
            m_scheduleCycleAfterRunFinished = scheduleNextAfterRunFinished;
            m_cycleFirstIterationDeferred = deferFirstIteration;
            m_cycleIntervalMs = qMax(1, intervalMs);
            if (!deferFirstIteration && (!scheduleNextAfterRunFinished || !runFirstIterationImmediately))
                timer->start();
            gen = m_lifecycleGeneration;
            started = true;
        }
    }
    if (!started) {
        QMutexLocker locker(&m_lifecycleMutex);
        if (m_cycleSessionId == startedSessionId)
            m_cycleAgentFolderDeleteAuthorization = {};
        timer->deleteLater();
        releaseVariableExecutionLease();
        return false;
    }
    // 阶6 十一轮：发通知前重验证 generation+状态；stop 介入则不逆序发 cycleStarted/日志。
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (m_lifecycleGeneration != gen || state() != RunState::Running) {
            return false;
        }
    }
    if (acceptedSessionId)
        *acceptedSessionId = startedSessionId;
    emit stateChanged(state());
    emit cycleStarted();
    Logger::instance().info(tr("Starting continuous run"), "Run");
    if (runFirstIterationImmediately)
        executeCycleTick(startedSessionId);
    return true;
}

bool RunEngine::continueDeferredCycle(const QString& sessionId) {
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (sessionId.isEmpty() || sessionId != m_cycleSessionId || runMode() != RunMode::RunCycle ||
            m_state.load(std::memory_order_acquire) == static_cast<int>(RunState::Stopped))
            return false;
        if (!m_cycleFirstIterationDeferred)
            return false;
        m_cycleFirstIterationDeferred = false;
        if (state() == RunState::Paused)
            return true;
        if (state() != RunState::Running)
            return false;
    }
    executeCycleTick(sessionId);
    return true;
}

void RunEngine::pause() {
    // 阶6 复核（四轮）：Running→Paused 检查+提交在同一临界区。
    {
        QMutexLocker locker(&m_lifecycleMutex);
        // 后台执行（设计 §4.2/§5.3）：external job 活跃时公开 pause() 拒绝；用户暂停走
        // pauseForJob() 的模块边界协议。
        if (m_externalJobActive.load(std::memory_order_acquire)) {
            return;
        }
        if (state() != RunState::Running) {
            return;
        }
        ++m_lifecycleGeneration; // 阶6 十一轮
        m_state.store(static_cast<int>(RunState::Paused), std::memory_order_release);
        clearActiveAgentFolderDeleteAuthorizationForPause();
    }
    stopCycleTimer();
    emit stateChanged(state());

    Logger::instance().info(tr("Run paused"), "Run");
}

void RunEngine::resume() {
    if (m_externalJobActive.load(std::memory_order_acquire))
        return;
    resumeExpected(resumeSnapshot());
}

RunResumeSnapshot RunEngine::resumeSnapshot() const {
    QMutexLocker lifecycleLocker(&m_lifecycleMutex);
    QMutexLocker observationLocker(&m_runObservationMutex);
    RunResumeSnapshot snapshot;
    snapshot.state = state();
    snapshot.lifecycleGeneration = m_lifecycleGeneration;
    const RunObservation& observation =
        (!m_cycleSessionObservation.runId.isEmpty() && !m_cycleSessionObservation.finished) ? m_cycleSessionObservation
                                                                                            : m_runObservation;
    snapshot.runId = observation.runId;
    snapshot.sessionId = observation.sessionId;
    snapshot.project = observation.project;
    snapshot.projectFingerprint = observation.projectFingerprint;
    return snapshot;
}

bool RunEngine::resumeExpected(const RunResumeSnapshot& expected, const QJsonObject& agentFolderAuthorization) {
    if (m_externalJobActive.load(std::memory_order_acquire))
        return false;
    if (expected.state != RunState::Paused)
        return false;

    bool hasPausedSegment = false;
    bool deferred = false;
    int generation = 0;
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (state() != RunState::Paused || m_lifecycleGeneration != expected.lifecycleGeneration ||
            m_executing.load(std::memory_order_acquire) || m_maintenance.load(std::memory_order_acquire))
            return false;
        if (!expected.sessionId.isEmpty()) {
            if (runMode() != RunMode::RunCycle || m_cycleSessionId != expected.sessionId ||
                expected.runId != expected.sessionId)
                return false;
        } else if (runMode() == RunMode::RunCycle || m_runId != expected.runId || expected.runId.isEmpty()) {
            return false;
        }
        hasPausedSegment = !m_pauseResumeModule.isEmpty() &&
                           (m_pauseReason == PauseReason::Breakpoint || m_pauseReason == PauseReason::User ||
                            m_pauseReason == PauseReason::UserInput);
        if (m_pausedAgentFolderDeleteConfirmationRequired) {
            const QString authorizationId =
                agentFolderAuthorization.value(QStringLiteral("executionAuthorizationId")).toString();
            if (authorizationId.isEmpty() || authorizationId == m_pausedAgentFolderDeleteAuthorizationId ||
                agentFolderAuthorization.value(QStringLiteral("confirmationId")).toString().isEmpty() ||
                agentFolderAuthorization.value(QStringLiteral("callId")).toString().isEmpty())
                return false;
        }
        if (!hasPausedSegment) {
            if (m_pausedAgentFolderDeleteConfirmationRequired) {
                if (runMode() == RunMode::RunCycle)
                    m_cycleAgentFolderDeleteAuthorization = agentFolderAuthorization;
                else {
                    QMutexLocker authorizationLocker(&m_agentFolderDeleteAuthorizationMutex);
                    m_activeAgentFolderDeleteAuthorization = agentFolderAuthorization;
                }
                m_pausedAgentFolderDeleteConfirmationRequired = false;
                m_pausedAgentFolderDeleteAuthorizationId.clear();
            }
            // 状态/身份/epoch 与 Running 转换在同一生命周期锁内复验。
            m_state.store(static_cast<int>(RunState::Running), std::memory_order_release);
            deferred = m_cycleFirstIterationDeferred;
            if (!deferred && m_cycleTimer)
                m_cycleTimer->start();
            generation = m_lifecycleGeneration;
        }
    }

    if (hasPausedSegment) {
        // tryBeginForRun 再次在同一生命周期锁内验证 session/run/epoch 后才取得执行权。
        return executeRun(RunIntent::Resume, expected.sessionId, expected.runId, expected.lifecycleGeneration,
                          agentFolderAuthorization);
    }

    Q_UNUSED(deferred);
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (m_lifecycleGeneration != generation || state() != RunState::Running)
            return false;
    }
    emit stateChanged(state());
    Logger::instance().info(tr("Run resumed"), "Run");
    return true;
}

bool RunEngine::tryBeginForRun(RunIntent intent, bool& resuming, QString& resumeModule, ImageData& resumeData,
                               RunMode& outMode, const QString& expectedCycleSessionId,
                               const QString& expectedResumeRunId, int expectedLifecycleGeneration,
                               const QJsonObject& agentFolderAuthorization, const JobToken* jobToken,
                               QString* rejectReason, const QString& sessionId, const QString& requestedRunId,
                               int maxCycles) {
    // 阶6 八轮（P1-1）：意图+预期状态校验、恢复判定、暂停数据转移、取执行权全部在
    // 同一临界区。stop() 后旧 resume/旧 tick 因预期状态不再满足而被拒绝，不会重启。
    // 后台执行（设计 §4.2/§5.3，t6 F1）：job 所有权/job 级取消标志校验、启动窗口钩子、
    // 复核与状态提交全部在本临界区内（递归锁允许钩子内 stop() 重入），不再存在
    // "复检解锁 → 另锁启动"的两段窗口：stop() 与该次启动严格串行。
    if (rejectReason) {
        rejectReason->clear();
    }
    QMutexLocker locker(&m_lifecycleMutex);
    if (jobToken) {
        if (!validateJobStartLocked(*jobToken, rejectReason)) {
            return false;
        }
        // 设计 §5.3 窗口屏障：钩子在"完成停止/owner/取消标志校验之后、状态提交之前"执行。
        // 钩子内 stop() 经递归锁重入并置 job 级取消标志；随后的同锁复核拒绝本次启动。
#ifdef DEEPLUX_BUILD_TESTS
        if (m_testBeforeJobStartHook) {
            m_testBeforeJobStartHook();
        }
#endif
        if (!validateJobStartLocked(*jobToken, rejectReason)) {
            return false;
        }
    }
    if (m_executing.load(std::memory_order_acquire) || m_maintenance.load(std::memory_order_acquire) ||
        m_projectSwitchInProgress.load(std::memory_order_acquire)) {
        if (rejectReason) {
            *rejectReason = m_projectSwitchInProgress.load(std::memory_order_relaxed)
                                ? QStringLiteral("project_switch_in_progress")
                                : QStringLiteral("engine_busy");
        }
        return false;
    }
    if (m_stopPending) {
        m_stopPending = false;
        if (rejectReason) {
            *rejectReason = jobToken ? QStringLiteral("external_job_cancelled") : QStringLiteral("stopped");
        }
        return false;
    }
    if (jobToken && !agentFolderAuthorization.isEmpty() &&
        ((!sessionId.isEmpty() && maxCycles <= 0) ||
         agentFolderAuthorization.value(QStringLiteral("executionAuthorizationId")).toString().isEmpty() ||
         agentFolderAuthorization.value(QStringLiteral("confirmationId")).toString().isEmpty() ||
         agentFolderAuthorization.value(QStringLiteral("callId")).toString().isEmpty())) {
        if (rejectReason)
            *rejectReason = QStringLiteral("authorization_invalid");
        return false;
    }
    const RunState st = state();
    // 后台执行（设计 §5.3）：暂停上下文可由断点或用户暂停建立；恢复时按原因决定是否
    // 跳过一次断点（m_skipBreakpointOnce 只对 Breakpoint 设置，保证下游模块恰执行一次）。
    const bool paused = !m_pauseResumeModule.isEmpty() &&
                        (m_pauseReason == PauseReason::Breakpoint || m_pauseReason == PauseReason::User ||
                         m_pauseReason == PauseReason::UserInput);
    bool fresh = false;
    switch (intent) {
    case RunIntent::Single:
        if (st != RunState::Idle && st != RunState::Stopped) {
            return false;
        }
        resuming = false;
        outMode = RunMode::RunOnce;
        fresh = true;
        break;
    case RunIntent::Step:
        // 阶6 九轮（P1-1）：单步 fresh 由 step 位置判定——同一流程连续单步共享
        // runId/累计状态，仅首步（无 step 位置）重置上下文。
        if (st != RunState::Idle && st != RunState::Stopped) {
            return false;
        }
        resuming = false;
        outMode = RunMode::RunOnce;
        fresh = m_stepCurrentModuleName.isEmpty();
        break;
    case RunIntent::CycleTick:
        if (st != RunState::Running || runMode() != RunMode::RunCycle ||
            (!expectedCycleSessionId.isEmpty() && expectedCycleSessionId != m_cycleSessionId) ||
            agentFolderAuthorization != m_cycleAgentFolderDeleteAuthorization ||
            (m_cycleMaxIterations <= 0 && !agentFolderAuthorization.isEmpty())) {
            return false;
        }
        resuming = false;
        outMode = RunMode::RunCycle;
        fresh = true;
        break;
    case RunIntent::Resume:
        if (st != RunState::Paused || !paused ||
            (expectedLifecycleGeneration != 0 && m_lifecycleGeneration != expectedLifecycleGeneration) ||
            (!expectedCycleSessionId.isEmpty() &&
             (runMode() != RunMode::RunCycle || m_cycleSessionId != expectedCycleSessionId)) ||
            (expectedCycleSessionId.isEmpty() &&
             (runMode() == RunMode::RunCycle || expectedResumeRunId.isEmpty() || m_runId != expectedResumeRunId))) {
            return false;
        }
        if (intent == RunIntent::Resume && m_pausedAgentFolderDeleteConfirmationRequired) {
            const QString authorizationId =
                agentFolderAuthorization.value(QStringLiteral("executionAuthorizationId")).toString();
            if (authorizationId.isEmpty() || authorizationId == m_pausedAgentFolderDeleteAuthorizationId ||
                agentFolderAuthorization.value(QStringLiteral("confirmationId")).toString().isEmpty() ||
                agentFolderAuthorization.value(QStringLiteral("callId")).toString().isEmpty())
                return false;
        }
        if (!expectedCycleSessionId.isEmpty() && !m_cycleAgentFolderDeleteAuthorization.isEmpty() &&
            !agentFolderAuthorization.isEmpty())
            m_cycleAgentFolderDeleteAuthorization = agentFolderAuthorization;
        resuming = true;
        outMode = m_pauseRunMode; // 阶6 八轮（P1-2）：还原暂停前模式
        resumeModule = m_pauseResumeModule;
        resumeData = m_pausePipelineData;
        if (m_breakpointPausedAt.isValid()) {
            const qint64 pausedMs = m_breakpointPausedAt.msecsTo(QDateTime::currentDateTime());
            if (pausedMs > 0) {
                m_runStartTime = m_runStartTime.addMSecs(pausedMs);
            }
        }
        m_pauseResumeModule.clear();
        m_pausePipelineData = ImageData();
        m_breakpointPausedAt = QDateTime();
        m_pausedAtBreakpoint = false;
        m_skipBreakpointOnce = (m_pauseReason == PauseReason::Breakpoint);
        m_pauseReason = PauseReason::None;
        m_userPauseRequested.store(false, std::memory_order_release);
        break;
    }
    if (intent == RunIntent::Single || intent == RunIntent::Step) {
        if (!GlobalVarManager::instance().beginExecutionLease())
            return false;
        m_variableExecutionLeaseHeld.store(true, std::memory_order_release);
    } else if (!m_variableExecutionLeaseHeld.load(std::memory_order_acquire)) {
        return false;
    }
    ++m_lifecycleGeneration; // 阶6 十一轮：取权是一次生命周期转换
    m_executing.store(true, std::memory_order_release);
    m_runMode.store(static_cast<int>(outMode), std::memory_order_release);
    m_state.store(static_cast<int>(RunState::Running), std::memory_order_release);
    if (m_cancellationToken) {
        m_cancellationToken->reset();
    }
    if (fresh) {
        m_invalidatedInStep.clear();
        m_runStartTime = QDateTime::currentDateTime();
        m_runAllSuccess = true;
        m_runFirstError.clear();
        m_runId = requestedRunId.isEmpty() ? QString::number(QDateTime::currentMSecsSinceEpoch()) + QLatin1Char('-') +
                                                 QString::number(m_runSeq.fetch_add(1, std::memory_order_relaxed))
                                           : requestedRunId;
        m_frameId.store(0, std::memory_order_release);
        m_lastParallelMaxConcurrency.store(0, std::memory_order_release);
        QMutexLocker observationLocker(&m_runObservationMutex);
        m_runObservation = RunObservation{};
        m_runObservation.runId = m_runId;
        m_runObservation.sessionId =
            !sessionId.isEmpty() ? sessionId : (outMode == RunMode::RunCycle ? m_cycleSessionId : QString());
        m_runObservation.maxCycles = maxCycles;
        m_runObservation.state = RunState::Running;
        m_runObservation.startedTime = m_runStartTime;
        m_runObservation.project = m_loadedProject;
        m_runObservation.projectFingerprint = m_loadedProjectFingerprint;
        m_runPortOutputs.clear();
        if (!sessionId.isEmpty()) {
            if (m_cycleSessionObservation.sessionId != sessionId) {
                m_cycleSessionObservation = RunObservation{};
                m_cycleSessionObservation.runId = sessionId;
                m_cycleSessionObservation.sessionId = sessionId;
                m_cycleSessionObservation.maxCycles = maxCycles;
                m_cycleSessionObservation.startedTime = m_runStartTime;
                m_cycleSessionObservation.project = m_loadedProject;
                m_cycleSessionObservation.projectFingerprint = m_loadedProjectFingerprint;
            }
            m_cycleSessionObservation.state = RunState::Running;
            m_cycleSessionObservation.lastIterationRunId = m_runId;
        } else if (outMode == RunMode::RunCycle) {
            m_cycleSessionObservation.lastIterationRunId = m_runId;
        }
    } else {
        QMutexLocker observationLocker(&m_runObservationMutex);
        m_runObservation.state = RunState::Running;
    }
    {
        QMutexLocker authorizationLocker(&m_agentFolderDeleteAuthorizationMutex);
        m_activeAgentFolderDeleteAuthorization = agentFolderAuthorization;
    }
    if (intent == RunIntent::Resume && m_pausedAgentFolderDeleteConfirmationRequired) {
        m_pausedAgentFolderDeleteConfirmationRequired = false;
        m_pausedAgentFolderDeleteAuthorizationId.clear();
    }
    return true;
}

void RunEngine::recordCompletedObservation(const RunResult& result, RunState finalState) {
    QMutexLocker observationLocker(&m_runObservationMutex);
    if (m_runObservation.runId != result.runId)
        return;
    m_runObservation.result = result;
    m_runObservation.finished = true;
    m_runObservation.state = finalState;
    m_lastFinishedRun = m_runObservation;
    {
        QMutexLocker valueLocker(&m_outputMutex);
        QMutexLocker imageLocker(&m_lastOutputMutex);
        m_lastFinishedValues = m_outputMap;
        m_lastFinishedImages = m_moduleOutputs;
        m_lastFinishedPortOutputs = m_runPortOutputs;
    }
    if (m_cycleSessionObservation.runId == m_runObservation.sessionId) {
        m_cycleSessionObservation.state = finalState;
        m_cycleSessionObservation.lastCompletedRunId = result.runId;
        if (result.success) {
            m_cycleSessionObservation.lastSuccessfulRunId = result.runId;
            ++m_cycleSessionObservation.completedCycles;
            if (m_cycleSessionObservation.maxCycles > 0 &&
                m_cycleSessionObservation.completedCycles >= m_cycleSessionObservation.maxCycles) {
                m_cycleSessionObservation.finished = true;
                m_cycleSessionObservation.state = finalState;
                m_cycleSessionObservation.result = result;
            }
        } else if (m_cycleSessionObservation.maxCycles > 0) {
            m_cycleSessionObservation.finished = true;
            m_cycleSessionObservation.state = RunState::Stopped;
            m_cycleSessionObservation.result = result;
        }
    }
}

RunEngine::ExecutionFinalizer::ExecutionFinalizer(RunEngine* engine, ExecutionOutcome outcome, bool clearControlGraph,
                                                  bool resetStepStateOnStop)
    : m_engine(engine), m_outcome(outcome), m_clearControlGraph(clearControlGraph),
      m_resetStepStateOnStop(resetStepStateOnStop) {}

RunEngine::ExecutionFinalizer::~ExecutionFinalizer() {
    finish(m_outcome);
}

void RunEngine::ExecutionFinalizer::finish(ExecutionOutcome outcome) {
    m_outcome = outcome;
    if (m_done)
        return;
    m_done = true;
    if (m_engine)
        m_engine->finalizeExecution(outcome, m_clearControlGraph, m_resetStepStateOnStop);
}

void RunEngine::finalizeExecution(ExecutionOutcome outcome, bool clearControlGraph, bool resetStepStateOnStop) {
    // 后台执行（设计 §5.3）：收尾前先跑测试钩子（用于把 stop 落在收尾窗口内的确定性用例），
    // 钩子在锁外执行，stop() 可正常获取生命周期锁。
#ifdef DEEPLUX_BUILD_TESTS
    if (m_testFinalizeHook) {
        m_testFinalizeHook();
    }
#endif
    // 阶6 七轮（P0-1）：清理+最终状态提交+执行权释放同一临界区，避免"先释放执行权
    // 再设 Idle"窗口被新一轮运行插入后覆盖；stop 判定与终态提交同锁，保证 stop 优先。
    QMutexLocker locker(&m_lifecycleMutex);
    if (m_finalizedGeneration == m_lifecycleGeneration)
        return;
    ++m_lifecycleGeneration;
    m_finalizedGeneration = m_lifecycleGeneration;
    if (outcome == ExecutionOutcome::Paused) {
        if (m_stopPending || state() == RunState::Stopped) {
            m_stopPending = false;
            clearBreakpointPauseState();
            m_executing.store(false, std::memory_order_release);
            m_state.store(static_cast<int>(RunState::Stopped), std::memory_order_release);
        } else {
            m_pauseRunMode = runMode();
            m_userPauseRequested.store(false, std::memory_order_release);
            m_executing.store(false, std::memory_order_release);
            m_state.store(static_cast<int>(RunState::Paused), std::memory_order_release);
        }
        return;
    }
    if (clearControlGraph)
        clearControlQueue();
    clearBreakpointPauseState();
    const bool stopped = m_stopPending || state() == RunState::Stopped || outcome == ExecutionOutcome::Stopped;
    m_stopPending = false;
    if (stopped && resetStepStateOnStop)
        resetStepState();
    m_executing.store(false, std::memory_order_release);
    if (stopped) {
        m_state.store(static_cast<int>(RunState::Stopped), std::memory_order_release);
    } else if (outcome == ExecutionOutcome::Completed && runMode() == RunMode::RunCycle) {
        m_state.store(static_cast<int>(RunState::Running), std::memory_order_release);
    } else {
        if (outcome == ExecutionOutcome::Failed && runMode() == RunMode::RunCycle) {
            stopCycleTimer();
            m_runMode.store(static_cast<int>(RunMode::None), std::memory_order_release);
        }
        m_state.store(static_cast<int>(RunState::Idle), std::memory_order_release);
    }
}

void RunEngine::finalizeRunTail(ExecutionFinalizer& finalizer, const RunResult& result) {
    const std::optional<DisplayFrame> finalFrame = snapshotFinalDisplayFrame(result.runId);
    finalizer.finish(ExecutionOutcome::Completed);
    recordCompletedObservation(result, state());
    // 原生 Cycle 在两轮之间仍持有全局变量执行租约；下一次 CycleTick 复用该租约。
    // 非循环运行必须先释放租约，才能在最终帧发布窗口接受下一轮；旧帧随后由 runId 校验丢弃。
    const bool retainCycleLease = result.success && runMode() == RunMode::RunCycle && state() == RunState::Running;
    if (!retainCycleLease)
        releaseVariableExecutionLease();
    publishFinalDisplayFrame(finalFrame);
}

#ifdef DEEPLUX_BUILD_TESTS
void RunEngine::setFinalizeHookForTest(std::function<void()> hook) {
    m_testFinalizeHook = std::move(hook);
}

#ifdef DEEPLUX_BUILD_TESTS
void RunEngine::setBeforeFinalDisplayFrameHookForTest(std::function<void()> hook) {
    QMutexLocker locker(&g_beforeFinalDisplayFrameHookMutex);
    g_beforeFinalDisplayFrameHook = std::move(hook);
}

void RunEngine::clearBeforeFinalDisplayFrameHookForTest() {
    QMutexLocker locker(&g_beforeFinalDisplayFrameHookMutex);
    g_beforeFinalDisplayFrameHook = nullptr;
}
#endif

void RunEngine::clearFinalizeHookForTest() {
    m_testFinalizeHook = nullptr;
}

void RunEngine::setExecutionFaultInjectionForTest(std::function<void()> hook) {
    m_testFaultInjection = std::move(hook);
}

void RunEngine::clearExecutionFaultInjectionForTest() {
    m_testFaultInjection = nullptr;
}
#endif

bool RunEngine::tryAcquireLease() {
    // 公开并行原语 executeParallel 的排他租约：与执行/维护互斥，且**循环运行/
    // 断点暂停期间拒绝**（P1-4 隔离语义）；取租约时重置 token（此时无其它运行）。
    // 后台执行（设计 §4.2）：external job 活跃时公开并行原语同样拒绝（只有所有者可执行）。
    QMutexLocker locker(&m_lifecycleMutex);
    if (m_externalJobActive.load(std::memory_order_acquire) || m_executing.load(std::memory_order_acquire) ||
        m_maintenance.load(std::memory_order_acquire) || state() == RunState::Running || state() == RunState::Paused ||
        (m_projectSwitchInProgress.load(std::memory_order_acquire) &&
         m_projectSwitchOwnerThread != std::this_thread::get_id())) {
        return false;
    }
    if (m_stopPending) {
        m_stopPending = false;
        return false;
    }
    if (!GlobalVarManager::instance().beginExecutionLease())
        return false;
    m_variableExecutionLeaseHeld.store(true, std::memory_order_release);
    m_executing.store(true, std::memory_order_release);
    if (m_cancellationToken) {
        m_cancellationToken->reset();
    }
    return true;
}

void RunEngine::releaseLease() {
    {
        QMutexLocker locker(&m_lifecycleMutex);
        m_stopPending = false;
        m_executing.store(false, std::memory_order_release);
    }
    releaseVariableExecutionLease();
}

bool RunEngine::tryAcquireMaintenance() {
    // 模块维护租约：与执行/其它维护互斥；持有期间 tryBeginExecution 拒绝，
    // 保证维护期间无运行启动（消除 check-then-act 悬空指针/混合工程）。
    // 后台执行（设计 §4.2）：external job 租约期间 loadProject/addModule/removeModule/
    // clearModules 一律拒绝（ProjectManager 的工程切换因此被挡）。
    QMutexLocker locker(&m_lifecycleMutex);
    if (m_externalJobActive.load(std::memory_order_acquire) || m_executing.load(std::memory_order_acquire) ||
        m_maintenance.load(std::memory_order_acquire) || state() == RunState::Running || state() == RunState::Paused) {
        return false;
    }
    m_maintenance = true;
    return true;
}

RunEngine::ProjectMutationResult RunEngine::withProjectMutationLease(const std::function<bool()>& mutation) {
    if (!mutation || !tryAcquireMaintenance())
        return ProjectMutationResult::Busy;
    bool applied = false;
    try {
        applied = mutation();
    } catch (...) {
        releaseMaintenance();
        throw;
    }
    releaseMaintenance();
    return applied ? ProjectMutationResult::Applied : ProjectMutationResult::Rejected;
}

RunEngine::ProjectMutationResult RunEngine::withProjectSwitch(const std::function<bool()>& switchOperation) {
    if (!switchOperation)
        return ProjectMutationResult::Rejected;
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (m_externalJobActive.load(std::memory_order_acquire) || m_executing.load(std::memory_order_acquire) ||
            m_maintenance.load(std::memory_order_acquire) ||
            m_projectSwitchInProgress.load(std::memory_order_acquire) || state() == RunState::Running ||
            state() == RunState::Paused)
            return ProjectMutationResult::Busy;
        m_projectSwitchOwnerThread = std::this_thread::get_id();
        m_projectSwitchInProgress.store(true, std::memory_order_release);
    }
    bool applied = false;
    try {
        applied = switchOperation();
    } catch (...) {
        QMutexLocker locker(&m_lifecycleMutex);
        m_projectSwitchInProgress.store(false, std::memory_order_release);
        m_projectSwitchOwnerThread = std::thread::id{};
        throw;
    }
    {
        QMutexLocker locker(&m_lifecycleMutex);
        m_projectSwitchInProgress.store(false, std::memory_order_release);
        m_projectSwitchOwnerThread = std::thread::id{};
    }
    return applied ? ProjectMutationResult::Applied : ProjectMutationResult::Rejected;
}

void RunEngine::releaseMaintenance() {
    QMutexLocker locker(&m_lifecycleMutex);
    // 阶6 七轮（P2-6）：维护期间收到的停止请求在此补做清理，避免被丢弃。
    if (m_stopPending) {
        ++m_lifecycleGeneration; // 阶6 十一轮：维护期停止补清理是一次转换
        m_stopPending = false;
        clearBreakpointPauseState();
        resetStepState();
    }
    m_maintenance = false;
}

void RunEngine::setInnerPauseLocked(const QString& mod, const ImageData& data, PauseReason reason) {
    // 阶6 五轮：内层只在此锁内写暂停态；stop() 同锁清理，消除 QString/ImageData
    // 并发读清空 UB。后台执行（设计 §5.3）：用户暂停复用同一暂停上下文，用 reason 区分。
    QMutexLocker locker(&m_lifecycleMutex);
    m_pauseResumeModule = mod;
    m_pausePipelineData = data;
    m_breakpointPausedAt = QDateTime::currentDateTime();
    m_pauseReason = reason;
    // isPausedAtBreakpoint() 仍只在断点原因时为真（UI/Service 用 pauseReason 判提示）。
    m_pausedAtBreakpoint = (reason == PauseReason::Breakpoint);
    if (reason == PauseReason::User) {
        m_userPauseRequested.store(false, std::memory_order_release);
    }
}

void RunEngine::finalizeAbortedRun(RunMode mode, const RunResult& result, bool retainCycleSession) {
    // 阶6 五轮：空模块/校验失败早退的原子收尾——在锁内判定是否已有 stop()，
    // 不覆盖 Stopped；仅无停止时复位 Idle，防状态卡死/停止丢失。
    QMutexLocker locker(&m_lifecycleMutex);
    ++m_lifecycleGeneration; // 阶6 十一轮：中止收尾是一次生命周期转换
    m_finalizedGeneration = m_lifecycleGeneration;
    const bool wasStopped = (state() == RunState::Stopped) || m_stopPending;
    clearControlQueue();
    clearBreakpointPauseState();
    m_stopPending = false;
    if (mode == RunMode::RunCycle && !retainCycleSession) {
        stopCycleTimer();
        m_runMode.store(static_cast<int>(RunMode::None), std::memory_order_release);
    }
    const RunState resultState =
        wasStopped ? RunState::Stopped : (retainCycleSession ? RunState::Running : RunState::Idle);
    m_state.store(static_cast<int>(resultState), std::memory_order_release);
    recordCompletedObservation(result, state());
    m_executing.store(false, std::memory_order_release);
}

bool RunEngine::retainsCycleSessionAfterFailure() {
    QMutexLocker locker(&m_lifecycleMutex);
    return m_scheduleCycleAfterRunFinished;
}

bool RunEngine::takeUserPauseRequest(const QString& moduleName, const ImageData& data) {
    // 设计 §5.3：模块边界检查并消费用户暂停请求（check-then-act 在同一临界区）。
    QMutexLocker locker(&m_lifecycleMutex);
    if (!m_userPauseRequested.load(std::memory_order_acquire)) {
        return false;
    }
    setInnerPauseLocked(moduleName, data, PauseReason::User);
    return true;
}

bool RunEngine::lifecycleBusyLocked() {
    QMutexLocker locker(&m_lifecycleMutex);
    return m_executing.load(std::memory_order_acquire) || m_maintenance.load(std::memory_order_acquire) ||
           state() == RunState::Running || state() == RunState::Paused;
}

void RunEngine::stop() {
    stopCycleTimer();
    bool finishPausedRun = false;
    bool finishPausedRunExternallyOwned = false;
    bool stoppedCycle = false;
    RunResult pausedCancellation{};

    // 阶6 复核（二轮）：不在取锁前按 Stopped 提前返回（否则会丢失对"已声明开始、
    // 尚未取执行权"运行的停止请求）。状态转换与清理决策全部在生命周期锁内：
    // 有执行权持有者时置 m_stopPending 令其自行退出/放弃；否则就地清理。
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (m_cycleFailureNotificationPending)
            return;
        const bool stoppingCycle = runMode() == RunMode::RunCycle;
        finishPausedRunExternallyOwned = m_externalJobActive.load(std::memory_order_acquire);
        m_cycleAgentFolderDeleteAuthorization = {};
        finishPausedRun = state() == RunState::Paused && !m_executing.load(std::memory_order_acquire);
        ++m_lifecycleGeneration; // 阶6 十一轮：停止是一次生命周期转换
        // T2.2：停止使所有尚未开始的 GUI 回投作废（迟到回调只丢弃，不执行模块）。
        m_dispatchGeneration.fetch_add(1, std::memory_order_acq_rel);
        m_state.store(static_cast<int>(RunState::Stopped), std::memory_order_release);
        m_runMode.store(static_cast<int>(RunMode::None), std::memory_order_release);
        m_pausedAgentFolderDeleteConfirmationRequired = false;
        m_pausedAgentFolderDeleteAuthorizationId.clear();
        if (m_cancellationToken) {
            m_cancellationToken->cancel();
        }
        // 后台执行（设计 §5.3）：job 级取消标志覆盖 Cycle 两轮之间的窗口，旧 job 不能清除它；
        // 同时清除用户暂停请求，防止旧 resume 重启。
        if (m_externalJobActive.load(std::memory_order_acquire)) {
            m_externalJobCancelRequested = true;
        }
        m_userPauseRequested.store(false, std::memory_order_release);
        if (m_executing.load(std::memory_order_acquire)) {
            m_stopPending = true;
        } else if (m_maintenance.load(std::memory_order_acquire)) {
            // 阶6 七轮（P2-6）：维护期间不并发清理，但保留 stopPending，由
            // releaseMaintenance() 补做停止清理（addModule 等路径不自行清理）。
            m_stopPending = true;
        } else {
            m_stopPending = false;
            clearBreakpointPauseState();
            resetStepState();
        }
        if (finishPausedRun) {
            {
                QMutexLocker observationLocker(&m_runObservationMutex);
                if (!m_runObservation.runId.isEmpty() && !m_runObservation.finished) {
                    pausedCancellation.runId = m_runObservation.runId;
                    pausedCancellation.success = false;
                    pausedCancellation.errorCode = ExecError::Cancelled;
                    pausedCancellation.errorMessage = tr("Run cancelled while paused");
                    pausedCancellation.elapsedMs = m_runObservation.startedTime.msecsTo(QDateTime::currentDateTime());
                    pausedCancellation.finishedTime = QDateTime::currentDateTime();
                }
            }
            if (!pausedCancellation.runId.isEmpty())
                recordCompletedObservation(pausedCancellation, RunState::Stopped);
        }
        if (stoppingCycle) {
            {
                QMutexLocker observationLocker(&m_runObservationMutex);
                if (m_cycleSessionObservation.runId == m_cycleSessionId && !m_cycleSessionObservation.finished) {
                    m_cycleSessionObservation.finished = true;
                    m_cycleSessionObservation.state = RunState::Stopped;
                    m_cycleSessionObservation.result.runId = m_cycleSessionObservation.runId;
                    m_cycleSessionObservation.result.success = false;
                    m_cycleSessionObservation.result.errorCode = ExecError::Cancelled;
                    m_cycleSessionObservation.result.errorMessage = tr("Cycle session cancelled by user");
                    m_cycleSessionObservation.result.finishedTime = QDateTime::currentDateTime();
                }
            }
            m_cycleSessionId.clear();
            m_cycleAgentFolderDeleteAuthorization = {};
            stoppedCycle = true;
        }
    }

    if (stoppedCycle)
        emit cycleStopped();
    if (finishPausedRun && !finishPausedRunExternallyOwned && !pausedCancellation.runId.isEmpty())
        emit runFinished(pausedCancellation);
    emit stateChanged(state());

    if (!m_executing.load(std::memory_order_acquire))
        releaseVariableExecutionLease();

    Logger::instance().info(tr("Run stopped"), "Run");
}

bool RunEngine::isPausedAtBreakpoint() const {
    QMutexLocker locker(&m_lifecycleMutex);
    return m_pausedAtBreakpoint;
}

QString RunEngine::cycleSessionId() const {
    QMutexLocker locker(&m_lifecycleMutex);
    return m_cycleSessionId;
}

bool RunEngine::refreshCycleProjectSnapshot(const QString& sessionId, Project* project) {
    if (!project)
        return false;
    QMutexLocker lifecycleLocker(&m_lifecycleMutex);
    if (sessionId.isEmpty() || sessionId != m_cycleSessionId || runMode() != RunMode::RunCycle ||
        (state() != RunState::Running && state() != RunState::Paused))
        return false;
    QMutexLocker observationLocker(&m_runObservationMutex);
    const QByteArray digest = projectDigest(project);
    if (!m_cycleSessionObservation.runId.isEmpty() && m_cycleSessionObservation.runId == sessionId) {
        m_cycleSessionObservation.project = project;
        m_cycleSessionObservation.projectFingerprint = digest;
    }
    if (m_runObservation.sessionId == sessionId) {
        m_runObservation.project = project;
        m_runObservation.projectFingerprint = digest;
    }
    m_loadedProject = project;
    m_loadedProjectFingerprint = digest;
    return true;
}

PauseReason RunEngine::pauseReason() const {
    QMutexLocker locker(&m_lifecycleMutex);
    return m_pauseReason;
}

void RunEngine::setInteractiveInputPauseEnabled(bool enabled) {
    m_interactiveInputPauseEnabled.store(enabled, std::memory_order_release);
}

bool RunEngine::isInteractiveInputPauseEnabled() const {
    return m_interactiveInputPauseEnabled.load(std::memory_order_acquire);
}

bool RunEngine::nextStepModuleNeedsUserInput(QString* moduleName) const {
    if (moduleName) {
        moduleName->clear();
    }
    QString candidate;
    {
        QMutexLocker locker(&m_lifecycleMutex);
        candidate = m_stepCurrentModuleName;
    }
    if (candidate.isEmpty()) {
        QReadLocker locker(&m_moduleLock);
        if (m_modules.isEmpty()) {
            return false;
        }
        candidate = m_executionOrder.isEmpty() ? runtimeModuleName(m_modules.first()) : m_executionOrder.first();
    }
    if (candidate.isEmpty() || isModuleDisabled(candidate)) {
        return false;
    }
    ModuleBase* module = getModule(candidate);
    if (!moduleNeedsUserInput(module)) {
        return false;
    }
    if (moduleName) {
        *moduleName = candidate;
    }
    return true;
}

void RunEngine::requestCancellation() {
    if (m_cancellationToken) {
        m_cancellationToken->cancel();
    }
    stop();
}

// ---------------------------------------------------------------------------
// 后台执行（设计 §4.2/§5.3）：external job 租约、所有者入口与 job 级取消标志
// ---------------------------------------------------------------------------

bool RunEngine::beginExternalJob(JobToken* token, QString* reason) {
    if (reason) {
        reason->clear();
    }
    QMutexLocker locker(&m_lifecycleMutex);
    if (m_externalJobActive.load(std::memory_order_acquire)) {
        if (reason) {
            *reason = QStringLiteral("external_job_active");
        }
        return false;
    }
    // 设计 §4.2：beginExternalJob() 在引擎已执行/维护时失败；由 Service 显式上报。
    if (m_executing.load(std::memory_order_acquire) || m_maintenance.load(std::memory_order_acquire) ||
        m_projectSwitchInProgress.load(std::memory_order_acquire) || state() == RunState::Running ||
        state() == RunState::Paused) {
        if (reason) {
            *reason = QStringLiteral("engine_busy");
        }
        return false;
    }

    JobToken fresh;
    fresh.id = ++m_externalJobSeq;
    fresh.salt = m_jobSalt;
    m_externalJobOwner = fresh;
    m_externalJobCancelRequested = false; // 新 job 才允许复位 job 级取消标志
    m_externalJobActive.store(true, std::memory_order_release);
    if (token) {
        *token = fresh;
    }
    return true;
}

bool RunEngine::prepareExternalJobObservation(const JobToken& token, const QString& runId, const QString& sessionId,
                                              int maxCycles) {
    if (runId.isEmpty() || maxCycles < 0)
        return false;
    QMutexLocker lifecycleLocker(&m_lifecycleMutex);
    if (!m_externalJobActive.load(std::memory_order_acquire) || !token.isValid() || !(token == m_externalJobOwner) ||
        m_externalJobCancelRequested || m_executing.load(std::memory_order_acquire) ||
        m_maintenance.load(std::memory_order_acquire))
        return false;

    // Publish the accepted identity before the Service start handshake settles. The actual
    // tryBeginForRun transition replaces this pending snapshot atomically when execution takes ownership.
    QMutexLocker observationLocker(&m_runObservationMutex);
    RunObservation observation;
    observation.runId = runId;
    observation.sessionId = sessionId;
    observation.maxCycles = maxCycles;
    observation.state = RunState::Running;
    observation.startedTime = QDateTime::currentDateTime();
    observation.project = m_loadedProject;
    observation.projectFingerprint = m_loadedProjectFingerprint;
    m_runObservation = observation;
    if (!sessionId.isEmpty()) {
        RunObservation session;
        session.runId = sessionId;
        session.sessionId = sessionId;
        session.maxCycles = maxCycles;
        session.state = RunState::Running;
        session.startedTime = observation.startedTime;
        session.project = m_loadedProject;
        session.projectFingerprint = m_loadedProjectFingerprint;
        m_cycleSessionObservation = session;
    }
    return true;
}

void RunEngine::notifyExternalCycleStopped() {
    emit cycleStopped();
}

void RunEngine::finishPendingExternalJobObservation(const JobToken& token, const QString& runId,
                                                    const QString& sessionId, bool stopped, const QString& error) {
    QMutexLocker lifecycleLocker(&m_lifecycleMutex);
    if (!m_externalJobActive.load(std::memory_order_acquire) || !token.isValid() || !(token == m_externalJobOwner))
        return;

    QMutexLocker observationLocker(&m_runObservationMutex);
    auto finish = [&](RunObservation& observation, const QString& observationId) {
        if (observation.finished || observationId.isEmpty() || observation.runId != observationId)
            return;
        RunResult result{};
        result.success = false;
        result.errorCode = stopped ? ExecError::Cancelled : ExecError::Processing;
        result.errorMessage = error.isEmpty() ? (stopped ? QStringLiteral("Run cancelled before execution started")
                                                         : QStringLiteral("Run failed before execution started"))
                                              : error;
        result.elapsedMs =
            observation.startedTime.isValid() ? observation.startedTime.msecsTo(QDateTime::currentDateTime()) : 0;
        result.finishedTime = QDateTime::currentDateTime();
        result.runId = observationId;
        observation.result = result;
        observation.finished = true;
        observation.state = RunState::Stopped;
        m_lastFinishedRun = observation;
    };

    finish(m_runObservation, runId);
    if (!sessionId.isEmpty())
        finish(m_cycleSessionObservation, sessionId);
}

bool RunEngine::endExternalJob(const JobToken& token) {
    QMutexLocker locker(&m_lifecycleMutex);
    if (!m_externalJobActive.load(std::memory_order_acquire) || !token.isValid() || !(token == m_externalJobOwner)) {
        return false; // 重复/过期/伪造 token 无效
    }
    m_externalJobActive.store(false, std::memory_order_release);
    m_externalJobOwner = JobToken{};
    m_externalJobCancelRequested = false;
    m_userPauseRequested.store(false, std::memory_order_release);
    // t6 O1：租约结束不得留下“无恢复上下文、无法再 resume”的 Paused 引擎；
    // 正常路径下 Service 会在结束租约前恢复/停止，此分支只做防御性清理。
    if (state() == RunState::Paused) {
        clearBreakpointPauseState();
        m_state.store(static_cast<int>(RunState::Idle), std::memory_order_release);
    }
    return true;
}

bool RunEngine::validateJobStartLocked(const JobToken& token, QString* reason) {
    // 调用方必须持有 m_lifecycleMutex（tryBeginForRun 在状态提交的同一临界区内调用）。
    if (!m_externalJobActive.load(std::memory_order_acquire)) {
        if (reason) {
            *reason = QStringLiteral("external_job_inactive");
        }
        return false;
    }
    if (!token.isValid() || !(token == m_externalJobOwner)) {
        if (reason) {
            *reason = QStringLiteral("external_job_owner_mismatch");
        }
        return false;
    }
    if (m_externalJobCancelRequested || m_stopPending) {
        // job 级取消标志：旧 job 不能清除它，必须等 endExternalJob 后重新 begin 才能复位。
        if (reason) {
            *reason = QStringLiteral("external_job_cancelled");
        }
        return false;
    }
    return true;
}

bool RunEngine::runOnceForJob(const JobToken& token, QString* reason) {
    bool resuming = false;
    QString resumeModule;
    ImageData resumeData;
    RunMode mode = RunMode::RunOnce;
    if (!tryBeginForRun(RunIntent::Single, resuming, resumeModule, resumeData, mode, {}, {}, 0, {}, &token, reason)) {
        if (reason && reason->isEmpty()) {
            *reason = QStringLiteral("start_rejected");
        }
        return false;
    }
    executeAcquiredRun(resuming, resumeModule, resumeData, mode);
    if (!isExecuting() && state() != RunState::Paused)
        releaseVariableExecutionLease();
    return true;
}

bool RunEngine::runOnceForJob(const JobToken& token, const QJsonObject& authorization, const QString& requestedRunId,
                              const QString& sessionId, int maxCycles, QString* acceptedRunId, QString* reason) {
    if (acceptedRunId)
        acceptedRunId->clear();
    bool resuming = false;
    QString resumeModule;
    ImageData resumeData;
    RunMode mode = RunMode::RunOnce;
    if (!tryBeginForRun(RunIntent::Single, resuming, resumeModule, resumeData, mode, {}, {}, 0, authorization, &token,
                        reason, sessionId, requestedRunId, maxCycles)) {
        if (reason && reason->isEmpty())
            *reason = QStringLiteral("start_rejected");
        return false;
    }
    if (acceptedRunId)
        *acceptedRunId = m_runId;
    executeAcquiredRun(resuming, resumeModule, resumeData, mode);
    if (!isExecuting() && state() != RunState::Paused)
        releaseVariableExecutionLease();
    return true;
}

bool RunEngine::resumeForJob(const JobToken& token, QString* reason) {
    bool resuming = false;
    QString resumeModule;
    ImageData resumeData;
    RunMode mode = RunMode::RunOnce;
    if (!tryBeginForRun(RunIntent::Resume, resuming, resumeModule, resumeData, mode, {}, m_runId, 0, {}, &token,
                        reason)) {
        if (reason && reason->isEmpty()) {
            *reason = QStringLiteral("not_paused");
        }
        return false;
    }
    executeAcquiredRun(resuming, resumeModule, resumeData, mode);
    if (!isExecuting() && state() != RunState::Paused)
        releaseVariableExecutionLease();
    return true;
}

bool RunEngine::resumeForJob(const JobToken& token, const QJsonObject& authorization, QString* acceptedRunId,
                             QString* reason) {
    if (acceptedRunId)
        acceptedRunId->clear();
    bool resuming = false;
    QString resumeModule;
    ImageData resumeData;
    RunMode mode = RunMode::RunOnce;
    QString expectedRunId;
    {
        QMutexLocker locker(&m_runObservationMutex);
        expectedRunId = m_runObservation.runId;
    }
    if (!tryBeginForRun(RunIntent::Resume, resuming, resumeModule, resumeData, mode, {}, expectedRunId, 0,
                        authorization, &token, reason)) {
        if (reason && reason->isEmpty())
            *reason = QStringLiteral("not_paused");
        return false;
    }
    if (acceptedRunId)
        *acceptedRunId = m_runId;
    executeAcquiredRun(resuming, resumeModule, resumeData, mode);
    if (!isExecuting() && state() != RunState::Paused)
        releaseVariableExecutionLease();
    return true;
}

bool RunEngine::pauseForJob(const JobToken& token) {
    QMutexLocker locker(&m_lifecycleMutex);
    if (!m_externalJobActive.load(std::memory_order_acquire) || !token.isValid() || !(token == m_externalJobOwner) ||
        m_externalJobCancelRequested) {
        return false;
    }
    if (!m_executing.load(std::memory_order_acquire) && state() != RunState::Running) {
        return false; // 无运行可暂停
    }
    // 设计 §5.3：不在此改状态，只登记请求；执行循环在模块边界响应。
    // t6 O3：这里不是生命周期状态提交（状态由执行循环在模块边界/收尾时提交），
    // 不递增 m_lifecycleGeneration。
    m_userPauseRequested.store(true, std::memory_order_release);
    return true;
}

#ifdef DEEPLUX_BUILD_TESTS
bool RunEngine::isExternalJobActiveForTest() const {
    return m_externalJobActive.load(std::memory_order_acquire);
}

void RunEngine::setBeforeJobStartHookForTest(std::function<void()> hook) {
    m_testBeforeJobStartHook = std::move(hook);
}

void RunEngine::clearBeforeJobStartHookForTest() {
    m_testBeforeJobStartHook = nullptr;
}

void RunEngine::setGuiDispatchTimeoutForTest(int msecs) {
    m_guiDispatchTimeoutMs.store(qMax(0, msecs), std::memory_order_release);
}

QString RunEngine::lastGuiDispatchErrorCodeForTest() const {
    QMutexLocker locker(&m_guiDispatchMutex);
    return m_lastGuiDispatchErrorCode;
}

int RunEngine::guiDispatchLateCallbackDropCountForTest() const {
    return m_guiDispatchLateDrops.load(std::memory_order_acquire);
}

int RunEngine::guiDispatchTimeoutHitCountForTest() const {
    return m_guiDispatchTimeoutHits.load(std::memory_order_acquire);
}

int RunEngine::guiDispatchRunningWaitEnteredCountForTest() const {
    return m_guiDispatchRunningWaitHits.load(std::memory_order_acquire);
}
#endif

} // namespace DeepLux

#include "FlowGraphAnalyzer.h"
#include "RunEngine.h"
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

void RunEngine::onTimerTick() {
    // 周期模式保持既有定时器时序；Agent 单次运行单独使用 runOnceAsync()。
    QString sessionId;
    {
        QMutexLocker locker(&m_lifecycleMutex);
        sessionId = m_cycleSessionId;
    }
    executeCycleTick(sessionId);
}

void RunEngine::executeCycleTick(const QString& sessionId) {
    if (sessionId.isEmpty())
        return;
    QJsonObject agentFolderAuthorization;
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (sessionId != m_cycleSessionId)
            return;
        agentFolderAuthorization = m_cycleAgentFolderDeleteAuthorization;
    }
    executeRun(RunIntent::CycleTick, sessionId, QString(), 0, agentFolderAuthorization);
}

bool RunEngine::executeRun(RunIntent intent, const QString& expectedCycleSessionId, const QString& expectedResumeRunId,
                           int expectedLifecycleGeneration, const QJsonObject& agentFolderAuthorization) {
    bool resuming = false;
    QString resumeModule;
    ImageData resumeData;
    RunMode mode = RunMode::RunOnce;
    if (!tryBeginForRun(intent, resuming, resumeModule, resumeData, mode, expectedCycleSessionId, expectedResumeRunId,
                        expectedLifecycleGeneration, agentFolderAuthorization))
        return false;
    executeAcquiredRun(resuming, resumeModule, resumeData, mode);
    if (state() != RunState::Running && state() != RunState::Paused && !isExecuting())
        releaseVariableExecutionLease();
    return true;
}

bool RunEngine::executeRunAsync(RunIntent intent, QString* acceptedRunId, const QJsonObject& agentFolderAuthorization) {
    bool resuming = false;
    QString resumeModule;
    ImageData resumeData;
    RunMode mode = RunMode::RunOnce;
    if (!tryBeginForRun(intent, resuming, resumeModule, resumeData, mode, QString(), QString(), 0,
                        agentFolderAuthorization))
        return false;
    if (acceptedRunId)
        *acceptedRunId = m_runId; // 执行租约已取得；下一次运行此时不能覆盖 ID
    m_runPool.start([this, resuming, resumeModule, resumeData, mode]() {
        executeAcquiredRun(resuming, resumeModule, resumeData, mode);
        if (state() != RunState::Running && state() != RunState::Paused && !isExecuting())
            releaseVariableExecutionLease();
    });
    return true;
}

void RunEngine::releaseVariableExecutionLease() {
    if (!m_variableExecutionLeaseHeld.exchange(false, std::memory_order_acq_rel))
        return;
    GlobalVarManager::instance().endExecutionLease();
}

void RunEngine::executeAcquiredRun(bool resuming, const QString& resumeModule, const ImageData& resumeData,
                                   RunMode mode) {
    ExecutionFinalizer finalizer(this, ExecutionOutcome::Failed);
    try {
        executeAcquiredRunImpl(resuming, resumeModule, resumeData, mode, finalizer);
    } catch (const std::exception& error) {
        reportExecutionFault(finalizer, QString::fromUtf8(error.what()));
    } catch (...) {
        reportExecutionFault(finalizer, tr("Unknown engine exception"));
    }
}

void RunEngine::reportExecutionFault(ExecutionFinalizer& finalizer, const QString& message) {
    const QString error = message.trimmed().isEmpty() ? tr("Unknown engine exception") : message.trimmed();
    RunResult result;
    result.runId = m_runId;
    result.success = false;
    result.errorCode = -1;
    result.errorMessage = error;
    result.elapsedMs = m_runStartTime.isValid() ? m_runStartTime.msecsTo(QDateTime::currentDateTime()) : 0;
    result.finishedTime = QDateTime::currentDateTime();
    Logger::instance().error(error, "Run");
    finalizer.finish(ExecutionOutcome::Failed);
    recordCompletedObservation(result, state());
    releaseVariableExecutionLease();
    emit errorOccurred(error);
    emit runFinished(result);
    emit stateChanged(state());
}

void RunEngine::executeAcquiredRunImpl(bool resuming, const QString& resumeModule, const ImageData& resumeData,
                                       RunMode mode, ExecutionFinalizer& finalizer) {
    // 后台执行（设计 §5.3）：测试构建可注入执行段故障（容器/回调/内存级异常由外层捕获，
    // 插件自身异常仍由 ModuleBase::execute 捕获）；生产构建该钩子恒为空。
#ifdef DEEPLUX_BUILD_TESTS
    if (m_testFaultInjection) {
        m_testFaultInjection();
    }
#endif

    const QString acceptedRunId = m_runId;
    QString cycleSessionId;
    if (mode == RunMode::RunCycle) {
        QMutexLocker observationLocker(&m_runObservationMutex);
        cycleSessionId = m_runObservation.sessionId;
    }
    if (!resuming) {
        {
            QReadLocker locker(&m_moduleLock);
            if (m_modules.isEmpty()) {
                RunResult result;
                result.runId = acceptedRunId;
                result.success = false;
                result.errorCode = -1;
                result.errorMessage = tr("No modules to run");
                result.elapsedMs = 0;
                result.finishedTime = QDateTime::currentDateTime();
                // 阶6 五轮：原子收尾，不覆盖 stop() 的 Stopped。
                const bool boundedCycle = mode == RunMode::RunCycle && m_cycleMaxIterations > 0;
                const bool retainCycle =
                    mode == RunMode::RunCycle && retainsCycleSessionAfterFailure() && !boundedCycle;
                finalizeAbortedRun(mode, result, retainCycle);
                if (boundedCycle) {
                    finishBoundedCycleAfterFailure(cycleSessionId, result);
                    emit stateChanged(state());
                    emit runFinished(result);
                    emit cycleStopped();
                    QMutexLocker locker(&m_lifecycleMutex);
                    m_cycleFailureNotificationPending = false;
                } else if (mode == RunMode::RunCycle && !retainCycle) {
                    emit cycleStopped();
                    emit stateChanged(state());
                    emit runFinished(result);
                } else {
                    emit stateChanged(state());
                    emit runFinished(result);
                }
                if (retainCycle)
                    scheduleCycleTimerAfterRunFinished(cycleSessionId);
                return;
            }
        }

        QString failedModule;
        QString failedPort;
        const QStringList validationErrors = validateFlow(&failedModule, &failedPort);
        if (!validationErrors.isEmpty()) {
            RunResult result;
            result.runId = acceptedRunId;
            result.success = false;
            result.errorCode = ExecError::TypeMismatch;
            result.errorMessage = validationErrors.join(QStringLiteral("\n"));
            result.failedModule = failedModule;
            result.failedPort = failedPort;
            result.diagnostics = result.errorMessage;
            result.elapsedMs = 0;
            result.finishedTime = QDateTime::currentDateTime();
            emit errorOccurred(result.errorMessage);
            // 阶6 七轮（P0-2）：仅一次原子终结（不再先 endExecutionCleanup 重复释放）。
            const bool boundedCycle = mode == RunMode::RunCycle && m_cycleMaxIterations > 0;
            const bool retainCycle = mode == RunMode::RunCycle && retainsCycleSessionAfterFailure() && !boundedCycle;
            finalizeAbortedRun(mode, result, retainCycle);
            if (boundedCycle) {
                finishBoundedCycleAfterFailure(cycleSessionId, result);
                emit stateChanged(state());
                emit runFinished(result);
                emit cycleStopped();
                QMutexLocker locker(&m_lifecycleMutex);
                m_cycleFailureNotificationPending = false;
            } else if (mode == RunMode::RunCycle && !retainCycle) {
                emit cycleStopped();
                emit stateChanged(state());
                emit runFinished(result);
            } else {
                emit stateChanged(state());
                emit runFinished(result);
            }
            if (retainCycle)
                scheduleCycleTimerAfterRunFinished(cycleSessionId);
            return;
        }

        emit stateChanged(state());
        emit runStarted();

        clearBreakpointPauseState();
        clearOutputs();
        {
            QMutexLocker nodeOutputsLocker(&m_lifecycleMutex);
            m_nodeOutputs.clear();
        }
    } else {
        // 阶6 七轮：恢复分支的暂停数据已由 tryBeginForRun 在锁内转移，此处仅通知。
        emit stateChanged(state());
    }

    QString currentModule;
    ImageData pipelineData;
    if (resuming) {
        currentModule = resumeModule;
        pipelineData = resumeData;
    } else if (!m_controlEdges.isEmpty()) {
        initializeControlQueue();
        currentModule = m_controlQueue.value(0);
    } else {
        {
            QReadLocker locker(&m_moduleLock);
            currentModule =
                m_executionOrder.isEmpty() ? runtimeModuleName(m_modules.first()) : m_executionOrder.first();
        }
    }
    m_currentModuleName = currentModule;

    // 阶6 七轮：恢复目标模块若已不存在（残留暂停态），不得对其解引用；按中止收尾。
    if (resuming && !getModule(currentModule)) {
        RunResult result;
        result.runId = acceptedRunId;
        result.success = false;
        result.errorCode = -1;
        result.errorMessage = tr("Resume target module no longer exists");
        result.elapsedMs = 0;
        result.finishedTime = QDateTime::currentDateTime();
        const bool retainCycle = mode == RunMode::RunCycle && retainsCycleSessionAfterFailure();
        finalizeAbortedRun(mode, result, retainCycle);
        emit stateChanged(state());
        emit runFinished(result);
        if (retainCycle)
            scheduleCycleTimerAfterRunFinished(cycleSessionId);
        return;
    }

    // 阶段 D1: 显式控制图存在时走激活队列；否则走 legacy flowControlType 调度
    if (!m_controlEdges.isEmpty()) {
        executeRunWithControlGraph(pipelineData);
    } else {
        executeRunLegacy(pipelineData, m_runAllSuccess, m_runFirstError);
    }

    // 阶6 复核（二轮）：内层只报告"命中断点"，暂停态在此于生命周期锁内提交；
    // 内层不提前暴露 m_executing=false。若命中断点同时 stop() 并发到达
    // （m_stopPending），放弃暂停、走正常结束路径，避免数据竞争与错误恢复。
    PauseReason pauseReason = PauseReason::None;
    {
        QMutexLocker locker(&m_lifecycleMutex);
        pauseReason = m_pauseReason;
    }
    if (pauseReason != PauseReason::None) {
        QString pauseModule;
        {
            QMutexLocker locker(&m_lifecycleMutex);
            pauseModule = m_pauseResumeModule;
        }
        finalizer.finish(ExecutionOutcome::Paused);
        if (state() == RunState::Paused) {
            clearActiveAgentFolderDeleteAuthorizationForPause();
            {
                QMutexLocker observationLocker(&m_runObservationMutex);
                if (m_runObservation.runId == acceptedRunId && !m_runObservation.finished)
                    m_runObservation.currentModule = pauseModule;
            }
            emit stateChanged(state());
            emit pauseHit(pauseModule, pauseReason);
            if (pauseReason == PauseReason::Breakpoint)
                emit breakpointHit(pauseModule);
            return;
        }
    }

    const int elapsedMs = m_runStartTime.msecsTo(QDateTime::currentDateTime());
    const bool allSuccess = m_runAllSuccess && state() != RunState::Stopped;
    updateStatistics(allSuccess, elapsedMs);

    RunResult result;
    result.runId = acceptedRunId;
    result.success = allSuccess;
    result.errorCode = allSuccess ? 0 : -1;
    result.errorMessage =
        allSuccess ? QString() : (m_runFirstError.isEmpty() ? tr("Flow execution failed") : m_runFirstError);
    if (!allSuccess) {
        QMutexLocker locker(&m_runObservationMutex);
        result.failedModule = m_runObservation.result.failedModule;
        result.failedPort = m_runObservation.result.failedPort;
        result.diagnostics = m_runObservation.result.diagnostics;
        if (m_runObservation.result.errorCode != 0)
            result.errorCode = m_runObservation.result.errorCode;
    }
    result.elapsedMs = elapsedMs;
    result.finishedTime = QDateTime::currentDateTime();

    // 阶6 七轮（P0-1）：清理+最终状态+释放执行权同一临界区。
    // 后台执行（设计 §5.3）：Completed 终态按 RunMode 决定，收尾窗口内并发 stop 优先。
    // 后台执行（设计 §7.1）：finalizeRunTail 在提交终态前快照并在 runFinished 前发布。
    finalizeRunTail(finalizer, result);
    const bool stoppedCycleAfterFailure =
        mode == RunMode::RunCycle && !result.success && stopCycleAfterRuntimeFailure(cycleSessionId);
    emit runFinished(result);
    emit stateChanged(state());
    if (stoppedCycleAfterFailure) {
        emit cycleStopped();
        QMutexLocker locker(&m_lifecycleMutex);
        m_cycleFailureNotificationPending = false;
    } else if (mode == RunMode::RunCycle && result.success) {
        if (finishBoundedCycleAtLimit(cycleSessionId, result)) {
            emit cycleStopped();
        } else {
            scheduleCycleTimerAfterRunFinished(cycleSessionId);
        }
    }
}

bool RunEngine::stopCycleAfterRuntimeFailure(const QString& sessionId) {
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (sessionId.isEmpty() || sessionId != m_cycleSessionId || runMode() != RunMode::RunCycle ||
            state() != RunState::Running)
            return false;
        ++m_lifecycleGeneration;
        m_scheduleCycleAfterRunFinished = false;
        m_cycleFirstIterationDeferred = false;
        m_cycleFailureNotificationPending = true;
        m_cycleSessionId.clear();
        m_cycleAgentFolderDeleteAuthorization = {};
        m_runMode.store(static_cast<int>(RunMode::None), std::memory_order_release);
        m_state.store(static_cast<int>(RunState::Idle), std::memory_order_release);
    }
    stopCycleTimer();
    return true;
}

bool RunEngine::finishBoundedCycleAfterFailure(const QString& sessionId, const RunResult& result) {
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (m_cycleMaxIterations <= 0 || sessionId.isEmpty() || sessionId != m_cycleSessionId)
            return false;
        {
            QMutexLocker observationLocker(&m_runObservationMutex);
            if (m_cycleSessionObservation.runId != sessionId)
                return false;
            m_cycleSessionObservation.finished = true;
            m_cycleSessionObservation.state = RunState::Idle;
            m_cycleSessionObservation.result = result;
        }
        ++m_lifecycleGeneration;
        m_scheduleCycleAfterRunFinished = false;
        m_cycleFirstIterationDeferred = false;
        m_cycleFailureNotificationPending = true;
        m_cycleSessionId.clear();
        m_cycleAgentFolderDeleteAuthorization = {};
        m_runMode.store(static_cast<int>(RunMode::None), std::memory_order_release);
        m_state.store(static_cast<int>(RunState::Idle), std::memory_order_release);
    }
    stopCycleTimer();
    return true;
}

void RunEngine::scheduleCycleTimerAfterRunFinished(const QString& sessionId) {
    QMutexLocker locker(&m_lifecycleMutex);
    if (!m_scheduleCycleAfterRunFinished || sessionId.isEmpty() || sessionId != m_cycleSessionId ||
        state() != RunState::Running || !m_cycleTimer)
        return;
    m_cycleTimer->start(m_cycleIntervalMs);
}

bool RunEngine::finishBoundedCycleAtLimit(const QString& sessionId, const RunResult& result) {
    {
        QMutexLocker locker(&m_lifecycleMutex);
        if (m_cycleMaxIterations <= 0 || sessionId.isEmpty() || sessionId != m_cycleSessionId ||
            runMode() != RunMode::RunCycle || state() != RunState::Running)
            return false;

        QMutexLocker observationLocker(&m_runObservationMutex);
        if (m_cycleSessionObservation.completedCycles < m_cycleMaxIterations)
            return false;
        m_cycleSessionObservation.finished = true;
        m_cycleSessionObservation.state = RunState::Idle;
        m_cycleSessionObservation.result = result;
        ++m_lifecycleGeneration;
        m_scheduleCycleAfterRunFinished = false;
        m_cycleFirstIterationDeferred = false;
        m_cycleSessionId.clear();
        m_cycleAgentFolderDeleteAuthorization = {};
        m_runMode.store(static_cast<int>(RunMode::None), std::memory_order_release);
        m_state.store(static_cast<int>(RunState::Idle), std::memory_order_release);
    }
    stopCycleTimer();
    releaseVariableExecutionLease();
    emit stateChanged(RunState::Idle);
    return true;
}

// ---------------------------------------------------------------------------
// 阶段 D1: 显式控制图执行（激活队列）
// ---------------------------------------------------------------------------

void RunEngine::executeRunWithControlGraph(ImageData& pipelineData) {
    while (!m_controlQueue.isEmpty()) {
        if (state() != RunState::Running)
            break;
        if (m_cancellationToken && m_cancellationToken->isCancelledFast()) {
            stop();
            break;
        }

        const QString mod = m_controlQueue.first();

        // 断点
        if (m_skipBreakpointOnce) {
            m_skipBreakpointOnce = false;
        } else if (hasBreakpoint(mod)) {
            // 阶6 复核（二轮）：内层只记录"命中断点"数据，不提前释放执行权、
            // 不置 Paused；由外层 executeRun 在生命周期锁内统一提交，
            // 避免 stop() 在内外层之间并发清除暂停数据。
            setInnerPauseLocked(mod, pipelineData, PauseReason::Breakpoint);
            return;
        }

        // 后台执行（设计 §5.3）：用户暂停请求在模块边界生效——保存下一待执行模块与
        // 流水线数据，由外层统一提交 Paused；不得在模块执行中途打断。
        if (takeUserPauseRequest(mod, pipelineData)) {
            return;
        }

        // GUI 交互运行：模块缺少必填交互输入（如 CropImage 未设置裁剪区域）时在模块边界暂停，
        // 交由主视窗提示用户框选/配置后再继续执行。
        if (m_interactiveInputPauseEnabled.load(std::memory_order_acquire) && !isModuleDisabled(mod) &&
            moduleNeedsUserInput(getModule(mod))) {
            setInnerPauseLocked(mod, pipelineData, PauseReason::UserInput);
            return;
        }

        // 仅并发执行明确声明线程安全、非阻塞、启用且没有断点的就绪模块。
        // G-fix4: blocking 模块（文件 I/O 等）不进并行批次，避免占满线程池。
        // 后台执行（设计 §6.3）：并行批次资格额外要求执行亲和性为 worker（gui 模块留在
        // 串行路径，由 executeModule 的亲和性分流处理）。
        QStringList batch;
        batch.append(m_controlQueue.takeFirst());
        if (m_reentrantModules.contains(mod))
            m_controlActivated.remove(mod);
        ModuleBase* firstModule = getModule(mod);
        const bool canBuildParallelBatch =
            parallelThreadCount() > 1 && isParallelEligible(firstModule) && !isModuleDisabled(mod);
        while (canBuildParallelBatch && !m_controlQueue.isEmpty()) {
            const QString nextMod = m_controlQueue.first();
            ModuleBase* nextModule = getModule(nextMod);
            if (!nextModule || isModuleDisabled(nextMod) || !isParallelEligible(nextModule))
                break;
            if (m_interactiveInputPauseEnabled.load(std::memory_order_acquire) && moduleNeedsUserInput(nextModule))
                break;
            batch.append(m_controlQueue.takeFirst());
            if (m_reentrantModules.contains(nextMod))
                m_controlActivated.remove(nextMod);
        }

        if (batch.size() == 1) {
            executeOrBypassModule(mod, pipelineData);
            m_controlProcessed.insert(mod);
            if (!m_lastExecuteResult) {
                m_runAllSuccess = false;
                if (m_runFirstError.isEmpty())
                    m_runFirstError = m_lastModuleError;
            } else {
                activateControlSuccessors(mod);
            }
        } else {
            executeBatchParallel(batch, pipelineData);
        }
        m_currentModuleName = m_controlQueue.value(0);
    }

    if (m_controlQueue.isEmpty() && state() == RunState::Running)
        emitInactiveControlModules();
}

PortValueMap RunEngine::collectModuleInputs(const QString& moduleName, const ImageData& pipelineData) const {
    QReadLocker locker(&m_moduleLock);
    ModuleBase* module = m_moduleMap.value(moduleName, nullptr);
    if (!module)
        return {};

    QSet<QString> multiPorts;
    QMap<QString, PortSpec> inPortSpecs;
    for (const PortSpec& spec : module->inputPorts()) {
        inPortSpecs.insert(spec.id, spec);
        if (spec.multiple && !spec.control)
            multiPorts.insert(spec.id);
    }

    QList<ModuleConnection> incoming;
    for (const ModuleConnection& connection : m_connections) {
        if (connection.toModuleId == moduleName && connection.edgeType != QLatin1String("control"))
            incoming.append(connection);
    }

    QHash<QString, int> executionRank;
    for (int i = 0; i < m_executionOrder.size(); ++i)
        executionRank.insert(m_executionOrder[i], i);
    std::stable_sort(incoming.begin(), incoming.end(),
                     [&executionRank](const ModuleConnection& a, const ModuleConnection& b) {
                         return executionRank.value(a.fromModuleId, std::numeric_limits<int>::max()) <
                                executionRank.value(b.fromModuleId, std::numeric_limits<int>::max());
                     });

    PortValueMap inputs;
    QMap<QString, QVariantList> multiValues;
    for (const ModuleConnection& connection : incoming) {
        const PortValueMap upstream = m_nodeOutputs.value(connection.fromModuleId);
        if (!upstream.contains(connection.fromPort))
            continue;
        const QVariant& val = upstream.value(connection.fromPort);
        if (multiPorts.contains(connection.toPort)) {
            const PortSpec targetSpec = inPortSpecs.value(connection.toPort);
            if (val.type() == QVariant::List && targetSpec.type != DataType::Table &&
                targetSpec.type != DataType::DetectionList && targetSpec.type != DataType::PointSet2D) {
                multiValues[connection.toPort].append(val.toList());
            } else {
                multiValues[connection.toPort].append(val);
            }
        } else {
            inputs.insert(connection.toPort, val);
        }
    }
    for (auto it = multiValues.constBegin(); it != multiValues.constEnd(); ++it)
        inputs.insert(it.key(), it.value());

    if (incoming.isEmpty())
        inputs.insert(QStringLiteral("image"), QVariant::fromValue(pipelineData));
    return inputs;
}

void RunEngine::executeBatchParallel(const QStringList& batch, ImageData& pipelineData) {
    struct ParallelResult {
        bool success = false;
        QString error;
        int errorCode = 0;
        QString diagnostics;
        PortValueMap outputs;
        bool controlResult = false;
        int elapsedMs = 0;
    };

    QMap<QString, ParallelResult> results;
    std::atomic<int> running{0};
    std::atomic<int> maxConcurrent{0};
    QMutex resultMutex;
    QWaitCondition cond;
    int finished = 0;
    const int total = batch.size();

    // 阶6：runId/token 在调用线程快照后按值进入工作任务；池线程不得读取
    // 可能并发变化的成员字符串（m_runId）。pipelineData 按值捕获为每任务
    // 独立副本，collectModuleInputs 对其与 m_nodeOutputs 均只读；批次结果
    // 仅在下方等待结束后由调用线程写回共享状态（只读边界）。
    const QString batchRunId = m_runId;
    CancellationToken* const batchToken = m_cancellationToken;

    for (const QString& mod : batch) {
        ModuleBase* module = getModule(mod);
        if (!module) {
            ParallelResult missing;
            missing.error = tr("Parallel module is unavailable: %1").arg(mod);
            {
                QMutexLocker locker(&resultMutex);
                results.insert(mod, missing);
                ++finished;
                cond.wakeAll();
            }
            continue;
        }

#ifdef DEEPLUX_BUILD_TESTS
        g_parallelPoolStartCountForTest.fetch_add(1, std::memory_order_relaxed);
#endif
        m_parallelPool.start([this, mod, module, batchRunId, batchToken, pipelineData, &results, &resultMutex, &cond,
                              &finished, &running, &maxConcurrent]() {
            ParallelResult result;
            QElapsedTimer timer;
            timer.start();
            module->setProperty(AgentFolderDeleteAuthorizationProperty,
                                folderDeleteAuthorizationForModule(module->instanceName()));
            module->setProperty(AgentFileOutputAuthorizationProperty,
                                fileOutputAuthorizationForModule(module->instanceName()));
            emit moduleStarted(mod);

            if (batchToken && batchToken->isCancelledFast()) {
                result.error = tr("Parallel module cancelled before execution: %1").arg(mod);
            } else {
                const int cur = ++running;
                int expected = maxConcurrent.load();
                while (cur > expected && !maxConcurrent.compare_exchange_weak(expected, cur)) {
                }

                module->setCancellationToken(batchToken);
                const PortValueMap portInputs = collectModuleInputs(mod, pipelineData);
                PortValueMap portOutputs;
                ExecutionContext context;
                context.runId = batchRunId;
                context.frameId = m_frameId.fetch_add(1, std::memory_order_relaxed);
                context.timestampMs = QDateTime::currentMSecsSinceEpoch();
                context.runMode = module->flowControlType();
                context.cancellationToken = batchToken;
                logWorkerExecutionThread(mod);
                const ExecutionResult execution = executeModuleSafe(module, portInputs, portOutputs, context);

                result.success = execution.success;
                result.outputs = portOutputs;
                result.error = execution.userMessage;
                result.errorCode = execution.errorCode;
                result.diagnostics = execution.diagnostics;
                if (result.success && portOutputs.contains(QStringLiteral("image"))) {
                    const ImageData output = portOutputs.value(QStringLiteral("image")).value<ImageData>();
                    const QMap<QString, QVariant> values = output.allData();
                    const ControlFlowType type = module->flowControlType();
                    if (type == ControlFlowType::Conditional || type == ControlFlowType::ConditionalElse) {
                        if (values.contains(QStringLiteral("if_result")))
                            result.controlResult = values.value(QStringLiteral("if_result")).toBool();
                        else if (values.contains(QStringLiteral("condition_result")))
                            result.controlResult = values.value(QStringLiteral("condition_result")).toBool();
                    } else if (type == ControlFlowType::While && values.contains(QStringLiteral("while_result"))) {
                        result.controlResult = values.value(QStringLiteral("while_result")).toBool();
                    } else if (type == ControlFlowType::StopLoop &&
                               values.contains(QStringLiteral("stop_while_requested"))) {
                        result.controlResult = values.value(QStringLiteral("stop_while_requested")).toBool();
                    }
                }
                --running;
            }
            result.elapsedMs = static_cast<int>(timer.elapsed());

            {
                QMutexLocker locker(&resultMutex);
                results.insert(mod, result);
                ++finished;
                if (!result.success && batchToken)
                    batchToken->cancel();
                cond.wakeAll();
            }
        });
    }

    // 等待全部完成
    {
        QMutexLocker locker(&resultMutex);
        while (finished < total)
            cond.wait(&resultMutex);
    }

    m_lastParallelMaxConcurrency.store(maxConcurrent.load(), std::memory_order_release);

    // 应用结果到共享状态
    for (const QString& mod : batch) {
        const ParallelResult pr = results.value(mod);
        m_controlProcessed.insert(mod);

        if (pr.success) {
            {
                QMutexLocker locker(&m_runObservationMutex);
                m_runPortOutputs[mod] = pr.outputs;
            }
            {
                QMutexLocker nodeOutputsLocker(&m_lifecycleMutex);
                m_nodeOutputs[mod] = pr.outputs;
            }
            if (pr.outputs.contains(QStringLiteral("image"))) {
                ImageData out = pr.outputs.value(QStringLiteral("image")).value<ImageData>();
                pipelineData = out;
                {
                    QMutexLocker locker(&m_lastOutputMutex);
                    m_lastOutput = out;
                    m_lastOutputModuleName = mod;
                    m_moduleOutputs[mod] = out;
                }
            }
            m_lastExecuteResult = true;
            m_lastControlResult = pr.controlResult;
            recordModuleRuntime(
                mod, ModuleRuntimeInfo{true, true, false, pr.elapsedMs, QString(), QDateTime::currentDateTime()});
            emit moduleFinished(mod, true, pr.elapsedMs);
            activateControlSuccessors(mod);
        } else {
            {
                QMutexLocker locker(&m_runObservationMutex);
                m_runPortOutputs.remove(mod);
                if (m_runObservation.result.failedModule.isEmpty()) {
                    m_runObservation.result.failedModule = mod;
                    m_runObservation.result.errorCode = pr.errorCode;
                    m_runObservation.result.diagnostics = pr.diagnostics;
                    if (pr.diagnostics.startsWith(QLatin1String("port=")))
                        m_runObservation.result.failedPort = pr.diagnostics.section(QLatin1Char(' '), 0, 0).mid(5);
                }
            }
            m_lastExecuteResult = false;
            m_lastModuleError = pr.error.isEmpty() ? tr("Parallel module failed: %1").arg(mod) : pr.error;
            m_runAllSuccess = false;
            if (m_runFirstError.isEmpty())
                m_runFirstError = m_lastModuleError;
            recordModuleRuntime(mod, ModuleRuntimeInfo{true, false, false, pr.elapsedMs, m_lastModuleError,
                                                       QDateTime::currentDateTime()});
            emit moduleFinished(mod, false, pr.elapsedMs);
        }
    }
}

void RunEngine::initializeControlQueue() {
    clearControlQueue();
    // 结构化回边不构成入口入度；普通前驱边仍然构成入度。
    QSet<QString> hasIncoming;
    for (const ModuleConnection& conn : m_connections) {
        if (m_loopBackEdges.contains(connectionKey(conn)))
            continue;
        hasIncoming.insert(conn.toModuleId);
    }

    QStringList order = m_executionOrder;
    if (order.isEmpty()) {
        QReadLocker locker(&m_moduleLock);
        for (ModuleBase* module : m_modules)
            order.append(runtimeModuleName(module));
    }
    for (const QString& moduleName : order) {
        if (!hasIncoming.contains(moduleName)) {
            m_controlQueue.append(moduleName);
            m_controlActivated.insert(moduleName);
        }
    }
}

void RunEngine::activateControlSuccessors(const QString& moduleName) {
    ModuleBase* module = getModule(moduleName);
    if (!module)
        return;

    const ControlFlowType ft = module->flowControlType();
    const bool isConditional = ft == ControlFlowType::Conditional;
    const bool isLoop = ft == ControlFlowType::Loop;
    const bool isWhile = ft == ControlFlowType::While;
    const bool isStopLoop = ft == ControlFlowType::StopLoop;

    const auto activateControl = [this](const ModuleConnection& edge) {
        tryActivateSuccessor(edge.fromModuleId, edge.toModuleId, true, edge.fromPort, edge.toPort);
    };

    if (ft == ControlFlowType::Parallel && module->currentParams().contains(QStringLiteral("parallelCount")))
        setParallelThreadCount(module->currentParams().value(QStringLiteral("parallelCount")).toInt());

    if ((isLoop || isWhile) && isModuleDisabled(moduleName)) {
        for (const ModuleConnection& edge : m_controlEdges) {
            if (edge.fromModuleId == moduleName && edge.fromPort == QLatin1String("done"))
                activateControl(edge);
        }
        m_loopIndices.remove(moduleName);
        m_activeLoops.removeAll(moduleName);
        return;
    }

    if (isLoop) {
        const int loopCount = module->currentParams().value("loopCount").toInt(0);
        const int iter = m_loopIndices.value(moduleName, 0);
        if (iter < loopCount) {
            clearLoopIterationOutputs(moduleName);
            for (const ModuleConnection& edge : m_controlEdges) {
                if (edge.fromModuleId == moduleName && edge.fromPort == QLatin1String("body"))
                    activateControl(edge);
            }
        } else {
            for (const ModuleConnection& edge : m_controlEdges) {
                if (edge.fromModuleId == moduleName && edge.fromPort == QLatin1String("done"))
                    activateControl(edge);
            }
            m_loopIndices.remove(moduleName);
            m_activeLoops.removeAll(moduleName);
        }
        return;
    }

    if (isWhile) {
        const int maxIter = module->currentParams().value("maxIterations").toInt(100);
        const int iter = m_loopIndices.value(moduleName, 0);
        if (m_lastControlResult && iter < maxIter) {
            clearLoopIterationOutputs(moduleName);
            for (const ModuleConnection& edge : m_controlEdges) {
                if (edge.fromModuleId == moduleName && edge.fromPort == QLatin1String("body"))
                    activateControl(edge);
            }
        } else {
            for (const ModuleConnection& edge : m_controlEdges) {
                if (edge.fromModuleId == moduleName && edge.fromPort == QLatin1String("done"))
                    activateControl(edge);
            }
            m_loopIndices.remove(moduleName);
            m_activeLoops.removeAll(moduleName);
        }
        return;
    }

    if (isStopLoop) {
        for (const ModuleConnection& edge : m_controlEdges) {
            if (edge.fromModuleId == moduleName && edge.fromPort == QLatin1String("stop"))
                activateControl(edge);
        }
        if (!m_activeLoops.isEmpty()) {
            const QString stoppedLoop = m_activeLoops.takeLast();
            m_loopIndices.remove(stoppedLoop);
        }
        return;
    }

    for (const ModuleConnection& connection : m_controlEdges) {
        if (connection.fromModuleId != moduleName)
            continue;
        if (!isConditional || (connection.fromPort == QLatin1String("true") && m_lastControlResult) ||
            (connection.fromPort == QLatin1String("false") && !m_lastControlResult)) {
            activateControl(connection);
        }
    }
    if (!isConditional && !isStopLoop) {
        for (const ModuleConnection& connection : m_connections) {
            if (connection.fromModuleId == moduleName && connection.edgeType != QLatin1String("control"))
                tryActivateSuccessor(moduleName, connection.toModuleId, false);
        }
    }
}

void RunEngine::tryActivateSuccessor(const QString& sourceModule, const QString& targetModule, bool controlTriggered,
                                     const QString& sourcePort, const QString& targetPort) {
    const bool canRepeat = m_reentrantModules.contains(sourceModule) && m_reentrantModules.contains(targetModule);
    if (m_controlActivated.contains(targetModule) || (m_controlProcessed.contains(targetModule) && !canRepeat))
        return;

    if (controlTriggered) {
        ModuleConnection triggered;
        triggered.fromModuleId = sourceModule;
        triggered.toModuleId = targetModule;
        triggered.fromPort = sourcePort;
        triggered.toPort = targetPort;
        m_triggeredControlEdges[targetModule].insert(connectionKey(triggered));
    }

    QMap<QString, QList<ModuleConnection>> incomingByPort;
    for (const ModuleConnection& edge : m_controlEdges) {
        if (edge.toModuleId == targetModule)
            incomingByPort[edge.toPort].append(edge);
    }

    ModuleBase* target = getModule(targetModule);
    const QList<PortSpec> inputPorts = target ? target->inputPorts() : QList<PortSpec>{};
    const QSet<QString> triggeredEdges = m_triggeredControlEdges.value(targetModule);
    for (auto it = incomingByPort.constBegin(); it != incomingByPort.constEnd(); ++it) {
        const PortSpec* port = findPort(inputPorts, it.key());
        const bool requireAll = port && port->control && port->multiple && port->joinPolicy == ControlJoinPolicy::All;
        int triggeredCount = 0;
        for (const ModuleConnection& edge : it.value()) {
            if (triggeredEdges.contains(connectionKey(edge)))
                ++triggeredCount;
        }
        if (requireAll) {
            if (triggeredCount != it.value().size())
                return;
        } else if (triggeredCount == 0) {
            return;
        }
    }

    if (!dataInputsReady(targetModule))
        return;

    m_triggeredControlEdges.remove(targetModule);
    m_controlActivated.insert(targetModule);
    m_controlQueue.append(targetModule);
}

bool RunEngine::dataInputsReady(const QString& moduleName) const {
    ModuleBase* module = getModule(moduleName);
    if (!module)
        return false;

    // 统计每个 toPort 的上游连接数与已就绪数
    QMap<QString, int> totalUpstream;
    QMap<QString, int> readyUpstream;
    for (const ModuleConnection& connection : m_connections) {
        if (connection.toModuleId != moduleName || connection.edgeType == QLatin1String("control"))
            continue;
        totalUpstream[connection.toPort]++;
        if (m_nodeOutputs.contains(connection.fromModuleId) &&
            m_nodeOutputs.value(connection.fromModuleId).contains(connection.fromPort))
            readyUpstream[connection.toPort]++;
    }

    for (const PortSpec& input : module->inputPorts()) {
        if (!input.required || input.control)
            continue;
        const int total = totalUpstream.value(input.id, 0);
        const int ready = readyUpstream.value(input.id, 0);
        if (total == 0 || (input.multiple && ready != total) || (!input.multiple && ready == 0))
            return false;
    }
    return true;
}

void RunEngine::clearLoopIterationOutputs(const QString& loopModule) {
    QMutexLocker nodeOutputsLocker(&m_lifecycleMutex);
    for (const QString& moduleName : m_loopRegions.value(loopModule)) {
        m_nodeOutputs.remove(moduleName);
        m_triggeredControlEdges.remove(moduleName);
        {
            QMutexLocker locker(&m_runObservationMutex);
            m_runPortOutputs.remove(moduleName);
        }
        // 循环正常迭代不是用户编辑：不标记单步失效，否则增量同步会把整段循环
        // 误判为 savedInvalidated（processedClean=false）丢掉单步游标。
        invalidateModuleOutput(moduleName, /*markDirtyInStep=*/false);
    }
}

void RunEngine::emitInactiveControlModules() {
    QStringList moduleNames;
    {
        QReadLocker locker(&m_moduleLock);
        for (ModuleBase* module : m_modules)
            moduleNames.append(runtimeModuleName(module));
    }
    for (const QString& moduleName : moduleNames) {
        if (!m_controlProcessed.contains(moduleName)) {
            emit moduleSkipped(moduleName);
            recordModuleRuntime(moduleName,
                                ModuleRuntimeInfo{true, true, true, 0, QString(), QDateTime::currentDateTime()});
        }
    }
}

void RunEngine::clearControlQueue() {
    m_controlQueue.clear();
    m_controlActivated.clear();
    m_controlProcessed.clear();
    m_triggeredControlEdges.clear();
    m_loopIndices.clear();
    m_activeLoops.clear();
}

void RunEngine::executeRunLegacy(ImageData& pipelineData, bool& allSuccess, QString& firstError) {
    // 阶段 D3: legacy 路径——无控制边时使用 flowControlType 调度
    // 暂时内联原逻辑（后续 D3 合并）
    QString currentModule = m_currentModuleName;

    while (!currentModule.isEmpty() && state() == RunState::Running) {
        if (m_cancellationToken && m_cancellationToken->isCancelledFast()) {
            stop();
            break;
        }

        if (m_skipBreakpointOnce) {
            m_skipBreakpointOnce = false;
        } else if (hasBreakpoint(currentModule)) {
            // 阶6 复核（二轮）：内层只记录"命中断点"，不提前置 Paused/释放执行权；
            // 由外层 executeRun 在生命周期锁内提交。
            setInnerPauseLocked(currentModule, pipelineData, PauseReason::Breakpoint);
            return;
        }

        // 后台执行（设计 §5.3）：用户暂停请求在模块边界生效（见控制图路径同款协议）。
        if (takeUserPauseRequest(currentModule, pipelineData)) {
            return;
        }

        if (m_interactiveInputPauseEnabled.load(std::memory_order_acquire) && !isModuleDisabled(currentModule) &&
            moduleNeedsUserInput(getModule(currentModule))) {
            setInnerPauseLocked(currentModule, pipelineData, PauseReason::UserInput);
            return;
        }

        executeOrBypassModule(currentModule, pipelineData);
        if (!m_lastExecuteResult) {
            allSuccess = false;
            if (firstError.isEmpty())
                firstError = m_lastModuleError;
        }

        // 阶段 3.2: 控制节点前向跳过时标记 Skipped
        const QString nextModule = getNextModule(currentModule, m_lastControlResult);
        if (!nextModule.isEmpty()) {
            QStringList order = m_executionOrder;
            if (order.isEmpty()) {
                QReadLocker locker(&m_moduleLock);
                QString cur = m_modules.isEmpty() ? QString() : runtimeModuleName(m_modules.first());
                QSet<QString> seen;
                while (!cur.isEmpty() && !seen.contains(cur)) {
                    seen.insert(cur);
                    order.append(cur);
                    cur = getNextSequentialModule(cur);
                }
            }
            const int curIdx = order.indexOf(currentModule);
            const int nextIdx = order.indexOf(nextModule);
            if (curIdx >= 0 && nextIdx > curIdx + 1) {
                for (int i = curIdx + 1; i < nextIdx; ++i) {
                    emit moduleSkipped(order[i]);
                    recordModuleRuntime(
                        order[i], ModuleRuntimeInfo{true, true, true, 0, QString(), QDateTime::currentDateTime()});
                }
            }
        }
        currentModule = nextModule;
        m_currentModuleName = currentModule;
    }
}

void RunEngine::executeModule(const QString& moduleName, ImageData& pipelineData) {
    {
        QMutexLocker lifecycleLocker(&m_lifecycleMutex);
        m_invalidatedInStep.remove(moduleName);
    }
    m_lastModuleError.clear();
    m_lastControlResult = false;
    ModuleBase* module = getModule(moduleName);
    if (!module) {
        m_lastModuleError = tr("Module not found: %1").arg(moduleName);
        Logger::instance().error(m_lastModuleError, "Run");
        m_lastExecuteResult = false;
        return;
    }

    const QJsonObject folderAuth = folderDeleteAuthorizationForModule(module->instanceName());
    if (!folderAuth.isEmpty() || module->property(AgentFolderDeleteAuthorizationProperty).isValid()) {
        module->setProperty(AgentFolderDeleteAuthorizationProperty, folderAuth);
    }
    const QJsonObject fileOutAuth = fileOutputAuthorizationForModule(module->instanceName());
    if (!fileOutAuth.isEmpty() || module->property(AgentFileOutputAuthorizationProperty).isValid()) {
        module->setProperty(AgentFileOutputAuthorizationProperty, fileOutAuth);
    }
    emit moduleStarted(moduleName);
    module->setCancellationToken(m_cancellationToken);

    // 处理循环索引（基于 flowControlType，不再基于名称）
    ControlFlowType flowType = module->flowControlType();
    if (flowType == ControlFlowType::Loop || flowType == ControlFlowType::While) {
        if (!m_loopIndices.contains(moduleName)) {
            m_loopIndices[moduleName] = 0;
            m_activeLoops.append(moduleName);
        } else {
            m_loopIndices[moduleName]++;
        }
    }

    // 执行模块，将上一个模块的输出作为当前模块的输入
    ImageData output;
    QString moduleError;
    QMutex moduleErrorMutex;
    const QMetaObject::Connection errorConnection = connect(
        module, &IModule::errorOccurred, this,
        [&moduleError, &moduleErrorMutex](const QString& error) {
            QMutexLocker locker(&moduleErrorMutex);
            if (moduleError.isEmpty()) {
                moduleError = error;
            }
        },
        Qt::DirectConnection);
    struct ScopedConnectionDisconnect {
        QMetaObject::Connection conn;
        ~ScopedConnectionDisconnect() {
            if (conn)
                QObject::disconnect(conn);
        }
    } errorConnectionGuard{errorConnection};
    QElapsedTimer moduleTimer;
    moduleTimer.start();
    // ABI v2：强类型端口执行，携带执行上下文
    const PortValueMap portInputs = collectModuleInputs(moduleName, pipelineData);
    PortValueMap portOutputs;
    ExecutionContext execCtx;
    // T2.9（2026-11-10 评审裁定，预防性加固）：与 executeBatchParallel 同口径——成员
    // 字符串在**当前调用线程**快照成局部值后再使用，不在执行体内反复读 m_runId。
    // 静态排查结论是当前无真实竞态（m_runId 唯一写入点 tryBeginForRun，本函数只在串行
    // 执行路径上跑，池线程路径用 batchRunId 快照），此处不改行为，只把「池线程不得读
    // 可能并发变化的成员字符串」这条边界从一条路径推广到全部路径，避免后续重构把
    // 读取重新带回池线程。
    const QString execRunId = m_runId;
    execCtx.runId = execRunId;
    execCtx.frameId = m_frameId.fetch_add(1, std::memory_order_relaxed);
    execCtx.timestampMs = QDateTime::currentMSecsSinceEpoch();
    execCtx.runMode = module->flowControlType();
    execCtx.cancellationToken = m_cancellationToken;
    // 后台执行（设计 §6.2）：worker 亲和或当前已在 GUI 线程时内联执行；否则用
    // BlockingQueuedConnection 回到 GUI 线程执行，避免 gui 模块跨线程使用 QObject 亲和资源。
    // 已在 GUI 线程时直接执行可避免自等待死锁（CLI/测试同步路径）。
    ExecutionResult execResult;
    const ExecutionAffinity affinity = executionAffinityFor(moduleName, module);
    QCoreApplication* app = QCoreApplication::instance();
    auto dispatchSingle = [&](const PortValueMap& itemInputs, PortValueMap& itemOutputs,
                              ExecutionContext& itemCtx) -> ExecutionResult {
        ExecutionResult singleResult;
        if (affinity == ExecutionAffinity::Worker || !app || QThread::currentThread() == app->thread()) {
            if (affinity == ExecutionAffinity::Worker && app && QThread::currentThread() != app->thread())
                logWorkerExecutionThread(moduleName);
            singleResult = executeModuleSafe(module, itemInputs, itemOutputs, itemCtx);
            return singleResult;
        }
        // T2.2：GUI 回投改为自持有上下文 + 显式状态机。超时只取消尚未开始的回调；
        // 已进入 Running 的回调必须等其真正完成，期间模块与 job 租约保持有效。
        auto record = QSharedPointer<GuiDispatchRecord>::create();
#ifdef DEEPLUX_BUILD_TESTS
        const int timeoutMs = m_guiDispatchTimeoutMs.load(std::memory_order_acquire);
#else
        constexpr int timeoutMs = 5000;
#endif
        const quint64 generation = m_dispatchGeneration.load(std::memory_order_acquire);
        auto callback = [this, record, module, inputs = itemInputs, ctx = itemCtx, generation]() mutable {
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
            const QString dispatchError = tr("GUI-thread module dispatch failed: %1").arg(moduleName);
            Logger::instance().warning(dispatchError, "Run");
#ifdef DEEPLUX_BUILD_TESTS
            {
                QMutexLocker locker(&m_guiDispatchMutex);
                m_lastGuiDispatchErrorCode = QStringLiteral("affinity_dispatch_failed");
            }
#endif
            return ExecutionResult::fail(ExecError::Processing, dispatchError,
                                         QStringLiteral("affinity_dispatch_failed"));
        }
        if (record->done.tryAcquire(1, timeoutMs)) {
            if (record->phase.load(std::memory_order_acquire) == GuiDispatchRecord::Finished) {
                itemOutputs = record->outputs;
                return record->result;
            }
#ifdef DEEPLUX_BUILD_TESTS
            {
                QMutexLocker locker(&m_guiDispatchMutex);
                m_lastGuiDispatchErrorCode = QStringLiteral("affinity_dispatch_cancelled");
            }
#endif
            return ExecutionResult::fail(ExecError::Processing,
                                         tr("GUI-thread module dispatch cancelled: %1").arg(moduleName),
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
        Logger::instance().warning(
            QString("GUI-thread module dispatch timed out after %1 ms: %2").arg(timeoutMs).arg(moduleName), "Run");
#ifdef DEEPLUX_BUILD_TESTS
        {
            QMutexLocker locker(&m_guiDispatchMutex);
            m_lastGuiDispatchErrorCode = QStringLiteral("affinity_dispatch_timeout");
        }
#endif
        return ExecutionResult::fail(ExecError::Processing,
                                     tr("GUI-thread module dispatch timed out: %1").arg(moduleName),
                                     QStringLiteral("affinity_dispatch_timeout"));
    };

    // 阶段 C3（Auto-Map Lift）：若上游输出 List[ImageData] 连入标量端口（!multiple && !control），
    // 自动按元素依次映射执行并聚合结果列表，无需在画布复制 N 条并行分支。
    QString liftPortId;
    const QList<PortSpec> declaredInputs = module->inputPorts();
    auto isImageList = [](const QVariant& val) {
        if (val.type() != QVariant::List) {
            return false;
        }
        const QVariantList list = val.toList();
        if (list.isEmpty()) {
            return false;
        }
        for (const QVariant& elem : list) {
            if (!elem.canConvert<ImageData>()) {
                return false;
            }
        }
        return true;
    };
    for (const PortSpec& inSpec : declaredInputs) {
        if (inSpec.control || inSpec.multiple || inSpec.type == DataType::Table ||
            inSpec.type == DataType::DetectionList) {
            continue;
        }
        if (inSpec.type != DataType::Image2D && inSpec.type != DataType::HeightMap2D &&
            inSpec.type != DataType::PointCloud3D && inSpec.type != DataType::Any) {
            continue;
        }
        if (portInputs.contains(inSpec.id) && isImageList(portInputs.value(inSpec.id))) {
            liftPortId = inSpec.id;
            break;
        }
    }
    if (liftPortId.isEmpty() && declaredInputs.isEmpty() && isImageList(portInputs.value(QStringLiteral("image")))) {
        liftPortId = QStringLiteral("image");
    }

    if (!liftPortId.isEmpty()) {
        const QVariantList listInputs = portInputs.value(liftPortId).toList();
        QMap<QString, QVariantList> aggregatedPorts;
        QVariantList autoMapRows;
        ImageData representativeOutput;
        execResult = ExecutionResult::ok();
        for (int i = 0; i < listInputs.size(); ++i) {
            if (m_cancellationToken && m_cancellationToken->isCancelledFast()) {
                execResult = ExecutionResult::fail(ExecError::Cancelled, tr("模块被取消：%1").arg(moduleName));
                break;
            }
            PortValueMap singleIn = portInputs;
            singleIn.insert(liftPortId, listInputs.at(i));
            PortValueMap singleOut;
            ExecutionContext singleCtx = execCtx;
            if (i > 0) {
                singleCtx.frameId = m_frameId.fetch_add(1, std::memory_order_relaxed);
            }
            const ExecutionResult itemRes = dispatchSingle(singleIn, singleOut, singleCtx);
            if (!itemRes.success) {
                execResult = itemRes;
                break;
            }
            for (auto it = singleOut.constBegin(); it != singleOut.constEnd(); ++it) {
                aggregatedPorts[it.key()].append(it.value());
            }
            ImageData itemImg = singleOut.value(QStringLiteral("image")).value<ImageData>();
            QVariantMap itemData = itemImg.allData();
            for (auto it = singleOut.constBegin(); it != singleOut.constEnd(); ++it) {
                if (it.key() != QLatin1String("image") && !itemData.contains(it.key())) {
                    itemData.insert(it.key(), it.value());
                }
            }
            const ImageData inElemImg = listInputs.at(i).value<ImageData>();
            if (itemData.value(QStringLiteral("region_id")).toString().isEmpty()) {
                const QString inRid = inElemImg.data(QStringLiteral("region_id")).toString();
                itemData.insert(QStringLiteral("region_id"),
                                inRid.isEmpty() ? QStringLiteral("rect_%1").arg(i) : inRid);
            }
            if (itemData.value(QStringLiteral("region_label")).toString().isEmpty()) {
                const QString inRlabel = inElemImg.data(QStringLiteral("region_label")).toString();
                itemData.insert(QStringLiteral("region_label"),
                                inRlabel.isEmpty() ? QStringLiteral("区域 %1").arg(i + 1) : inRlabel);
            }
            autoMapRows.append(itemData);
            if (i == 0) {
                representativeOutput = itemImg;
            }
        }
        if (execResult.success) {
            for (auto it = aggregatedPorts.constBegin(); it != aggregatedPorts.constEnd(); ++it) {
                portOutputs.insert(it.key(), it.value());
            }
            representativeOutput.setData(QStringLiteral("auto_map_results"), autoMapRows);
            representativeOutput.removeData(QStringLiteral("region_id"));
            representativeOutput.removeData(QStringLiteral("region_label"));
            output = std::move(representativeOutput);
        }
    } else {
        execResult = dispatchSingle(portInputs, portOutputs, execCtx);
    }
    bool success = execResult.success;
    if (success) {
        QMutexLocker nodeOutputsLocker(&m_lifecycleMutex);
        m_nodeOutputs[moduleName] = portOutputs; // 缓存每端口输出供下游/单步使用
        QMutexLocker locker(&m_runObservationMutex);
        m_runPortOutputs[moduleName] = portOutputs;
    } else {
        QMutexLocker locker(&m_runObservationMutex);
        m_runPortOutputs.remove(moduleName);
    }
    if (success && liftPortId.isEmpty() && portOutputs.contains(QStringLiteral("image"))) {
        output = portOutputs.value(QStringLiteral("image")).value<ImageData>();
    }
    if (!success && !execResult.userMessage.isEmpty()) {
        QMutexLocker locker(&moduleErrorMutex);
        if (moduleError.isEmpty()) {
            moduleError = execResult.userMessage;
        }
    }
    disconnect(errorConnectionGuard.conn);
    errorConnectionGuard.conn = {};
    const qint64 elapsedMs = moduleTimer.elapsed();
    Logger::instance().info(QString("Module finished: %1 success=%2 elapsed=%3 ms")
                                .arg(moduleName)
                                .arg(success ? "true" : "false")
                                .arg(elapsedMs),
                            "Run");
    // design §13 #3（t26 F2）：gui 亲和模块单次执行超过 100ms 时告警，
    // 提示按审计流程将该模块迁移到 worker（不阻断执行，仅让现场可定位）。
    if (affinity == ExecutionAffinity::Gui && elapsedMs > 100) {
        Logger::instance().warning(
            QStringLiteral("gui 模块 %1 耗时 %2 ms，建议审计迁移到 worker").arg(moduleName).arg(elapsedMs), "Run");
    }

    // 如果执行成功，将当前输出传递为下一个模块的输入
    if (success) {
        pipelineData = output;
        m_lastControlResult = true;
        if (flowType != ControlFlowType::Sequential) {
            const QMap<QString, QVariant> values = output.allData();
            if (flowType == ControlFlowType::Conditional || flowType == ControlFlowType::ConditionalElse) {
                if (values.contains(QStringLiteral("if_result"))) {
                    m_lastControlResult = values.value(QStringLiteral("if_result")).toBool();
                } else if (values.contains(QStringLiteral("condition_result"))) {
                    m_lastControlResult = values.value(QStringLiteral("condition_result")).toBool();
                }
            } else if (flowType == ControlFlowType::While && values.contains(QStringLiteral("while_result"))) {
                m_lastControlResult = values.value(QStringLiteral("while_result")).toBool();
            } else if (flowType == ControlFlowType::StopLoop &&
                       values.contains(QStringLiteral("stop_while_requested"))) {
                m_lastControlResult = values.value(QStringLiteral("stop_while_requested")).toBool();
            }
        }
        {
            QMutexLocker locker(&m_lastOutputMutex);
            m_lastOutput = output;
            m_lastOutputModuleName = moduleName;
            m_moduleOutputs[moduleName] = output;
        }
        // 多视口绑定路由（Phase 1）：按 moduleId / region:* 端口记录可展示媒体（受捕获开关门控），
        // UI 轮末按视口绑定取用；主显示流仍只由显式显示节点驱动。
        recordDisplayMedia(moduleName, output, portOutputs, static_cast<quint64>(execCtx.frameId), execRunId);
        // 只让显式显示节点刷新主视图；延时同帧携带到 UI 的 latest-wins coalescer。
        if (auto* displayPort = dynamic_cast<IDisplayPort*>(module)) {
            const int delayMs = qMax(0, displayPort->getDisplayData().metadata().value("delay").toInt());
            publishDisplayFrame(moduleName, output, static_cast<quint64>(execCtx.frameId), execRunId, delayMs,
                                displayPort->preferredViewport());
        }
    } else {
        {
            QMutexLocker locker(&moduleErrorMutex);
            m_lastModuleError = moduleError.trimmed();
        }
        if (m_lastModuleError.isEmpty()) {
            m_lastModuleError = tr("Module execution failed: %1").arg(moduleName);
        }
        output.setData(QStringLiteral("error"), m_lastModuleError);
        QMutexLocker locker(&m_lastOutputMutex);
        m_moduleOutputs[moduleName] = output;
        locker.unlock();
        QMutexLocker observationLocker(&m_runObservationMutex);
        if (m_runObservation.result.failedModule.isEmpty()) {
            m_runObservation.result.failedModule = moduleName;
            m_runObservation.result.errorCode = execResult.errorCode;
            m_runObservation.result.diagnostics =
                execResult.diagnostics.isEmpty() ? m_lastModuleError : execResult.diagnostics;
            if (execResult.diagnostics.startsWith(QLatin1String("port=")))
                m_runObservation.result.failedPort = execResult.diagnostics.section(QLatin1Char(' '), 0, 0).mid(5);
        }
    }

    m_lastExecuteResult = success;

    {
        ModuleRuntimeInfo runtimeInfo;
        runtimeInfo.valid = true;
        runtimeInfo.success = success;
        runtimeInfo.skipped = false;
        runtimeInfo.elapsedMs = static_cast<int>(elapsedMs);
        runtimeInfo.errorMessage = success ? QString() : m_lastModuleError;
        runtimeInfo.finishedAt = QDateTime::currentDateTime();
        recordModuleRuntime(moduleName, runtimeInfo);
    }

    emit moduleFinished(moduleName, success, static_cast<int>(elapsedMs));

    if (!success) {
        Logger::instance().error(QString("Module execution failed: %1: %2").arg(moduleName, m_lastModuleError), "Run");
    }
}

PortValueMap RunEngine::collectBypass(const QString& moduleName) {
    QReadLocker locker(&m_moduleLock);
    ModuleBase* dm = m_moduleMap.value(moduleName, nullptr);
    const QList<PortSpec> inPorts = dm ? dm->inputPorts() : QList<PortSpec>{};
    const QList<PortSpec> outPorts = dm ? dm->outputPorts() : QList<PortSpec>{};
    const QSet<QString> bypassable = bypassableOutputPorts(inPorts, outPorts);

    // 按目标端口 toPort 收集上游值
    PortValueMap received;
    for (const ModuleConnection& conn : m_connections) {
        if (conn.toModuleId != moduleName || conn.edgeType == QLatin1String("control"))
            continue;
        const PortValueMap uo = m_nodeOutputs.value(conn.fromModuleId);
        if (uo.contains(conn.fromPort))
            received.insert(conn.toPort, uo.value(conn.fromPort));
    }

    PortValueMap bypass;
    for (const PortSpec& out : outPorts) {
        if (bypassable.contains(out.id) && received.contains(out.id) &&
            portValueMatchesType(received.value(out.id), out.type)) {
            bypass.insert(out.id, received.value(out.id));
        }
    }
    if (!bypass.contains(QStringLiteral("image")) && received.contains(QStringLiteral("image")))
        bypass.insert(QStringLiteral("image"), received.value(QStringLiteral("image")));
    return bypass;
}

void RunEngine::executeOrBypassModule(const QString& moduleName, ImageData& pipelineData) {
    if (isModuleDisabled(moduleName)) {
        // 禁用节点不执行、不产生旧结果；可旁路端口原样传递
        const PortValueMap bypass = collectBypass(moduleName);
        {
            QMutexLocker nodeOutputsLocker(&m_lifecycleMutex);
            m_nodeOutputs[moduleName] = bypass;
        }
        if (bypass.contains(QStringLiteral("image"))) {
            QMutexLocker locker(&m_lastOutputMutex);
            m_moduleOutputs[moduleName] = bypass.value(QStringLiteral("image")).value<ImageData>();
        }
        emit moduleSkipped(moduleName);
        recordModuleRuntime(moduleName,
                            ModuleRuntimeInfo{true, true, true, 0, QString(), QDateTime::currentDateTime()});
        m_lastExecuteResult = true; // 旁路不算失败
        m_lastControlResult = true;
        return;
    }

    executeModule(moduleName, pipelineData);
}

} // namespace DeepLux

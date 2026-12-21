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

void RunEngine::addModuleLocked(ModuleBase* module) {
    QWriteLocker locker(&m_moduleLock);
    if (module && !m_modules.contains(module)) {
        m_modules.append(module);
        QString key = runtimeModuleName(module);
        m_moduleMap[key] = module;
        cacheExecutionAffinity(module); // 后台执行（设计 §6.1）：随模块加入缓存亲和性
        Logger::instance().debug(QString("Module added to engine: %1").arg(key), "Run");
    }
}

void RunEngine::addModule(ModuleBase* module) {
    // 阶6 复核（四轮 P0-2）：检查与修改在同一维护租约内原子完成。
    if (!tryAcquireMaintenance()) {
        Logger::instance().warning(tr("Cannot add modules while the flow is running"), "Run");
        return;
    }
    addModuleLocked(module);
    releaseMaintenance();
}

bool RunEngine::loadProject(Project* project, ModuleFactory factory) {
    // 阶6 复核（四轮 P0-2）：整个加载过程持有维护租约，stop()+清空+建模块+添加
    // 期间无运行启动、无并发维护，杜绝混合工程状态与悬空模块指针。
    if (!tryAcquireMaintenance()) {
        emit errorOccurred(tr("Cannot load a project while the flow is running"));
        return false;
    }
    stop();
    clearModulesLocked();

    if (!project) {
        releaseMaintenance();
        emit errorOccurred(tr("No project to load"));
        return false;
    }

    if (!factory) {
        factory = [](const ModuleInstance& inst) -> ModuleBase* {
            PluginManager& pluginManager = PluginManager::instance();
            if (!pluginManager.isPluginLoaded(inst.moduleId) && !pluginManager.loadPlugin(inst.moduleId, 5000)) {
                return nullptr;
            }

            IModule* module = pluginManager.createModule(inst.moduleId);
            ModuleBase* moduleBase = qobject_cast<ModuleBase*>(module);
            if (!moduleBase) {
                pluginManager.destroyModule(module);
                return nullptr;
            }
            return moduleBase;
        };
    }

    m_disabledModules.clear();
    for (const ModuleInstance& inst : project->modules()) {
        ModuleBase* module = factory(inst);
        if (!module) {
            clearModulesLocked();
            releaseMaintenance();
            emit errorOccurred(tr("Cannot create module: %1").arg(inst.moduleId));
            return false;
        }

        module->setProperty("deeplux.pluginId", inst.moduleId);
        module->setInstanceName(inst.id);
        module->setParams(inst.params);
        if (!module->initialize()) {
            if (!PluginManager::instance().destroyModule(module))
                delete module;
            clearModulesLocked();
            releaseMaintenance();
            emit errorOccurred(tr("Cannot initialize module: %1").arg(inst.moduleId));
            return false;
        }

        m_ownedModules.append(module);
        addModuleLocked(module);

        // 阶段 B: 断点/禁用同步
        if (inst.breakpoint)
            setBreakpoint(inst.id, true);
        if (!inst.enabled)
            m_disabledModules.insert(inst.id);
    }

    QString orderError;
    if (!buildExecutionOrder(project, orderError)) {
        clearModulesLocked();
        releaseMaintenance();
        emit errorOccurred(orderError);
        return false;
    }

    {
        QMutexLocker observationLocker(&m_runObservationMutex);
        m_loadedProject = project;
        m_loadedProjectFingerprint = projectDigest(project);
    }

    releaseMaintenance();
    return true;
}

void RunEngine::removeModule(const QString& moduleId) {
    // 阶6 复核（四轮 P0-2）：检查与删除同租约原子，删除期间无运行持有模块指针。
    if (!tryAcquireMaintenance()) {
        Logger::instance().warning(tr("Cannot remove modules while the flow is running"), "Run");
        return;
    }
    QString removedName;
    // L5-I1/I3：先取 lifecycle 再取 moduleLock（全局锁序），保证 m_nodeOutputs 写受保护
    QMutexLocker lifecycleLocker(&m_lifecycleMutex);
    QWriteLocker locker(&m_moduleLock);
    for (int i = 0; i < m_modules.size(); ++i) {
        ModuleBase* module = m_modules[i];
        if (module->id() == moduleId || runtimeModuleName(module) == moduleId) {
            removedName = runtimeModuleName(module);
            m_moduleMap.remove(removedName);
            m_modules.removeAt(i);
            m_disabledModules.remove(removedName);
            forgetExecutionAffinity(removedName); // 后台执行（设计 §6.1）：热替换不沿用旧亲和性
            m_nodeOutputs.remove(removedName);
            m_executionOrder.removeAll(removedName); // 从拓扑序移除，不清空剩余 DAG
            {
                QMutexLocker bl(&m_breakpointMutex);
                m_breakpoints.remove(removedName);
            }
            if (m_ownedModules.removeOne(module)) {
                if (!PluginManager::instance().destroyModule(module))
                    delete module;
            }
            break;
        }
    }
    // 用解析后的名称清理连接，避免插件ID vs 实例名不匹配
    for (int i = m_connections.size() - 1; i >= 0; --i) {
        if (m_connections[i].fromModuleId == removedName || m_connections[i].toModuleId == removedName) {
            m_connections.removeAt(i);
        }
    }
    for (int i = m_controlEdges.size() - 1; i >= 0; --i) {
        if (m_controlEdges[i].fromModuleId == removedName || m_controlEdges[i].toModuleId == removedName) {
            m_controlEdges.removeAt(i);
        }
    }
    // 清除已删节点的运行期输出和单步/暂停状态
    if (!removedName.isEmpty()) {
        m_triggeredControlEdges.remove(removedName);
        m_reentrantModules.remove(removedName);
        m_loopRegions.remove(removedName);
        for (auto region = m_loopRegions.begin(); region != m_loopRegions.end(); ++region)
            region->remove(removedName);
        invalidateModuleOutput(removedName);
        resetStepState();
        // 阶6 五轮：暂停态写入加锁，与锁内读取串行化。
        {
            QMutexLocker locker(&m_lifecycleMutex);
            if (m_pauseResumeModule == removedName) {
                m_pauseResumeModule.clear();
                m_pausedAtBreakpoint = false;
            }
        }
    }
    releaseMaintenance();
}

void RunEngine::clearModulesLocked() {
    QMutexLocker lifecycleLocker(&m_lifecycleMutex);
    QWriteLocker locker(&m_moduleLock);
    clearLatestDisplayFrames();
    for (ModuleBase* module : m_ownedModules) {
        if (!PluginManager::instance().destroyModule(module))
            delete module;
    }
    m_ownedModules.clear();
    m_modules.clear();
    m_moduleMap.clear();
    m_executionOrder.clear();
    m_disabledModules.clear();
    m_connections.clear();
    m_controlEdges.clear();
    m_loopBackEdges.clear();
    m_reentrantModules.clear();
    m_loopRegions.clear();
    m_nodeOutputs.clear();
    m_invalidatedInStep.clear();
    {
        // 后台执行（设计 §6.1）：清空模块时同步清空亲和性缓存，避免重载工程沿用旧值。
        QMutexLocker affinityLocker(&m_affinityMutex);
        m_executionAffinity.clear();
    }
    {
        QMutexLocker runtimeLocker(&m_runtimeInfoMutex);
        m_moduleRuntimeInfo.clear();
    }
    clearBreakpointPauseState();
    locker.unlock();
    {
        QMutexLocker bl(&m_breakpointMutex);
        m_breakpoints.clear();
    }
    clearOutputs();
    resetStepState();
#ifdef DEEPLUX_BUILD_TESTS
    if (m_testBeforeCompletedSnapshotClearHook)
        m_testBeforeCompletedSnapshotClearHook();
#endif
    QMutexLocker observationLocker(&m_runObservationMutex);
    {
        QMutexLocker valueLocker(&m_outputMutex);
        QMutexLocker imageLocker(&m_lastOutputMutex);
        m_lastFinishedValues.clear();
        m_lastFinishedImages.clear();
        m_lastFinishedPortOutputs.clear();
    }
    m_runPortOutputs.clear();
    m_loadedProject.clear();
    m_loadedProjectFingerprint.clear();
}

void RunEngine::clearModules() {
    // 阶6 复核（四轮 P0-2）：检查与清空同维护租约原子完成。
    if (!tryAcquireMaintenance()) {
        Logger::instance().warning(tr("Cannot clear modules while a module is executing"), "Run");
        return;
    }
    clearModulesLocked();
    releaseMaintenance();
}

QList<ModuleBase*> RunEngine::modules() const {
    QReadLocker locker(&m_moduleLock);
    return m_modules;
}

ExecutionAffinity RunEngine::executionAffinityFor(const QString& moduleName, ModuleBase* module) const {
    {
        QMutexLocker locker(&m_affinityMutex);
        const auto it = m_executionAffinity.constFind(moduleName);
        if (it != m_executionAffinity.constEnd()) {
            return it.value();
        }
    }
    return affinityForModule(module);
}

void RunEngine::cacheExecutionAffinity(ModuleBase* module) {
    if (!module) {
        return;
    }
    const QString key = runtimeModuleName(module);
    if (key.isEmpty()) {
        return;
    }
    const ExecutionAffinity affinity = affinityForModule(module);
    QMutexLocker locker(&m_affinityMutex);
    m_executionAffinity.insert(key, affinity);
}

void RunEngine::forgetExecutionAffinity(const QString& moduleName) {
    QMutexLocker locker(&m_affinityMutex);
    m_executionAffinity.remove(moduleName);
}

#ifdef DEEPLUX_BUILD_TESTS
void RunEngine::setModuleExecutionAffinityForTest(const QString& moduleName, ExecutionAffinity affinity) {
    QMutexLocker locker(&m_affinityMutex);
    m_executionAffinity.insert(moduleName, affinity);
}

bool RunEngine::isParallelEligibleForTest(const QString& moduleName) const {
    ModuleBase* module = getModule(moduleName);
    return module && isParallelEligible(module);
}
#endif

bool RunEngine::isParallelEligible(ModuleBase* module) const {
    if (!module) {
        return false;
    }
    // 后台执行（设计 §6.3）：worker 亲和 + 线程安全 + 非阻塞 + 无断点才可进入并行池。
    if (executionAffinityFor(runtimeModuleName(module), module) != ExecutionAffinity::Worker) {
        return false;
    }
    return module->isThreadSafe() && !module->isBlocking() && !hasBreakpoint(runtimeModuleName(module));
}

ModuleBase* RunEngine::getModule(const QString& moduleName) const {
    QReadLocker locker(&m_moduleLock);
    return m_moduleMap.value(moduleName, nullptr);
}

int RunEngine::getModuleIndex(const QString& moduleName) const {
    QReadLocker locker(&m_moduleLock);
    for (int i = 0; i < m_modules.size(); ++i) {
        if (runtimeModuleName(m_modules[i]) == moduleName) {
            return i;
        }
    }
    return -1;
}

void RunEngine::setOutput(const QString& moduleName, const QString& varName, const QVariant& value) {
    {
        QMutexLocker locker(&m_outputMutex);
        m_outputMap[moduleName][varName] = value;
    }
    emit outputChanged(moduleName, varName, value);
}

QVariant RunEngine::getOutput(const QString& moduleName, const QString& varName) const {
    QMutexLocker locker(&m_outputMutex);
    if (m_outputMap.contains(moduleName) && m_outputMap[moduleName].contains(varName)) {
        return m_outputMap[moduleName][varName];
    }
    return QVariant();
}

bool RunEngine::hasOutput(const QString& moduleName, const QString& varName) const {
    QMutexLocker locker(&m_outputMutex);
    return m_outputMap.contains(moduleName) && m_outputMap[moduleName].contains(varName);
}

void RunEngine::clearOutputs() {
    {
        QMutexLocker locker(&m_outputMutex);
        m_outputMap.clear();
    }
    clearModuleOutputs();
}

void RunEngine::clearModuleOutputs() {
    QMutexLocker locker(&m_lastOutputMutex);
    m_lastOutput = ImageData();
    m_lastOutputModuleName.clear();
    m_moduleOutputs.clear();
}

void RunEngine::clearBreakpointPauseState() {
    // 阶6 五轮：暂停态清理自身加锁（递归锁，允许已持锁调用者重入），
    // 与 isPausedAtBreakpoint()/resume()/executeRun 的锁内读取串行化。
    QMutexLocker locker(&m_lifecycleMutex);
    m_pauseResumeModule.clear();
    m_pausePipelineData = ImageData();
    m_breakpointPausedAt = QDateTime();
    m_pausedAtBreakpoint = false;
    m_skipBreakpointOnce = false;
    // 后台执行（设计 §5.3）：清理暂停原因与用户暂停请求，防止旧 resume 重启。
    m_pauseReason = PauseReason::None;
    m_userPauseRequested.store(false, std::memory_order_release);
}

ImageData RunEngine::lastOutput() const {
    QMutexLocker locker(&m_lastOutputMutex);
    return m_lastOutput;
}

QString RunEngine::lastOutputModuleName() const {
    QMutexLocker locker(&m_lastOutputMutex);
    return m_lastOutputModuleName;
}

ImageData RunEngine::moduleOutput(const QString& moduleName) const {
    QMutexLocker locker(&m_lastOutputMutex);
    return m_moduleOutputs.value(moduleName);
}

RunEngine::CurrentImageInputSnapshot
RunEngine::currentExecutionModuleImageInput(const QString& moduleName, const QString& upstreamSourceModuleName,
                                            ImageData& image) const {
    image = ImageData();

    ImageData pipelineData;
    QMap<QString, PortValueMap> nodeOutputs;
    QString stepCursor;
    QString pausedModule;
    QString runId;
    RunState contextState = RunState::Idle;
    int lifecycleGeneration = 0;
    bool pausedContext = false;
    {
        QMutexLocker lifecycleLocker(&m_lifecycleMutex);
        const bool stepContext = !m_stepCurrentModuleName.isEmpty() && !m_executing.load() && !m_maintenance.load();
        pausedContext =
            state() == RunState::Paused && m_pausedAtBreakpoint && !m_executing.load() && !m_maintenance.load();
        if (!stepContext && !pausedContext)
            return CurrentImageInputSnapshot::NoContext;
        pipelineData = pausedContext ? m_pausePipelineData : m_stepPipelineData;
        stepCursor = m_stepCurrentModuleName;
        pausedModule = m_pauseResumeModule;
        runId = m_runId;
        contextState = state();
        lifecycleGeneration = m_lifecycleGeneration.load();
        // A step/paused context is quiescent here; lifecycle locking prevents a new
        // execution or maintenance lease until this consistent output snapshot is copied.
        nodeOutputs = m_nodeOutputs;
    }
    const bool upstreamExecuted = nodeOutputs.contains(upstreamSourceModuleName);

    PortValueMap inputs;
    bool targetFound = false;
    {
        QReadLocker moduleLocker(&m_moduleLock);
        ModuleBase* module = m_moduleMap.value(moduleName, nullptr);
        if (module) {
            targetFound = true;
            bool imageInputIsMultiple = false;
            for (const PortSpec& input : module->inputPorts()) {
                if (input.id == QLatin1String("image")) {
                    imageInputIsMultiple = input.multiple;
                    break;
                }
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
            if (incoming.isEmpty()) {
                inputs.insert(QStringLiteral("image"), QVariant::fromValue(pipelineData));
            } else if (!imageInputIsMultiple) {
                for (const ModuleConnection& connection : incoming) {
                    if (connection.toPort != QLatin1String("image"))
                        continue;
                    const PortValueMap upstream = nodeOutputs.value(connection.fromModuleId);
                    if (upstream.contains(connection.fromPort))
                        inputs.insert(QStringLiteral("image"), upstream.value(connection.fromPort));
                }
            }
        }
    }

    const QVariant imageInput = inputs.value(QStringLiteral("image"));
    const bool inputAvailable = imageInput.canConvert<ImageData>() && !imageInput.value<ImageData>().isEmpty();
    if (inputAvailable)
        image = imageInput.value<ImageData>();

    {
        QMutexLocker lifecycleLocker(&m_lifecycleMutex);
        const bool unchangedContext =
            lifecycleGeneration == m_lifecycleGeneration.load() && !m_executing.load() && !m_maintenance.load() &&
            state() == contextState &&
            (pausedContext ? (m_pausedAtBreakpoint && m_pauseResumeModule == pausedModule && m_runId == runId)
                           : (!m_stepCurrentModuleName.isEmpty() && m_stepCurrentModuleName == stepCursor));
        if (!unchangedContext || !targetFound) {
            image = ImageData();
            return CurrentImageInputSnapshot::ContextChanged;
        }
    }
    if (!upstreamExecuted)
        return CurrentImageInputSnapshot::UpstreamNotExecuted;
    if (!inputAvailable)
        return CurrentImageInputSnapshot::NotMaterialized;
    return CurrentImageInputSnapshot::Available;
}

bool RunEngine::runOutputSnapshot(const QString& runId, const QString& moduleName, ImageData& image,
                                  QMap<QString, QVariant>& values, PortValueMap& ports) const {
    QMutexLocker runLocker(&m_runObservationMutex);
    const bool current =
        m_runObservation.runId == runId && m_runObservation.finished && m_runObservation.result.success;
    const bool recent =
        m_lastFinishedRun.runId == runId && m_lastFinishedRun.finished && m_lastFinishedRun.result.success;
    if (runId.isEmpty() || (!current && !recent))
        return false;
    if (current) {
        QMutexLocker valueLocker(&m_outputMutex);
        QMutexLocker imageLocker(&m_lastOutputMutex);
        values = m_outputMap.value(moduleName);
        image = m_moduleOutputs.value(moduleName);
        ports = m_runPortOutputs.value(moduleName);
    } else {
        values = m_lastFinishedValues.value(moduleName);
        image = m_lastFinishedImages.value(moduleName);
        ports = m_lastFinishedPortOutputs.value(moduleName);
    }
    const QMap<QString, QVariant> imageData = image.allData();
    for (auto it = imageData.cbegin(); it != imageData.cend(); ++it)
        if (!values.contains(it.key()))
            values.insert(it.key(), it.value());
    return true;
}

void RunEngine::invalidateModuleOutput(const QString& moduleName, bool markDirtyInStep) {
    if (markDirtyInStep) {
        QMutexLocker lifecycleLocker(&m_lifecycleMutex);
        m_invalidatedInStep.insert(moduleName);
    }
    {
        QMutexLocker locker(&m_outputMutex);
        m_outputMap.remove(moduleName);
    }
    QMutexLocker locker(&m_lastOutputMutex);
    m_moduleOutputs.remove(moduleName);
    if (m_lastOutputModuleName == moduleName) {
        m_lastOutput = ImageData();
        m_lastOutputModuleName.clear();
    }
}

int RunEngine::totalRuns() const {
    QMutexLocker locker(&m_statsMutex);
    return m_totalRuns;
}

int RunEngine::successRuns() const {
    QMutexLocker locker(&m_statsMutex);
    return m_successRuns;
}

int RunEngine::failedRuns() const {
    QMutexLocker locker(&m_statsMutex);
    return m_failedRuns;
}

int RunEngine::lastElapsedMs() const {
    QMutexLocker locker(&m_statsMutex);
    return m_lastElapsedMs;
}

RunObservation RunEngine::runObservation(const QString& runId) const {
    QMutexLocker locker(&m_runObservationMutex);
    if (!m_cycleSessionObservation.runId.isEmpty() &&
        (runId == m_cycleSessionObservation.runId || (runId.isEmpty() && !m_cycleSessionObservation.finished)))
        return m_cycleSessionObservation;
    if ((runId.isEmpty() || runId == m_runObservation.runId) && !m_runObservation.runId.isEmpty())
        return m_runObservation;
    if (runId == m_lastFinishedRun.runId)
        return m_lastFinishedRun;
    return {};
}

RunResult RunEngine::lastRunResult() const {
    QMutexLocker locker(&m_runObservationMutex);
    return m_lastFinishedRun.result;
}

QString RunEngine::currentModuleName() const {
    QMutexLocker locker(&m_runObservationMutex);
    return m_runObservation.finished ? QString() : m_runObservation.currentModule;
}

RunExecutionCandidates RunEngine::runExecutionCandidates() const {
    RunExecutionCandidates result;
    QMutexLocker lifecycleLocker(&m_lifecycleMutex);
    {
        QMutexLocker observationLocker(&m_runObservationMutex);
        result.project = m_loadedProject.data();
        result.projectFingerprint = m_loadedProjectFingerprint;
    }
    if (m_executing.load(std::memory_order_acquire) || m_maintenance.load(std::memory_order_acquire))
        return result;

    QReadLocker moduleLocker(&m_moduleLock);
    QStringList order = m_executionOrder;
    if (order.isEmpty()) {
        for (ModuleBase* module : m_modules)
            order.append(runtimeModuleName(module));
    }
    if (order.isEmpty()) {
        result.complete = true;
        return result;
    }

    for (const QString& moduleId : order) {
        if (!m_disabledModules.contains(moduleId))
            result.moduleIds.append(moduleId);
    }
    result.complete = true;
    result.mayRepeat = !m_loopBackEdges.isEmpty();
    for (const QString& moduleId : result.moduleIds) {
        ModuleBase* module = m_moduleMap.value(moduleId, nullptr);
        if (module && (module->flowControlType() == ControlFlowType::Loop ||
                       module->flowControlType() == ControlFlowType::While || m_reentrantModules.contains(moduleId))) {
            result.mayRepeat = true;
            break;
        }
    }
    return result;
}

RunExecutionCandidates RunEngine::stepExecutionCandidates() const {
    RunExecutionCandidates result;
    QMutexLocker lifecycleLocker(&m_lifecycleMutex);
    {
        QMutexLocker observationLocker(&m_runObservationMutex);
        result.project = m_loadedProject.data();
        result.projectFingerprint = m_loadedProjectFingerprint;
    }
    if (m_executing.load(std::memory_order_acquire) || m_maintenance.load(std::memory_order_acquire))
        return result;

    QReadLocker moduleLocker(&m_moduleLock);
    QStringList order = m_executionOrder;
    if (order.isEmpty()) {
        for (ModuleBase* module : m_modules)
            order.append(runtimeModuleName(module));
    }
    if (order.isEmpty()) {
        result.complete = false;
        return result;
    }

    QString target = m_stepCurrentModuleName;
    if (target.isEmpty() && !m_controlEdges.isEmpty()) {
        QSet<QString> hasIncoming;
        for (const ModuleConnection& connection : m_connections) {
            if (!m_loopBackEdges.contains(connectionKey(connection)))
                hasIncoming.insert(connection.toModuleId);
        }
        for (const QString& moduleId : order) {
            if (!hasIncoming.contains(moduleId)) {
                target = moduleId;
                break;
            }
        }
    } else if (target.isEmpty()) {
        target = order.first();
    }

    if (target.isEmpty() || !m_moduleMap.contains(target))
        return result;
    if (!m_disabledModules.contains(target))
        result.moduleIds.append(target);
    result.complete = true;
    return result;
}

RunExecutionCandidates RunEngine::resumeExecutionCandidates() const {
    RunExecutionCandidates result;
    QMutexLocker lifecycleLocker(&m_lifecycleMutex);
    {
        QMutexLocker observationLocker(&m_runObservationMutex);
        result.project = m_loadedProject.data();
        result.projectFingerprint = m_loadedProjectFingerprint;
    }
    if (state() != RunState::Paused || !m_pausedAtBreakpoint || m_pauseResumeModule.isEmpty() ||
        m_executing.load(std::memory_order_acquire) || m_maintenance.load(std::memory_order_acquire))
        return result;

    QReadLocker moduleLocker(&m_moduleLock);
    const QString start = m_pauseResumeModule;
    if (!m_moduleMap.contains(start))
        return result;

    if (!m_controlEdges.isEmpty()) {
        QSet<QString> visited;
        QSet<QString> active;
        std::function<void(const QString&)> visit = [&](const QString& moduleId) {
            if (active.contains(moduleId)) {
                result.mayRepeat = true;
                return;
            }
            if (visited.contains(moduleId))
                return;
            visited.insert(moduleId);
            active.insert(moduleId);
            if (!m_disabledModules.contains(moduleId))
                result.moduleIds.append(moduleId);
            for (const ModuleConnection& edge : m_controlEdges) {
                if (edge.fromModuleId != moduleId)
                    continue;
                if (m_loopBackEdges.contains(connectionKey(edge)))
                    result.mayRepeat = true;
                visit(edge.toModuleId);
            }
            active.remove(moduleId);
        };
        visit(start);
        result.complete = true;
        return result;
    }

    QStringList order = m_executionOrder;
    if (order.isEmpty()) {
        for (ModuleBase* module : m_modules)
            order.append(runtimeModuleName(module));
    }
    const int startIndex = order.indexOf(start);
    if (startIndex < 0)
        return result;
    QSet<QString> candidates;
    for (int i = startIndex; i < order.size(); ++i) {
        candidates.insert(order.at(i));
        if (!m_disabledModules.contains(order.at(i)))
            result.moduleIds.append(order.at(i));
    }
    if (!m_loopBackEdges.isEmpty()) {
        for (const ModuleConnection& edge : m_connections) {
            if (!m_loopBackEdges.contains(connectionKey(edge)) || !candidates.contains(edge.fromModuleId))
                continue;
            result.mayRepeat = true;
            if (!m_disabledModules.contains(edge.toModuleId) && !result.moduleIds.contains(edge.toModuleId))
                result.moduleIds.append(edge.toModuleId);
        }
    }
    for (const QString& moduleId : result.moduleIds) {
        ModuleBase* module = m_moduleMap.value(moduleId, nullptr);
        if (module &&
            (module->flowControlType() == ControlFlowType::Loop ||
             module->flowControlType() == ControlFlowType::While ||
             module->flowControlType() == ControlFlowType::LoopEnd ||
             module->flowControlType() == ControlFlowType::WhileEnd || m_reentrantModules.contains(moduleId))) {
            result.mayRepeat = true;
            break;
        }
    }
    result.complete = true;
    return result;
}

QString RunEngine::lastRunId() const {
    QMutexLocker locker(&m_runObservationMutex);
    if (!m_cycleSessionObservation.runId.isEmpty() && !m_cycleSessionObservation.finished)
        return m_cycleSessionObservation.runId;
    return m_runObservation.runId;
}

QString RunEngine::stepRunId() const {
    QMutexLocker locker(&m_lifecycleMutex);
    return m_stepCurrentModuleName.isEmpty() ? QString() : m_runId;
}

} // namespace DeepLux

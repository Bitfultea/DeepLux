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

QList<RunEngine::FlowIssue> RunEngine::validateFlowIssues() const {
    QList<FlowIssue> issues;
    QReadLocker locker(&m_moduleLock);
    for (ModuleBase* module : m_modules) {
        const QString id = runtimeModuleName(module);
        const QList<PortSpec> inPorts = module->inputPorts();
        const QList<PortSpec> outPorts = module->outputPorts();
        for (const PortSpec& in : inPorts) {
            if (!in.required || in.id == QLatin1String("image"))
                continue;
            bool supplied = false;
            for (const ModuleConnection& conn : m_connections) {
                if (conn.toModuleId != id || conn.toPort != in.id)
                    continue;
                supplied = true;
                break;
            }
            if (!supplied) {
                FlowIssue issue;
                issue.code = QStringLiteral("missing_required_input");
                issue.node = id;
                issue.port = in.id;
                issue.message = tr("节点 %1 的必需输入端口 %2 无上游连接").arg(id, in.id);
                issues.append(issue);
            }
        }

        // 阶段 B 复核: 禁用节点无法旁路的输出端口若被下游依赖，运行前报错（含类型校验）
        if (m_disabledModules.contains(id)) {
            const QSet<QString> bypassable = bypassableOutputPorts(inPorts, outPorts);
            for (const ModuleConnection& conn : m_connections) {
                if (conn.fromModuleId != id || conn.edgeType == QLatin1String("control"))
                    continue;
                if (!bypassable.contains(conn.fromPort)) {
                    FlowIssue issue;
                    issue.code = QStringLiteral("disabled_output_bypass_conflict");
                    issue.node = id;
                    issue.port = conn.fromPort;
                    issue.message = tr("禁用节点 %1 无法旁路输出端口 %2，但被下游依赖").arg(id, conn.fromPort);
                    issues.append(issue);
                }
            }
        }
    }
    return issues;
}

QStringList RunEngine::validateFlow(QString* failedModule, QString* failedPort) const {
    if (failedModule)
        failedModule->clear();
    if (failedPort)
        failedPort->clear();
    QStringList errors;
    for (const FlowIssue& issue : validateFlowIssues()) {
        errors.append(issue.message);
        if (failedModule && failedModule->isEmpty()) {
            *failedModule = issue.node;
            if (failedPort)
                *failedPort = issue.port;
        }
    }
    return errors;
}

QStringList RunEngine::validateProjectFlow(const Project* project) {
    if (!project)
        return {tr("No project opened")};
    if (!tryAcquireMaintenance())
        return {tr("Flow is running; validation is unavailable")};

    QStringList errors;
    {
        QList<ModuleBase*> runtimeModules;
        {
            QReadLocker locker(&m_moduleLock);
            runtimeModules = m_modules;
        }
        const QList<ModuleInstance> projectModules = project->modules();
        bool runtimeMatchesProject = runtimeModules.size() == projectModules.size();
        for (int i = 0; runtimeMatchesProject && i < projectModules.size(); ++i) {
            runtimeMatchesProject = runtimeModules[i] && runtimeModuleName(runtimeModules[i]) == projectModules[i].id &&
                                    runtimePluginId(runtimeModules[i]) == projectModules[i].moduleId;
        }
        if (!runtimeMatchesProject) {
            errors.append(
                tr("Runtime modules are out of sync with the current project; synchronize before validation"));
        } else if (runtimeModules.isEmpty()) {
            errors.append(tr("Flow contains no modules"));
        } else {
            // buildExecutionOrder mutates several caches. Keep that mutation isolated in a scratch engine while
            // reusing the already initialized runtime modules; it does not initialize plugins or execute modules.
            RunEngine validator;
            for (int i = 0; i < runtimeModules.size(); ++i) {
                ModuleBase* module = runtimeModules[i];
                validator.addModule(module);
                if (!projectModules[i].enabled)
                    validator.setModuleDisabled(projectModules[i].id, true);
            }

            QString graphError;
            if (!validator.buildExecutionOrder(project, graphError) && !graphError.isEmpty())
                errors.append(graphError);
            errors.append(validator.validateFlow());
        }
    }
    releaseMaintenance();
    return errors;
}

bool RunEngine::synchronizeProjectModules(Project* project, const QList<ModuleBase*>& modules, QString& error) {
    error.clear();
    if (!project) {
        error = tr("No project opened");
        return false;
    }
    if (!tryAcquireMaintenance()) {
        error = tr("Cannot synchronize modules while the flow is running");
        return false;
    }

    const QList<ModuleInstance> projectModules = project->modules();
    QSet<QString> instanceIds;
    QSet<ModuleBase*> modulePointers;
    bool validInput = modules.size() == projectModules.size();
    for (int i = 0; validInput && i < modules.size(); ++i) {
        ModuleBase* module = modules[i];
        const ModuleInstance& instance = projectModules[i];
        validInput = module && module->isInitialized() && module->instanceName() == instance.id &&
                     runtimePluginId(module) == instance.moduleId && !instanceIds.contains(instance.id) &&
                     !modulePointers.contains(module) && !m_ownedModules.contains(module);
        if (validInput) {
            instanceIds.insert(instance.id);
            modulePointers.insert(module);
        }
    }
    if (!validInput) {
        error = tr("GUI modules do not match the current project");
        releaseMaintenance();
        return false;
    }

    // 同工程增量单步恢复：在同一工程单步执行中途插入下游节点/改线/调参再点单步时，
    // 保留未失效模块的输出缓存与单步游标，不强制清回流程起点；切换工程或已停止时走全清。
    bool sameProjectMidStep = false;
    QString savedStepModule;
    ImageData savedStepPipelineData;
    QString savedRunId;
    qint64 savedFrameId = 0;
    QDateTime savedRunStartTime;
    bool savedRunAllSuccess = true;
    QString savedRunFirstError;
    QSet<QString> savedInvalidated;
    QSet<QString> savedExistingNames;
    QList<ModuleConnection> savedControlEdges;
    QList<ModuleConnection> savedDataEdges;
    QStringList savedControlQueue;
    QSet<QString> savedControlActivated;
    QSet<QString> savedControlProcessed;
    QMap<QString, int> savedLoopIndices;
    QStringList savedActiveLoops;
    QMap<QString, ImageData> savedModuleOutputs;
    ImageData savedLastOutput;
    QString savedLastOutputModuleName;
    QMap<QString, QMap<QString, QVariant>> savedOutputMap;
    QMap<QString, PortValueMap> savedNodeOutputs;
    QMap<QString, PortValueMap> savedRunPortOutputs;
    RunObservation savedRunObservation;
    QMap<QString, DisplayFrame> savedLatestDisplayFrames;
    QMap<QString, DisplayMediaEntry> savedLatestDisplayMedia;
    RunSnapshot savedLatestRunSnapshot;
    {
        QMutexLocker lifecycleLocker(&m_lifecycleMutex);
        QReadLocker moduleLocker(&m_moduleLock);
        QMutexLocker observationLocker(&m_runObservationMutex);
        sameProjectMidStep = (m_loadedProject.data() == project && !m_stepCurrentModuleName.isEmpty());
        if (sameProjectMidStep) {
            savedStepModule = m_stepCurrentModuleName;
            savedStepPipelineData = m_stepPipelineData;
            savedRunId = m_runId;
            savedFrameId = m_frameId.load(std::memory_order_acquire);
            savedRunStartTime = m_runStartTime;
            savedRunAllSuccess = m_runAllSuccess;
            savedRunFirstError = m_runFirstError;
            savedInvalidated = m_invalidatedInStep;
            for (auto it = m_moduleMap.constBegin(); it != m_moduleMap.constEnd(); ++it) {
                savedExistingNames.insert(it.key());
            }
            savedControlEdges = m_controlEdges;
            savedDataEdges = m_connections;
            savedControlQueue = m_controlQueue;
            savedControlActivated = m_controlActivated;
            savedControlProcessed = m_controlProcessed;
            savedLoopIndices = m_loopIndices;
            savedActiveLoops = m_activeLoops;
            savedNodeOutputs = m_nodeOutputs;
            savedRunPortOutputs = m_runPortOutputs;
            savedRunObservation = m_runObservation;
            {
                QMutexLocker outputLocker(&m_outputMutex);
                savedOutputMap = m_outputMap;
            }
            {
                QMutexLocker lastLocker(&m_lastOutputMutex);
                savedModuleOutputs = m_moduleOutputs;
                savedLastOutput = m_lastOutput;
                savedLastOutputModuleName = m_lastOutputModuleName;
            }
            {
                QMutexLocker frameLocker(&m_displayFrameMutex);
                savedLatestDisplayFrames = m_latestDisplayFrames;
                savedLatestDisplayMedia = m_latestDisplayMedia;
                savedLatestRunSnapshot = m_latestRunSnapshot;
            }
        }
    }

    clearModulesLocked();
    for (int i = 0; i < modules.size(); ++i) {
        ModuleBase* module = modules[i];
        const ModuleInstance& instance = projectModules[i];
        addModuleLocked(module);
        if (!instance.enabled)
            m_disabledModules.insert(instance.id);
        if (instance.breakpoint) {
            QMutexLocker breakpointLocker(&m_breakpointMutex);
            m_breakpoints.insert(instance.id);
        }
    }

    if (!buildExecutionOrder(project, error)) {
        clearModulesLocked();
        releaseMaintenance();
        return false;
    }
    if (sameProjectMidStep) {
        QMutexLocker lifecycleLocker(&m_lifecycleMutex);
        QReadLocker moduleLocker(&m_moduleLock);
        QMutexLocker observationLocker(&m_runObservationMutex);
        m_runId = savedRunId;
        m_frameId.store(savedFrameId, std::memory_order_release);
        m_runStartTime = savedRunStartTime;
        m_runAllSuccess = savedRunAllSuccess;
        m_runFirstError = savedRunFirstError;
        m_runObservation = savedRunObservation;
        {
            QMutexLocker outputLocker(&m_outputMutex);
            for (auto it = savedOutputMap.constBegin(); it != savedOutputMap.constEnd(); ++it) {
                if (m_moduleMap.contains(it.key()) && !savedInvalidated.contains(it.key())) {
                    m_outputMap.insert(it.key(), it.value());
                }
            }
        }
        {
            QMutexLocker lastLocker(&m_lastOutputMutex);
            for (auto it = savedModuleOutputs.constBegin(); it != savedModuleOutputs.constEnd(); ++it) {
                if (m_moduleMap.contains(it.key()) && !savedInvalidated.contains(it.key())) {
                    m_moduleOutputs.insert(it.key(), it.value());
                }
            }
            if (!savedLastOutputModuleName.isEmpty() && m_moduleMap.contains(savedLastOutputModuleName) &&
                !savedInvalidated.contains(savedLastOutputModuleName)) {
                m_lastOutput = savedLastOutput;
                m_lastOutputModuleName = savedLastOutputModuleName;
            }
        }
        for (auto it = savedNodeOutputs.constBegin(); it != savedNodeOutputs.constEnd(); ++it) {
            if (m_moduleMap.contains(it.key()) && !savedInvalidated.contains(it.key())) {
                m_nodeOutputs.insert(it.key(), it.value());
            }
        }
        for (auto it = savedRunPortOutputs.constBegin(); it != savedRunPortOutputs.constEnd(); ++it) {
            if (m_moduleMap.contains(it.key()) && !savedInvalidated.contains(it.key())) {
                m_runPortOutputs.insert(it.key(), it.value());
            }
        }
        {
            QMutexLocker frameLocker(&m_displayFrameMutex);
            // 来源模块已删除或单步期间失效的帧不得回填（旧图不得配新叠加）；
            // m_latestDisplayFrames 的 key 是 viewportId，按帧内 moduleId 过滤。
            const auto frameSourceKeepable = [this, &savedInvalidated](const QString& srcId) {
                return srcId.isEmpty() || (m_moduleMap.contains(srcId) && !savedInvalidated.contains(srcId));
            };
            for (auto it = savedLatestDisplayFrames.constBegin(); it != savedLatestDisplayFrames.constEnd(); ++it) {
                if (frameSourceKeepable(it.value().moduleId))
                    m_latestDisplayFrames.insert(it.key(), it.value());
            }
            // 运行快照同理：移除已删除/失效模块的场景与测量记录，保留未失效节点的耗时与状态。
            RunSnapshot filteredSnapshot = savedLatestRunSnapshot;
            QList<SceneItem> keptScenes;
            keptScenes.reserve(savedLatestRunSnapshot.sceneItems.size());
            for (const SceneItem& item : savedLatestRunSnapshot.sceneItems) {
                if (frameSourceKeepable(item.moduleId))
                    keptScenes.append(item);
            }
            filteredSnapshot.sceneItems = keptScenes;
            QList<MeasurementItem> keptMeasurements;
            keptMeasurements.reserve(savedLatestRunSnapshot.measurements.size());
            for (const MeasurementItem& item : savedLatestRunSnapshot.measurements) {
                if (frameSourceKeepable(item.moduleId))
                    keptMeasurements.append(item);
            }
            filteredSnapshot.measurements = keptMeasurements;
            QMap<QString, CoordinateFrame> keptFrames;
            for (auto it = savedLatestRunSnapshot.frameTree.constBegin();
                 it != savedLatestRunSnapshot.frameTree.constEnd(); ++it) {
                if (frameSourceKeepable(it.key()))
                    keptFrames.insert(it.key(), it.value());
            }
            filteredSnapshot.frameTree = keptFrames;
            m_latestRunSnapshot = filteredSnapshot;
            for (auto it = savedLatestDisplayMedia.constBegin(); it != savedLatestDisplayMedia.constEnd(); ++it) {
                const QString ownerId = it.key().section(QStringLiteral("::"), 0, 0);
                if (m_moduleMap.contains(ownerId) && !savedInvalidated.contains(ownerId)) {
                    m_latestDisplayMedia.insert(it.key(), it.value());
                }
            }
        }
        for (const QString& invId : savedInvalidated) {
            if (m_moduleMap.contains(invId)) {
                m_invalidatedInStep.insert(invId);
            }
        }
        if (m_controlEdges.isEmpty()) {
            // 若在原单步游标之前插入了新节点或失效节点，只回退到最早受影响节点；
            // 否则（如在下游追加新节点）保持原单步游标不变，直接继续单步。
            QString resumedCursor;
            int resumedIdx = -1;
            for (int idx = 0; idx < m_executionOrder.size(); ++idx) {
                const QString& candidate = m_executionOrder.at(idx);
                if (candidate == savedStepModule || savedInvalidated.contains(candidate) ||
                    !savedExistingNames.contains(candidate)) {
                    resumedCursor = candidate;
                    resumedIdx = idx;
                    break;
                }
            }
            if (!resumedCursor.isEmpty()) {
                m_stepCurrentModuleName = resumedCursor;
                if (resumedCursor == savedStepModule) {
                    // 旧模块有任何一个从新执行顺序中消失（上游被删/改名）：保存的流水线数据
                    // 来源已不可信，从新直接上游的输出重取（无上游则置空）；否则照旧复用。
                    bool upstreamDeleted = false;
                    for (const QString& oldName : savedExistingNames) {
                        if (!m_executionOrder.contains(oldName)) {
                            upstreamDeleted = true;
                            break;
                        }
                    }
                    if (upstreamDeleted && resumedIdx > 0) {
                        QMutexLocker lastLocker(&m_lastOutputMutex);
                        m_stepPipelineData = m_moduleOutputs.value(m_executionOrder.at(resumedIdx - 1));
                    } else if (upstreamDeleted) {
                        m_stepPipelineData = ImageData();
                    } else {
                        m_stepPipelineData = savedStepPipelineData;
                    }
                } else if (resumedIdx > 0) {
                    QMutexLocker lastLocker(&m_lastOutputMutex);
                    m_stepPipelineData = m_moduleOutputs.value(m_executionOrder.at(resumedIdx - 1));
                } else {
                    // 流程最前端插入新节点（resumedIdx==0 且非原游标）：旧流水线数据失效，清空。
                    m_stepPipelineData = ImageData();
                }
            }
        } else {
            const auto sameConnList = [](const QList<ModuleConnection>& a, const QList<ModuleConnection>& b) {
                if (a.size() != b.size())
                    return false;
                for (int k = 0; k < a.size(); ++k) {
                    if (a[k].fromModuleId != b[k].fromModuleId || a[k].fromPort != b[k].fromPort ||
                        a[k].toModuleId != b[k].toModuleId || a[k].toPort != b[k].toPort ||
                        a[k].edgeType != b[k].edgeType) {
                        return false;
                    }
                }
                return true;
            };
            bool processedClean = true;
            for (const QString& procId : savedControlProcessed) {
                if (savedInvalidated.contains(procId)) {
                    processedClean = false;
                    break;
                }
            }
            // 数据边集合一致性：涉及已处理节点的新旧连接集合不一致（增/删/改）时，
            // 旧控制决策可能失效 → 走重算而非保留旧控制态。
            if (processedClean && !savedControlProcessed.isEmpty()) {
                const auto edgeKey = [](const ModuleConnection& c) {
                    return QString("%1\x1f%2\x1f%3\x1f%4\x1f%5")
                        .arg(c.fromModuleId, c.fromPort, c.toModuleId, c.toPort, c.edgeType);
                };
                const auto touchesProcessed = [&savedControlProcessed](const ModuleConnection& c) {
                    return savedControlProcessed.contains(c.fromModuleId) ||
                           savedControlProcessed.contains(c.toModuleId);
                };
                QSet<QString> oldKeys;
                for (const ModuleConnection& c : savedDataEdges) {
                    if (touchesProcessed(c))
                        oldKeys.insert(edgeKey(c));
                }
                QSet<QString> newKeys;
                for (const ModuleConnection& c : m_connections) {
                    if (touchesProcessed(c))
                        newKeys.insert(edgeKey(c));
                }
                if (oldKeys != newKeys)
                    processedClean = false;
            }
            if (processedClean && sameConnList(m_controlEdges, savedControlEdges) &&
                m_moduleMap.contains(savedStepModule)) {
                m_controlQueue = savedControlQueue;
                m_controlActivated = savedControlActivated;
                m_controlProcessed = savedControlProcessed;
                m_loopIndices = savedLoopIndices;
                m_activeLoops = savedActiveLoops;
                m_stepCurrentModuleName = savedStepModule;
                m_stepPipelineData = savedStepPipelineData;
            }
        }
    }
    {
        QMutexLocker observationLocker(&m_runObservationMutex);
        m_loadedProject = project;
        m_loadedProjectFingerprint = projectDigest(project);
    }
    releaseMaintenance();
    return true;
}

void RunEngine::recordModuleRuntime(const QString& moduleName, const ModuleRuntimeInfo& info) {
    QMutexLocker locker(&m_runtimeInfoMutex);
    m_moduleRuntimeInfo.insert(moduleName, info);
}

QMap<QString, RunEngine::ModuleRuntimeInfo> RunEngine::moduleRuntimeSnapshot() const {
    if (isBusy()) {
        qWarning() << "[RunEngine] moduleRuntimeSnapshot called while the engine is busy; returning empty snapshot";
        return QMap<QString, ModuleRuntimeInfo>();
    }
    QMutexLocker locker(&m_runtimeInfoMutex);
    return m_moduleRuntimeInfo;
}

#ifdef DEEPLUX_BUILD_TESTS
void RunEngine::setNodePortOutputsForTest(const QString& moduleName, const PortValueMap& outputs) {
    QMutexLocker locker(&m_lifecycleMutex);
    m_nodeOutputs[moduleName] = outputs;
}
#endif

PortValueMap RunEngine::nodePortOutputs(const QString& moduleName) const {
    if (isBusy()) {
        qWarning() << "[RunEngine] nodePortOutputs called while the engine is busy; returning empty map";
        return PortValueMap();
    }
    QMutexLocker locker(&m_lifecycleMutex);
    return m_nodeOutputs.value(moduleName);
}

qint64 RunEngine::lastFrameId() const {
    if (isBusy()) {
        qWarning() << "[RunEngine] lastFrameId called while the engine is busy; returning 0";
        return 0;
    }
    QMutexLocker locker(&m_lifecycleMutex);
    return m_frameId.load(std::memory_order_acquire);
}

// ---------------------------------------------------------------------------
// 后台执行（设计 §7.1/§7.3/§7.5）：执行线程显示帧快照与每视口最新帧槽位
// ---------------------------------------------------------------------------

void RunEngine::setDisplayCaptureEnabled(bool enabled) {
    m_displayCaptureEnabled.store(enabled, std::memory_order_release);
}

void RunEngine::setDisplayJobId(quint64 jobId) {
    m_displayJobId.store(jobId, std::memory_order_release);
    // 新 job：清空旧帧槽位，旧 job 的迟到通知不会再从槽位取到可渲染帧。
    clearLatestDisplayFrames();
}

void RunEngine::clearDisplayJobId() {
    m_displayJobId.store(0, std::memory_order_release);
}

DisplayFrame RunEngine::latestDisplayFrame(const QString& viewportId) const {
    QMutexLocker locker(&m_displayFrameMutex);
    return m_latestDisplayFrames.value(viewportId);
}

void RunEngine::clearLatestDisplayFrames() {
    QMutexLocker locker(&m_displayFrameMutex);
    m_latestDisplayFrames.clear();
    // 多视口绑定路由（Phase 1）：媒体表与帧槽位同生命周期——新 job/清帧即失效，
    // UI 不会再把旧轮媒体当作当前轮内容渲染。
    m_latestDisplayMedia.clear();
    m_latestRunSnapshot = RunSnapshot{};
}

QMap<QString, DisplayMediaEntry> RunEngine::latestDisplayMedia() const {
    QMutexLocker locker(&m_displayFrameMutex);
    return m_latestDisplayMedia;
}

QString RunEngine::displayMediaKey(const QString& moduleId, const QString& regionId) {
    if (moduleId.isEmpty()) {
        return QString();
    }
    return regionId.isEmpty() ? moduleId : moduleId + QStringLiteral("::") + regionId;
}

void RunEngine::storeDisplayMediaEntry(const QString& key, const DisplayMediaEntry& entry) {
    if (key.isEmpty()) {
        return;
    }
    QMutexLocker locker(&m_displayFrameMutex);
    m_latestDisplayMedia.insert(key, entry);
}

void RunEngine::recordDisplayMedia(const QString& moduleName, const ImageData& output, const PortValueMap& portOutputs,
                                   quint64 frameId, const QString& runId) {
    // 与显示帧同门控：窗口不可见/无显示消费者时不做任何媒体记录（零额外开销）。
    if (!m_displayCaptureEnabled.load(std::memory_order_acquire) || moduleName.isEmpty()) {
        return;
    }
    const quint64 jobId = m_displayJobId.load(std::memory_order_acquire);
    const auto stampAndStore = [this, &jobId, &runId, frameId](const QString& key, const ImageData& media) {
        if (key.isEmpty() || !media.isValid()) {
            return;
        }
        DisplayMediaEntry entry;
        entry.media = media; // 引用计数共享缓冲拷贝：模块输出后缓冲不再被原地修改
        entry.coordinateProvenance = media.coordinateProvenance();
        entry.jobId = jobId;
        entry.runId = runId;
        entry.frameId = frameId;
        storeDisplayMediaEntry(key, entry);
    };
    // 主输出：仅有有效图像时记录（纯点云/元数据模块由轮末快照的 moduleDataSnapshot 承载）。
    stampAndStore(displayMediaKey(moduleName), output);
    // 多区域模块（CropImage 等）的 region:* 端口输出：按 "moduleId::regionId" 分键记录。
    for (auto it = portOutputs.constBegin(); it != portOutputs.constEnd(); ++it) {
        if (!it.key().startsWith(QStringLiteral("region:"))) {
            continue;
        }
        const QString regionId = it.key().section(QLatin1Char(':'), 1);
        if (regionId.isEmpty()) {
            continue;
        }
        stampAndStore(displayMediaKey(moduleName, regionId), it.value().value<ImageData>());
    }
}

RunSnapshot RunEngine::latestRunSnapshot() const {
    QMutexLocker locker(&m_displayFrameMutex);
    return m_latestRunSnapshot;
}

RunSnapshot RunEngine::buildRunSnapshot(const QString& runId) const {
    struct ModuleDescriptor {
        QString instanceId;
        QString displayName;
        QString pluginId;
        QList<PortSpec> outputPorts;
    };

    QList<ModuleDescriptor> descriptors;
    QSet<QString> seenModules;
    {
        QReadLocker locker(&m_moduleLock);
        const auto appendModule = [&](ModuleBase* module) {
            if (!module) {
                return;
            }
            const QString id = runtimeModuleName(module);
            if (id.isEmpty() || seenModules.contains(id)) {
                return;
            }
            seenModules.insert(id);
            ModuleDescriptor desc;
            desc.instanceId = id;
            desc.displayName = module->name().isEmpty() ? id : module->name();
            desc.pluginId = module->moduleId();
            desc.outputPorts = module->outputPorts();
            descriptors.append(std::move(desc));
        };

        for (const QString& orderedId : m_executionOrder) {
            appendModule(m_moduleMap.value(orderedId, nullptr));
        }
        for (ModuleBase* module : m_modules) {
            appendModule(module);
        }
    }

    QMap<QString, ImageData> outputsCopy;
    {
        QMutexLocker locker(&m_lastOutputMutex);
        outputsCopy = m_moduleOutputs;
    }

    QList<RunSnapshotBuilder::ModuleSnapshotInput> inputs;
    inputs.reserve(descriptors.size() + outputsCopy.size());
    for (const ModuleDescriptor& desc : descriptors) {
        RunSnapshotBuilder::ModuleSnapshotInput item;
        item.instanceId = desc.instanceId;
        item.displayName = desc.displayName;
        item.pluginId = desc.pluginId;
        item.outputPorts = desc.outputPorts;
        if (!desc.pluginId.isEmpty()) {
            const PluginInfo info = PluginManager::instance().pluginInfo(desc.pluginId);
            item.uiResultsMeta = info.ui.value(QStringLiteral("results")).toObject();
        }
        if (outputsCopy.contains(desc.instanceId)) {
            const ImageData& out = outputsCopy.value(desc.instanceId);
            item.data = out.allData();
            item.provenance = out.coordinateProvenance();
            if (out.isValid()) {
                item.localSize = QSize(out.width(), out.height());
            }
        }
        inputs.append(std::move(item));
    }

    for (auto it = outputsCopy.constBegin(); it != outputsCopy.constEnd(); ++it) {
        if (seenModules.contains(it.key())) {
            continue;
        }
        RunSnapshotBuilder::ModuleSnapshotInput item;
        item.instanceId = it.key();
        item.displayName = it.key();
        item.data = it.value().allData();
        item.provenance = it.value().coordinateProvenance();
        if (it.value().isValid()) {
            item.localSize = QSize(it.value().width(), it.value().height());
        }
        inputs.append(std::move(item));
    }

    const quint64 jobId = m_displayJobId.load(std::memory_order_acquire);
    return RunSnapshotBuilder::build(m_flowId, jobId, runId, inputs);
}

QMap<QString, QVariantMap> RunEngine::displayModuleDataSnapshot() const {
    // 设计 §7.1：run 结束时一次性抓取各模块 allData() 的不可变副本（不含大图）。
    QMap<QString, QVariantMap> snapshot;
    QMutexLocker locker(&m_lastOutputMutex);
    for (auto it = m_moduleOutputs.constBegin(); it != m_moduleOutputs.constEnd(); ++it) {
        const QVariantMap data = it.value().allData();
        if (!data.isEmpty()) {
            snapshot.insert(it.key(), data);
        }
    }
    return snapshot;
}

void RunEngine::publishDisplayFrame(const QString& moduleId, const ImageData& image, quint64 frameId,
                                    const QString& runId, int delayMs, const QString& preferredViewport) {
    if (!m_displayCaptureEnabled.load(std::memory_order_acquire)) {
        return;
    }
    QImage frameImage = image.toQImage();
    if (frameImage.isNull()) {
        return;
    }
    // 设计 §7.1：在执行线程内分离共享缓冲，确保帧脱离 ImageData/cv::Mat。
    frameImage.detach();

    DisplayFrame frame;
    frame.flowId = m_flowId;
    frame.jobId = m_displayJobId.load(std::memory_order_acquire);
    frame.runId = runId; // T2.9：用调用线程快照，不再读 m_runId
    frame.frameId = frameId;
    frame.moduleId = moduleId;
    // 多视口路由（Phase 1）：展示型模块显式指定 preferredViewport() 时按其投递
    // （合并器已支持按 (flowId, viewportId) 分槽节流）；否则沿用 "main" 主显示流槽位。
    const QString targetViewport = preferredViewport.trimmed();
    frame.viewportId = targetViewport.isEmpty() ? QStringLiteral("main") : targetViewport;
    frame.image = frameImage;
    frame.delayMs = qMax(0, delayMs);
    frame.coordinateProvenance = image.coordinateProvenance();
    {
        QMutexLocker locker(&m_displayFrameMutex);
        m_latestDisplayFrames.insert(frame.viewportId, frame);
    }
    emit displayFrameReady(frame.viewportId, frame.jobId, frame.runId);
}

std::optional<DisplayFrame> RunEngine::snapshotFinalDisplayFrame(const QString& runId) const {
    if (!m_displayCaptureEnabled.load(std::memory_order_acquire)) {
        return std::nullopt;
    }

    DisplayFrame frame;
    frame.flowId = m_flowId;
    frame.jobId = m_displayJobId.load(std::memory_order_acquire);
    frame.runId = runId;
    frame.viewportId = QStringLiteral("main");
    frame.moduleDataSnapshot = displayModuleDataSnapshot();
    frame.runSnapshot = buildRunSnapshot(runId);
    {
        QMutexLocker locker(&m_displayFrameMutex);
        const auto it = m_latestDisplayFrames.constFind(frame.viewportId);
        if (it != m_latestDisplayFrames.constEnd() && it.value().runId == frame.runId &&
            it.value().jobId == frame.jobId) {
            // 沿用本轮最后一帧的图像与身份；只补充 run 级结果快照。
            frame.frameId = it.value().frameId;
            frame.moduleId = it.value().moduleId;
            frame.image = it.value().image;
            frame.delayMs = it.value().delayMs;
            frame.coordinateProvenance = it.value().coordinateProvenance;
        }
    }
    return frame;
}

void RunEngine::publishFinalDisplayFrame(std::optional<DisplayFrame> frame) {
#ifdef DEEPLUX_BUILD_TESTS
    invokeBeforeFinalDisplayFrameHookForTest();
#endif
    if (!frame || !m_displayCaptureEnabled.load(std::memory_order_acquire)) {
        return;
    }
    {
        QMutexLocker lifecycleLocker(&m_lifecycleMutex);
        if (m_runId != frame->runId || m_displayJobId.load(std::memory_order_acquire) != frame->jobId) {
            return;
        }
        QMutexLocker frameLocker(&m_displayFrameMutex);
        m_latestDisplayFrames.insert(frame->viewportId, *frame);
        m_latestRunSnapshot = frame->runSnapshot;
    }
    // 即使本轮没有 2D 图像，也发布带身份的快照帧：UI 据此只更新/清除叠加，不改变画面。
    emit displayFrameReady(frame->viewportId, frame->jobId, frame->runId);
}

QString RunEngine::getNextModule(const QString& currentModule, bool lastResult) {
    ModuleBase* current = getModule(currentModule);
    if (!current)
        return QString();

    ControlFlowType flowType = current->flowControlType();

    switch (flowType) {
    case ControlFlowType::Conditional:
        if (!lastResult) {
            const QString elseModule = findSiblingByFlowType(currentModule, ControlFlowType::ConditionalElse);
            if (!elseModule.isEmpty()) {
                return elseModule;
            }
            const QString endModule = findSiblingByFlowType(currentModule, ControlFlowType::ConditionalEnd);
            if (!endModule.isEmpty()) {
                return getNextSequentialModule(endModule);
            }
            const QString bodyModule = getNextSequentialModule(currentModule);
            return bodyModule.isEmpty() ? QString() : getNextSequentialModule(bodyModule);
        }
        break;

    case ControlFlowType::ConditionalElse:
        if (!lastResult) {
            const QString elseModule = findSiblingByFlowType(currentModule, ControlFlowType::ConditionalElse);
            if (!elseModule.isEmpty()) {
                return elseModule;
            }
            const QString endModule = findSiblingByFlowType(currentModule, ControlFlowType::ConditionalEnd);
            return endModule.isEmpty() ? QString() : getNextSequentialModule(endModule);
        }
        break;

    case ControlFlowType::ConditionalEnd:
        // 条件分支结束，返回父级流程
        if (m_nodeStack.isEmpty()) {
            return getNextSequentialModule(currentModule);
        }
        break;

    case ControlFlowType::Loop: {
        int loopCount = current->currentParams().value("loopCount").toInt(10);
        if (lastResult && m_loopIndices[currentModule] < loopCount) {
            return getNextSequentialModule(currentModule);
        }
        m_loopIndices.remove(currentModule);
        const QString endModule = findSiblingByFlowType(currentModule, ControlFlowType::LoopEnd);
        if (!endModule.isEmpty()) {
            return getNextSequentialModule(endModule);
        }
        const QString bodyModule = getNextSequentialModule(currentModule);
        return bodyModule.isEmpty() ? QString() : getNextSequentialModule(bodyModule);
    }

    case ControlFlowType::LoopEnd:
        // 循环结束，跳回对应的 Loop 入口
        return findPreviousByFlowType(currentModule, ControlFlowType::Loop);

    case ControlFlowType::StopLoop: {
        if (lastResult) {
            QString endModule = findSiblingByFlowType(currentModule, ControlFlowType::LoopEnd);
            const QString whileEnd = findSiblingByFlowType(currentModule, ControlFlowType::WhileEnd);
            const auto executionIndex = [this](const QString& name) {
                return m_executionOrder.isEmpty() ? getModuleIndex(name) : m_executionOrder.indexOf(name);
            };
            if (endModule.isEmpty() || (!whileEnd.isEmpty() && executionIndex(whileEnd) < executionIndex(endModule))) {
                endModule = whileEnd;
            }
            return endModule.isEmpty() ? QString() : getNextSequentialModule(endModule);
        }
        break;
    }

    case ControlFlowType::While: {
        int maxIter = current->currentParams().value("maxIterations").toInt(100);
        if (lastResult && m_loopIndices[currentModule] < maxIter) {
            return getNextSequentialModule(currentModule);
        }
        m_loopIndices.remove(currentModule);
        const QString endModule = findSiblingByFlowType(currentModule, ControlFlowType::WhileEnd);
        if (!endModule.isEmpty()) {
            return getNextSequentialModule(endModule);
        }
        const QString bodyModule = getNextSequentialModule(currentModule);
        return bodyModule.isEmpty() ? QString() : getNextSequentialModule(bodyModule);
    }

    case ControlFlowType::WhileEnd:
        // While 循环结束，跳回对应的 While 入口
        return findPreviousByFlowType(currentModule, ControlFlowType::While);

    case ControlFlowType::Sequential:
        for (auto it = m_loopIndices.constBegin(); it != m_loopIndices.constEnd(); ++it) {
            ModuleBase* loop = getModule(it.key());
            if (!loop || getNextSequentialModule(it.key()) != currentModule) {
                continue;
            }
            const ControlFlowType loopType = loop->flowControlType();
            const ControlFlowType endType =
                loopType == ControlFlowType::Loop ? ControlFlowType::LoopEnd : ControlFlowType::WhileEnd;
            if ((loopType == ControlFlowType::Loop || loopType == ControlFlowType::While) &&
                findSiblingByFlowType(it.key(), endType).isEmpty()) {
                return it.key();
            }
        }
        break;
    default:
        break;
    }

    return getNextSequentialModule(currentModule);
}

QString RunEngine::getNextSequentialModule(const QString& currentModule) {
    if (!m_executionOrder.isEmpty()) {
        int index = m_executionOrder.indexOf(currentModule);
        if (index >= 0 && index < m_executionOrder.size() - 1) {
            return m_executionOrder[index + 1];
        }
        return QString();
    }

    int index = getModuleIndex(currentModule);
    if (index >= 0 && index < m_modules.size() - 1) {
        return runtimeModuleName(m_modules[index + 1]);
    }
    return QString();
}

QString RunEngine::inferEdgeType(const ModuleConnection& connection, const QList<PortSpec>& sourceOutputs,
                                 const QList<PortSpec>& targetInputs) {
    const QString sourcePortId = connection.fromPort.isEmpty() ? QStringLiteral("image") : connection.fromPort;
    const QString targetPortId = connection.toPort.isEmpty() ? QStringLiteral("image") : connection.toPort;
    const PortSpec* output = findPort(sourceOutputs, sourcePortId);
    const PortSpec* input = findPort(targetInputs, targetPortId);
    const bool sourceIsControl = sourcePortId == QLatin1String("next") || (output && output->control);
    const bool targetIsControl = targetPortId == QLatin1String("control") || (input && input->control);
    return sourceIsControl || targetIsControl ? QStringLiteral("control") : QStringLiteral("data");
}

bool RunEngine::buildExecutionOrder(const Project* project, QString& error) {
    m_executionOrder.clear();
    m_controlEdges.clear();
    m_loopBackEdges.clear();
    m_reentrantModules.clear();
    m_loopRegions.clear();
    m_connections = project ? project->connections() : QList<ModuleConnection>{};
    const QList<ModuleConnection> flowConns = (project && project->flows().size() > 1)
                                                  ? project->connectionsInFlow(m_flowId)
                                                  : (project ? project->connections() : QList<ModuleConnection>{});
    if (!project || flowConns.isEmpty()) {
        return true;
    }

    QStringList moduleIds;
    QList<FlowGraphModule> catalogModules;
    QMap<QString, ModuleBase*> modulesById;
    for (ModuleBase* module : m_modules) {
        const QString id = runtimeModuleName(module);
        moduleIds.append(id);
        modulesById.insert(id, module);
        FlowGraphModule graphModule;
        graphModule.instanceId = id;
        graphModule.flowType = module->flowControlType();
        graphModule.inputPorts = module->inputPorts();
        graphModule.outputPorts = module->outputPorts();
        catalogModules.append(graphModule);
    }
    const FlowGraphCatalog catalog{catalogModules};

    QString normalizeError;
    m_connections = FlowGraphAnalyzer::normalizeConnections(catalog, flowConns, &normalizeError);
    if (!normalizeError.isEmpty()) {
        error = normalizeError;
        return false;
    }

    QMap<QString, int> inputCounts;
    QSet<QString> uniqueEdges;

    for (const ModuleConnection& conn : m_connections) {
        ModuleBase* source = modulesById.value(conn.fromModuleId);
        ModuleBase* target = modulesById.value(conn.toModuleId);
        if (!source || !target) {
            error = tr("Connection references an unavailable runtime module");
            return false;
        }

        const QList<PortSpec> sourcePorts = source->outputPorts();
        const QList<PortSpec> targetPorts = target->inputPorts();
        const PortSpec* output = findPort(sourcePorts, conn.fromPort);
        const PortSpec* input = findPort(targetPorts, conn.toPort);
        // 隐式控制端口：next（所有节点的隐式控制输出）和 control（隐式控制输入）
        const bool fromIsImplicitControl = (conn.fromPort == QLatin1String("next"));
        const bool toIsImplicitControl = (conn.toPort == QLatin1String("control"));
        const bool fromIsControl = FlowGraphAnalyzer::isControlPort(sourcePorts, true, conn.fromPort);
        const bool toIsControl = FlowGraphAnalyzer::isControlPort(targetPorts, false, conn.toPort);
        const QString edgeType =
            conn.edgeType.isEmpty() ? inferEdgeType(conn, sourcePorts, targetPorts) : conn.edgeType;

        if (edgeType == QLatin1String("data")) {
            // 数据边：两端必须是非控制端口
            if (fromIsControl) {
                error = tr("Data edge %1.%2 targets a control port").arg(conn.fromModuleId, conn.fromPort);
                return false;
            }
            if (toIsControl) {
                error = tr("Data edge targets control port %1.%2").arg(conn.toModuleId, conn.toPort);
                return false;
            }
        } else {
            // 控制边：源必须是控制输出，目标必须是控制输入
            if (!fromIsControl) {
                error = tr("Control edge source %1.%2 is not a control port").arg(conn.fromModuleId, conn.fromPort);
                return false;
            }
            if (!toIsControl) {
                error = tr("Control edge target %1.%2 is not a control port").arg(conn.toModuleId, conn.toPort);
                return false;
            }
        }

        // 端口存在性校验（隐式端口跳过）
        if (!fromIsImplicitControl && !sourcePorts.isEmpty() && !output) {
            error = tr("Node %1 has no output port %2").arg(conn.fromModuleId, conn.fromPort);
            return false;
        }
        if (!toIsImplicitControl && !targetPorts.isEmpty() && !input) {
            error = tr("Node %1 has no input port %2").arg(conn.toModuleId, conn.toPort);
            return false;
        }
        // 数据边类型兼容（控制边不做数据类型校验）
        if (edgeType == QLatin1String("data") && output && input && !portTypesCompatible(output->type, input->type)) {
            error = tr("Connection %1.%2 (%3) is incompatible with %4.%5 (%6)")
                        .arg(conn.fromModuleId, conn.fromPort, dataTypeName(output->type), conn.toModuleId, conn.toPort,
                             dataTypeName(input->type));
            return false;
        }

        const QString edgeKey = connectionKey(conn);
        if (uniqueEdges.contains(edgeKey)) {
            error = tr("Duplicate connection %1.%2 -> %3.%4")
                        .arg(conn.fromModuleId, conn.fromPort, conn.toModuleId, conn.toPort);
            return false;
        }
        uniqueEdges.insert(edgeKey);

        if (edgeType == QLatin1String("control")) {
            continue;
        }

        // 数据边：参与拓扑排序
        const QString inputKey = conn.toModuleId + QLatin1Char('\x1f') + conn.toPort;
        if (++inputCounts[inputKey] > 1 && input && !input->multiple) {
            error =
                tr("Input port %1.%2 does not accept multiple upstream connections").arg(conn.toModuleId, conn.toPort);
            return false;
        }
    }

    const FlowOrderPlan plan = FlowGraphAnalyzer::analyze(catalog, m_connections, moduleIds);
    if (!plan.valid) {
        error = plan.error;
        return false;
    }
    m_executionOrder = plan.dataOrder;
    m_controlEdges = plan.controlEdges;
    m_loopBackEdges = plan.loopBackEdges;
    m_reentrantModules = plan.reentrantModules;
    m_loopRegions = plan.loopRegions;
    return true;
}

#ifdef DEEPLUX_BUILD_TESTS
QStringList RunEngine::executionOrderForTest() const {
    return m_executionOrder;
}

QList<ModuleConnection> RunEngine::controlEdgesForTest() const {
    return m_controlEdges;
}

QVariantMap RunEngine::loopMetadataForTest() const {
    QStringList backEdges = m_loopBackEdges.values();
    backEdges.sort();
    QStringList reentrant = m_reentrantModules.values();
    reentrant.sort();
    QVariantMap regions;
    for (auto it = m_loopRegions.constBegin(); it != m_loopRegions.constEnd(); ++it) {
        QStringList members = it.value().values();
        members.sort();
        regions.insert(it.key(), members);
    }
    QVariantMap metadata;
    metadata.insert(QStringLiteral("loopBackEdges"), backEdges);
    metadata.insert(QStringLiteral("reentrantModules"), reentrant);
    metadata.insert(QStringLiteral("loopRegions"), regions);
    return metadata;
}

ImageData RunEngine::stepPipelineDataForTest() const {
    QMutexLocker locker(&m_lifecycleMutex);
    return m_stepPipelineData;
}

QString RunEngine::stepCurrentModuleNameForTest() const {
    QMutexLocker locker(&m_lifecycleMutex);
    return m_stepCurrentModuleName;
}

QSet<QString> RunEngine::invalidatedInStepForTest() const {
    QMutexLocker locker(&m_lifecycleMutex);
    return m_invalidatedInStep;
}
#endif

QString RunEngine::findSiblingByFlowType(const QString& currentModule, ControlFlowType targetType) {
    QStringList order = m_executionOrder;
    if (order.isEmpty()) {
        QReadLocker locker(&m_moduleLock);
        for (ModuleBase* module : m_modules) {
            order.append(runtimeModuleName(module));
        }
    }

    const int currentIndex = order.indexOf(currentModule);
    if (currentIndex < 0)
        return QString();

    ModuleBase* current = getModule(currentModule);
    if (!current)
        return QString();
    const ControlFlowType opener = current->flowControlType();
    const ControlFlowType matchingEnd = opener == ControlFlowType::Conditional ? ControlFlowType::ConditionalEnd
                                        : opener == ControlFlowType::Loop      ? ControlFlowType::LoopEnd
                                        : opener == ControlFlowType::While     ? ControlFlowType::WhileEnd
                                                                               : ControlFlowType::Sequential;
    int depth = 0;
    for (int i = currentIndex + 1; i < order.size(); ++i) {
        ModuleBase* candidate = getModule(order[i]);
        if (!candidate)
            continue;
        const ControlFlowType type = candidate->flowControlType();
        if (matchingEnd != ControlFlowType::Sequential && type == opener) {
            ++depth;
            continue;
        }
        if (matchingEnd != ControlFlowType::Sequential && type == matchingEnd) {
            if (depth == 0) {
                return type == targetType ? order[i] : QString();
            }
            --depth;
            continue;
        }
        if (depth == 0 && type == targetType) {
            return order[i];
        }
    }
    return QString();
}

QString RunEngine::findPreviousByFlowType(const QString& currentModule, ControlFlowType targetType) {
    QStringList order = m_executionOrder;
    if (order.isEmpty()) {
        QReadLocker locker(&m_moduleLock);
        for (ModuleBase* module : m_modules) {
            order.append(runtimeModuleName(module));
        }
    }

    const int currentIndex = order.indexOf(currentModule);
    if (currentIndex < 0)
        return QString();

    ModuleBase* current = getModule(currentModule);
    if (!current)
        return QString();
    const ControlFlowType closer = current->flowControlType();
    int depth = 0;
    for (int i = currentIndex - 1; i >= 0; --i) {
        ModuleBase* candidate = getModule(order[i]);
        if (!candidate)
            continue;
        const ControlFlowType type = candidate->flowControlType();
        if (type == closer) {
            ++depth;
        } else if (type == targetType) {
            if (depth == 0) {
                return order[i];
            }
            --depth;
        }
    }
    return QString();
}

void RunEngine::buildModuleTree() {
    clearModuleTree();
    m_rootNode = new ModuleTreeNode("Root");

    for (ModuleBase* module : m_modules) {
        QString name = runtimeModuleName(module);
        ModuleTreeNode* node = new ModuleTreeNode(name);
        m_moduleTreeNodes[name] = node;

        ControlFlowType flowType = module->flowControlType();

        // 流程入口类型：压栈
        if (flowType == ControlFlowType::Loop || flowType == ControlFlowType::While ||
            flowType == ControlFlowType::Conditional) {
            if (!m_nodeStack.isEmpty()) {
                node->parent = m_nodeStack.top();
                m_nodeStack.top()->children.append(node);
            } else {
                node->parent = m_rootNode;
                m_rootNode->children.append(node);
            }
            m_nodeStack.push(node);
        }
        // 流程出口类型：出栈
        else if (flowType == ControlFlowType::LoopEnd || flowType == ControlFlowType::WhileEnd ||
                 flowType == ControlFlowType::ConditionalEnd) {
            if (!m_nodeStack.isEmpty()) {
                m_nodeStack.pop();
            }
            if (!m_nodeStack.isEmpty()) {
                node->parent = m_nodeStack.top();
                m_nodeStack.top()->children.append(node);
            } else {
                node->parent = m_rootNode;
                m_rootNode->children.append(node);
            }
        } else {
            if (!m_nodeStack.isEmpty()) {
                node->parent = m_nodeStack.top();
                m_nodeStack.top()->children.append(node);
            } else {
                node->parent = m_rootNode;
                m_rootNode->children.append(node);
            }
        }
    }
}

void RunEngine::clearModuleTree() {
    qDeleteAll(m_moduleTreeNodes);
    m_moduleTreeNodes.clear();
    delete m_rootNode;
    m_rootNode = nullptr;
    m_nodeStack.clear();
    m_loopIndices.clear();
}

void RunEngine::setBreakpoint(const QString& moduleName, bool enabled) {
    QMutexLocker locker(&m_breakpointMutex);
    if (enabled) {
        m_breakpoints.insert(moduleName);
    } else {
        m_breakpoints.remove(moduleName);
    }
}

bool RunEngine::hasBreakpoint(const QString& moduleName) const {
    QMutexLocker locker(&m_breakpointMutex);
    return m_breakpoints.contains(moduleName);
}

void RunEngine::setModuleDisabled(const QString& moduleName, bool disabled) {
    QWriteLocker locker(&m_moduleLock);
    if (disabled) {
        m_disabledModules.insert(moduleName);
    } else {
        m_disabledModules.remove(moduleName);
    }
}

bool RunEngine::isModuleDisabled(const QString& moduleName) const {
    QReadLocker locker(&m_moduleLock);
    return m_disabledModules.contains(moduleName);
}

void RunEngine::updateStatistics(bool success, int elapsedMs) {
    QMutexLocker locker(&m_statsMutex);
    m_totalRuns++;
    m_lastElapsedMs = elapsedMs;

    if (success) {
        m_successRuns++;
    } else {
        m_failedRuns++;
    }
}

void RunEngine::reset() {
    {
        QMutexLocker locker(&m_statsMutex);
        m_totalRuns = 0;
        m_successRuns = 0;
        m_failedRuns = 0;
        m_lastElapsedMs = 0;
    }
    m_state.store(static_cast<int>(RunState::Idle), std::memory_order_release);
    clearOutputs();
    resetStepState();
}

} // namespace DeepLux

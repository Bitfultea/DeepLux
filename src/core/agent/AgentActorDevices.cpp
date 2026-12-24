#include "AgentActor.h"
#include "AgentController.h"
#include "AgentRunWaiter.h"
#include "AgentToolImage.h"
#include "AnnotationSessionExport.h"
#include "AnnotationSessionTransform.h"
#include "SamPredictor.h"
#include "ToolSchema.h"
#include "base/ModuleBase.h"
#include "common/Logger.h"
#include "common/UserManager.h"
#include "communication/CommunicationManager.h"
#include "device/CameraManager.h"
#include "device/CameraParameterWrite.h"
#include "display/DisplayData.h"
#include "engine/FlowExecutionService.h"
#include "engine/FlowGraphAnalyzer.h"
#include "engine/RunEngine.h"
#include "interface/ICamera.h"
#include "io/LabelMeImporter.h"
#include "io/PlyLoader.h"
#include "io/TiffLoader.h"
#include "manager/GlobalVarManager.h"
#include "manager/PluginManager.h"
#include "manager/ProjectManager.h"
#include "model/Annotation.h"
#include "model/AnnotationMaskOps.h"
#include "model/Project.h"
#include "platform/PathUtils.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaType>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QThread>
#include <QUndoCommand>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#elif defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#endif

#include "AgentActorInternal.h"

namespace DeepLux {

using namespace AgentActorDetail;

QJsonObject AgentActor::getFlowState(const QJsonObject& params) {
    Q_UNUSED(params);
    Project* proj = ProjectManager::instance().currentProject();
    if (!proj)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));

    PluginManager& pm = PluginManager::instance();

    // B4：按 Project 模块顺序构建 FlowGraphCatalog。缓存是本次调用内的局部对象：
    // 同一 moduleId 只 createModule 一次，函数返回时所有 IModule 实例连同缓存一起销毁。
    // 明确不复用 m_schemaCache——那是跨调用存活的成员缓存（schema 快照），语义不同，
    // 且插件热更后会返回陈旧数据。
    // Qt 5.15.3 的 QHash 要求 value 可拷贝（qhash.h:531/556/761/781），
    // std::unique_ptr 是 move-only，故用 std::map 承载等价的独占所有权与按 moduleId 缓存语义。
    std::map<QString, std::unique_ptr<IModule>> moduleCache;
    QSet<QString> failedModuleIds;

    const auto appendIssue = [](QJsonArray* target, const QString& code, const QString& instanceId,
                                const QString& moduleId, const QString& message) {
        QJsonObject issue;
        issue.insert(QStringLiteral("code"), code);
        issue.insert(QStringLiteral("instanceId"), instanceId);
        issue.insert(QStringLiteral("moduleId"), moduleId);
        issue.insert(QStringLiteral("message"), message);
        target->append(issue);
    };

    FlowGraphCatalog catalog;
    QStringList analyzableIds; // 保持 Project 规范顺序，只含可解析模块
    QJsonArray errors;
    QJsonArray warnings;

    for (const ModuleInstance& instance : proj->modules()) {
        IModule* module = nullptr;
        auto cached = moduleCache.find(instance.moduleId);
        if (cached != moduleCache.end()) {
            module = cached->second.get();
        } else if (!failedModuleIds.contains(instance.moduleId)) {
            std::unique_ptr<IModule> created(pm.createModule(instance.moduleId));
            if (created) {
                cached = moduleCache.emplace(instance.moduleId, std::move(created)).first;
                module = cached->second.get();
            } else {
                failedModuleIds.insert(instance.moduleId);
            }
        }

        if (!module) {
            // 降级路径：记结构化错误/告警并跳过该模块；不猜测控制类型、
            // 不塞进 catalog、不伪造 rank。
            const QString message = QStringLiteral("Cannot create module for plugin '%1'").arg(instance.moduleId);
            appendIssue(&errors, QStringLiteral("module_unresolved"), instance.id, instance.moduleId, message);
            appendIssue(&warnings, QStringLiteral("module_unresolved"), instance.id, instance.moduleId, message);
            continue;
        }

        module->setParams(instance.params);
        FlowGraphModule graphModule;
        graphModule.instanceId = instance.id;
        graphModule.flowType = module->flowControlType();
        graphModule.inputPorts = module->inputPorts();
        graphModule.outputPorts = module->outputPorts();
        catalog.modules.append(graphModule);
        analyzableIds.append(instance.id);
    }

    // 两端都可解析的连接才交给 normalizeConnections；涉及被跳过模块的边记 warning 后忽略，
    // 避免整图归一化失败导致所有模块的顺序字段缺失。
    QSet<QString> analyzableSet;
    for (const QString& id : analyzableIds)
        analyzableSet.insert(id);

    QList<ModuleConnection> analyzableConnections;
    for (const ModuleConnection& connection : proj->connections()) {
        if (!analyzableSet.contains(connection.fromModuleId) || !analyzableSet.contains(connection.toModuleId)) {
            const QString message = QStringLiteral("Connection %1 -> %2 references an unresolved module")
                                        .arg(connection.fromModuleId, connection.toModuleId);
            appendIssue(&warnings, QStringLiteral("connection_skipped"), connection.fromModuleId, QString(), message);
            continue;
        }
        analyzableConnections.append(connection);
    }

    QString normalizeError;
    const QList<ModuleConnection> normalized =
        FlowGraphAnalyzer::normalizeConnections(catalog, analyzableConnections, &normalizeError);
    FlowOrderPlan plan;
    if (!normalizeError.isEmpty()) {
        appendIssue(&errors, QStringLiteral("connection_normalization_failed"), QString(), QString(), normalizeError);
    } else {
        // moduleOrder 沿用 Project 规范顺序，仅剔除已跳过的不可解析模块：
        // 否则 analyze 会为控制类型未知的模块凭空计算 rank。
        plan = FlowGraphAnalyzer::analyze(catalog, normalized, analyzableIds);
        if (!plan.valid) {
            appendIssue(&errors, QStringLiteral("execution_plan_invalid"), QString(), QString(), plan.error);
        }
    }

    QHash<QString, int> rankById;
    QHash<QString, int> laneById;
    QHash<QString, int> displayIndexById;
    if (plan.valid) {
        for (const FlowOrderNode& node : plan.nodes) {
            rankById.insert(node.instanceId, node.rank);
            laneById.insert(node.instanceId, node.lane);
            displayIndexById.insert(node.instanceId, node.displayIndex);
        }
    }

    // 字段只增不改：保留既有键与值，只追加 executionRank/lane/displayIndex。
    // -1 是显式的「不可分析」哨兵，不是伪造的 rank。
    QJsonArray modules;
    const QList<ModuleInstance> instances = proj->modules();
    for (int index = 0; index < instances.size(); ++index) {
        const ModuleInstance& module = instances[index];
        const PluginInfo info = PluginManager::instance().pluginInfo(module.moduleId);
        QJsonObject value = module.toJson();
        value["order"] = index;
        const QList<PortSpec> resolvedOutputs = resolveModuleOutputPorts(module, info);
        value["ports"] =
            QJsonObject{{"inputs", portSpecsToJson(info.inputPorts)}, {"outputs", portSpecsToJson(resolvedOutputs)}};
        value["executionRank"] = rankById.value(module.id, -1);
        value["lane"] = laneById.value(module.id, -1);
        value["displayIndex"] = displayIndexById.value(module.id, -1);
        modules.append(value);
    }

    QJsonArray connections;
    for (const ModuleConnection& c : proj->connections()) {
        QJsonObject obj = c.toJson();
        obj["from"] = c.fromModuleId;
        obj["to"] = c.toModuleId;
        obj["fromPort"] = c.fromPort;
        obj["toPort"] = c.toPort;
        obj["edgeType"] = c.edgeType;
        if (!c.edgeType.isEmpty()) {
            obj["effectiveEdgeType"] = c.edgeType;
            obj["edgeTypeResolution"] = QStringLiteral("explicit");
        } else {
            const std::optional<ModuleInstance> source = proj->moduleById(c.fromModuleId);
            const std::optional<ModuleInstance> target = proj->moduleById(c.toModuleId);
            const PluginInfo sourceInfo =
                source ? PluginManager::instance().pluginInfo(source->moduleId) : PluginInfo{};
            const PluginInfo targetInfo =
                target ? PluginManager::instance().pluginInfo(target->moduleId) : PluginInfo{};
            if (source && target && sourceInfo.portsDeclared && targetInfo.portsDeclared) {
                const QList<PortSpec> sourceOutputs = resolveModuleOutputPorts(*source, sourceInfo);
                obj["effectiveEdgeType"] = RunEngine::inferEdgeType(c, sourceOutputs, targetInfo.inputPorts);
                obj["edgeTypeResolution"] = QStringLiteral("inferred");
            } else {
                obj["edgeTypeResolution"] = QStringLiteral("unavailable");
            }
        }
        connections.append(obj);
    }

    QJsonArray flows;
    QList<ProjectFlow> storedFlows = proj->flows();
    if (storedFlows.isEmpty()) {
        ProjectFlow main;
        main.id = QStringLiteral("main");
        main.name = QStringLiteral("主流程");
        for (const ModuleInstance& module : instances)
            main.nodeIds.append(module.id);
        storedFlows.append(main);
    }
    for (const ProjectFlow& flow : storedFlows) {
        QJsonArray nodeIds;
        for (const QString& nodeId : flow.nodeIds)
            nodeIds.append(nodeId);
        flows.append(QJsonObject{{QStringLiteral("id"), flow.id},
                                 {QStringLiteral("name"), flow.name},
                                 {QStringLiteral("nodeIds"), nodeIds}});
    }

    QJsonObject result{{"project", QJsonObject{{"id", proj->id()},
                                               {"name", proj->name()},
                                               {"filePath", proj->filePath()},
                                               {"isModified", proj->isModified()}}},
                       {"executionScope", QStringLiteral("project_modules")},
                       {"flowSwitchSupported", false},
                       {"activeFlowId", proj->activeFlowId()},
                       {"flows", flows},
                       {"modules", modules},
                       {"connections", connections}};
    if (!errors.isEmpty())
        result.insert(QStringLiteral("errors"), errors);
    if (!warnings.isEmpty())
        result.insert(QStringLiteral("warnings"), warnings);
    return result;
}

QJsonObject AgentActor::listFlows(const QJsonObject& params) {
    Q_UNUSED(params);
    Project* proj = ProjectManager::instance().currentProject();
    if (!proj)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));

    QList<ProjectFlow> storedFlows = proj->flows();
    if (storedFlows.isEmpty()) {
        ProjectFlow main;
        main.id = QStringLiteral("main");
        main.name = QStringLiteral("主流程");
        for (const ModuleInstance& module : proj->modules())
            main.nodeIds.append(module.id);
        storedFlows.append(main);
    }
    const QString activeId = proj->activeFlowId();
    QJsonArray flowsJson;
    for (const ProjectFlow& flow : storedFlows) {
        const int moduleCount = proj->modulesInFlow(flow.id).size();
        const int connectionCount = proj->connectionsInFlow(flow.id).size();
        flowsJson.append(QJsonObject{{QStringLiteral("id"), flow.id},
                                     {QStringLiteral("name"), flow.name},
                                     {QStringLiteral("active"), flow.id == activeId},
                                     {QStringLiteral("moduleCount"), moduleCount},
                                     {QStringLiteral("connectionCount"), connectionCount}});
    }
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("ok")},
                       {QStringLiteral("activeFlowId"), activeId},
                       {QStringLiteral("flows"), flowsJson},
                       {QStringLiteral("total"), flowsJson.size()}};
}

QJsonObject AgentActor::createFlow(const QJsonObject& params) {
    Project* proj = ProjectManager::instance().currentProject();
    if (!proj)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));

    const QString name = params.value(QStringLiteral("name")).toString().trimmed();
    if (name.isEmpty())
        return makeToolError("Flow name is required", QStringLiteral("INVALID_PARAM"));

    QString flowId = params.value(QStringLiteral("flowId")).toString().trimmed();
    if (flowId.isEmpty()) {
        QSet<QString> existingIds;
        for (const ProjectFlow& f : proj->flows())
            existingIds.insert(f.id);
        int idx = existingIds.size() + 1;
        do {
            flowId = QStringLiteral("flow_%1").arg(idx++);
        } while (existingIds.contains(flowId));
    }

    if (!proj->addFlow(flowId, name)) {
        return makeToolError(QStringLiteral("Could not create flow '%1' (duplicate or invalid id)").arg(flowId),
                             QStringLiteral("FLOW_CREATE_FAILED"));
    }
    const bool switchTo = params.value(QStringLiteral("switchTo")).toBool(true);
    if (switchTo)
        proj->setActiveFlowId(flowId);

    return QJsonObject{{QStringLiteral("status"), QStringLiteral("created")},
                       {QStringLiteral("flowId"), flowId},
                       {QStringLiteral("name"), name},
                       {QStringLiteral("activeFlowId"), proj->activeFlowId()}};
}

QJsonObject AgentActor::setActiveFlow(const QJsonObject& params) {
    Project* proj = ProjectManager::instance().currentProject();
    if (!proj)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));

    const QString flowId = params.value(QStringLiteral("flowId")).toString().trimmed();
    if (flowId.isEmpty())
        return makeToolError("flowId is required", QStringLiteral("MISSING_PARAM"));

    bool exists = false;
    QString flowName;
    for (const ProjectFlow& f : proj->flows()) {
        if (f.id == flowId) {
            exists = true;
            flowName = f.name;
            break;
        }
    }
    if (!exists && proj->flows().isEmpty() && flowId == QLatin1String("main")) {
        exists = true;
        flowName = QStringLiteral("主流程");
    }
    if (!exists) {
        return makeToolError(QStringLiteral("Flow not found: %1").arg(flowId), QStringLiteral("FLOW_NOT_FOUND"));
    }

    const QString previous = proj->activeFlowId();
    proj->setActiveFlowId(flowId);
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("ok")},
                       {QStringLiteral("activeFlowId"), proj->activeFlowId()},
                       {QStringLiteral("name"), flowName},
                       {QStringLiteral("changed"), previous != proj->activeFlowId()}};
}

QJsonObject AgentActor::findPluginsByPort(const QJsonObject& params) {
    const QString inputType = params.value(QStringLiteral("inputType")).toString().trimmed();
    const QString outputType = params.value(QStringLiteral("outputType")).toString().trimmed();
    const QString category = params.value(QStringLiteral("category")).toString().trimmed();
    const QString keyword = params.value(QStringLiteral("keyword")).toString().trimmed();
    const bool includeAny = params.value(QStringLiteral("includeAny")).toBool(true);

    auto matchesPortType = [includeAny](const QJsonArray& portsJson, const QString& expectedType) {
        if (expectedType.isEmpty())
            return true;
        for (const QJsonValue& val : portsJson) {
            const QString typeStr = val.toObject().value(QStringLiteral("type")).toString();
            if (typeStr.compare(expectedType, Qt::CaseInsensitive) == 0 ||
                (typeStr.compare(QLatin1String("Any"), Qt::CaseInsensitive) == 0 &&
                 (includeAny || expectedType.compare(QLatin1String("Any"), Qt::CaseInsensitive) == 0))) {
                return true;
            }
        }
        return false;
    };

    const QList<PluginInfo> infos = PluginManager::instance().moduleInfos();
    QJsonArray matched;
    for (const PluginInfo& info : infos) {
        if (!category.isEmpty() && !info.category.contains(category, Qt::CaseInsensitive))
            continue;
        if (!keyword.isEmpty() && !info.name.contains(keyword, Qt::CaseInsensitive) &&
            !info.description.contains(keyword, Qt::CaseInsensitive) &&
            !info.id.contains(keyword, Qt::CaseInsensitive)) {
            continue;
        }
        const QJsonArray inputsJson = portSpecsToJson(info.inputPorts);
        const QJsonArray outputsJson = portSpecsToJson(info.outputPorts);
        if (!matchesPortType(inputsJson, inputType) || !matchesPortType(outputsJson, outputType))
            continue;
        matched.append(QJsonObject{{QStringLiteral("id"), info.id},
                                   {QStringLiteral("name"), info.name},
                                   {QStringLiteral("category"), info.category},
                                   {QStringLiteral("loaded"), info.loaded},
                                   {QStringLiteral("description"), info.description.left(240)},
                                   {QStringLiteral("inputs"), inputsJson},
                                   {QStringLiteral("outputs"), outputsJson}});
    }
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("ok")},
                       {QStringLiteral("total"), matched.size()},
                       {QStringLiteral("plugins"), matched}};
}

QJsonObject AgentActor::getAvailablePlugins(const QJsonObject& params) {
    Q_UNUSED(params);
    PluginManager& manager = PluginManager::instance();
    const QList<PluginInfo> moduleInfos = manager.moduleInfos();
    const QList<PluginInfo> cameraInfos = manager.cameraInfos();
    const bool managerThread = QThread::currentThread() == manager.thread();
    const bool engineBusy = RunEngine::instance().isBusy();
    QSet<QString> moduleNames;
    QSet<QString> cameraNames;
    for (const PluginInfo& info : moduleInfos)
        moduleNames.insert(info.name);
    for (const PluginInfo& info : cameraInfos)
        cameraNames.insert(info.name);

    auto withLifecycleActions = [&manager, managerThread, engineBusy, &moduleNames,
                                 &cameraNames](QJsonObject item, const PluginInfo& info, bool cameraPlugin) {
        QJsonArray executableActions;
        QJsonArray blockedActions;
        auto block = [&blockedActions](const QString& action, const QString& reason) {
            blockedActions.append(
                QJsonObject{{QStringLiteral("action"), action}, {QStringLiteral("reasonCode"), reason}});
        };
        const bool ambiguous = moduleNames.contains(info.name) && cameraNames.contains(info.name);
        if (ambiguous) {
            block(QStringLiteral("load"), QStringLiteral("PLUGIN_NAME_AMBIGUOUS"));
            block(QStringLiteral("unload"), QStringLiteral("PLUGIN_NAME_AMBIGUOUS"));
        } else if (cameraPlugin) {
            block(QStringLiteral("load"), QStringLiteral("PLUGIN_LIFECYCLE_UNSUPPORTED"));
            block(QStringLiteral("unload"), QStringLiteral("PLUGIN_LIFECYCLE_UNSUPPORTED"));
        } else {
            const bool loaded = item.value(QStringLiteral("loaded")).toBool();
            if (loaded) {
                block(QStringLiteral("load"), QStringLiteral("PLUGIN_ALREADY_LOADED"));
                QString unloadBlock = manager.unloadBlockReasonForPlugin(info.name);
                if (unloadBlock.isEmpty() && !managerThread)
                    unloadBlock = QStringLiteral("PLUGIN_THREAD_AFFINITY");
                if (unloadBlock.isEmpty() && engineBusy)
                    unloadBlock = QStringLiteral("ENGINE_BUSY");
                if (unloadBlock.isEmpty())
                    executableActions.append(QStringLiteral("unload"));
                else
                    block(QStringLiteral("unload"), unloadBlock);
            } else {
                block(QStringLiteral("unload"), QStringLiteral("PLUGIN_NOT_LOADED"));
                QString loadBlock;
                if (!managerThread)
                    loadBlock = QStringLiteral("PLUGIN_THREAD_AFFINITY");
                else if (engineBusy)
                    loadBlock = QStringLiteral("ENGINE_BUSY");
                else if (!item.value(QStringLiteral("installed")).toBool())
                    loadBlock = QStringLiteral("PLUGIN_BINARY_MISSING");
                if (loadBlock.isEmpty())
                    executableActions.append(QStringLiteral("load"));
                else
                    block(QStringLiteral("load"), loadBlock);
            }
        }
        item.insert(QStringLiteral("executableActions"), executableActions);
        item.insert(QStringLiteral("blockedActions"), blockedActions);
        return item;
    };

    QJsonArray plugins;
    QJsonArray items;
    for (const PluginInfo& info : moduleInfos) {
        plugins.append(info.name);
        items.append(withLifecycleActions(PluginManager::availabilityItem(info, manager.isPluginLoaded(info.name)),
                                          info, false));
    }
    QJsonArray cameras;
    for (const PluginInfo& info : cameraInfos) {
        cameras.append(
            withLifecycleActions(PluginManager::cameraAvailabilityItem(info, manager.isPluginLoaded(info.name),
                                                                       PluginManager::currentPlatformName()),
                                 info, true));
    }
    return QJsonObject{{"plugins", plugins}, {"items", items}, {"cameras", cameras}};
}

QJsonObject AgentActor::listCameras(const QJsonObject& params) {
    Q_UNUSED(params);
    auto cameraStateName = [](CameraState state) {
        switch (state) {
        case CameraState::Disconnected:
            return QStringLiteral("disconnected");
        case CameraState::Connecting:
            return QStringLiteral("connecting");
        case CameraState::Connected:
            return QStringLiteral("connected");
        case CameraState::Grabbing:
            return QStringLiteral("grabbing");
        case CameraState::Error:
            return QStringLiteral("error");
        }
        return QStringLiteral("unknown");
    };

    QJsonArray cameras;
    for (const CameraStatus& camera : CameraManager::instance().knownCameras()) {
        cameras.append(
            QJsonObject{{"deviceId", camera.deviceId},
                        {"name", camera.name},
                        {"state", cameraStateName(camera.state)},
                        {"lastGrabTime",
                         camera.lastGrabTime.isValid() ? camera.lastGrabTime.toString(Qt::ISODateWithMs) : QString()},
                        {"lastError", camera.lastError}});
    }

    return QJsonObject{
        {"discoveryPerformed", false}, {"source", QStringLiteral("CameraManager.knownCameras")}, {"cameras", cameras}};
}

QJsonObject AgentActor::listCommunications(const QJsonObject& params) {
    Q_UNUSED(params);
    CommunicationManager& manager = CommunicationManager::instance();
    if (QThread::currentThread() != manager.thread())
        return makeToolError(QStringLiteral("Communication status must be queried on the manager thread"),
                             QStringLiteral("COMMUNICATION_THREAD_AFFINITY"));

    auto typeName = [](CommunicationType type) {
        switch (type) {
        case CommunicationType::TCP_Server:
            return QStringLiteral("tcp_server");
        case CommunicationType::TCP_Client:
            return QStringLiteral("tcp_client");
        case CommunicationType::SerialPort:
            return QStringLiteral("serial_port");
        case CommunicationType::PLC:
            return QStringLiteral("plc");
        }
        return QStringLiteral("unknown");
    };
    auto stateName = [](CommunicationState state) {
        switch (state) {
        case CommunicationState::Disconnected:
            return QStringLiteral("disconnected");
        case CommunicationState::Connecting:
            return QStringLiteral("connecting");
        case CommunicationState::Connected:
            return QStringLiteral("connected");
        case CommunicationState::Listening:
            return QStringLiteral("listening");
        case CommunicationState::Error:
            return QStringLiteral("error");
        }
        return QStringLiteral("unknown");
    };

    QJsonArray communications;
    for (const CommunicationConfig& config : manager.configs()) {
        communications.append(QJsonObject{{QStringLiteral("id"), config.id},
                                          {QStringLiteral("name"), config.name},
                                          {QStringLiteral("type"), typeName(config.type)},
                                          {QStringLiteral("state"), stateName(manager.state(config.id))}});
    }
    return QJsonObject{{QStringLiteral("source"), QStringLiteral("CommunicationManager.configs")},
                       {QStringLiteral("communications"), communications}};
}

QJsonObject AgentActor::getCameraDiscoveryTargets(const QJsonObject& params) {
    Q_UNUSED(params);
    CameraManager& manager = CameraManager::instance();
    if (QThread::currentThread() != manager.thread())
        return makeToolError(QStringLiteral("Camera discovery targets must be read on the CameraManager thread"),
                             QStringLiteral("CAMERA_THREAD_AFFINITY"));
    return manager.cameraDiscoveryTargets();
}

QJsonObject AgentActor::discoverCameras(const QJsonObject& params) {
    bool generationOk = false;
    const quint64 generation =
        params.value(QStringLiteral("registryGeneration")).toString().toULongLong(&generationOk, 10);
    if (!generationOk)
        return makeToolError(QStringLiteral("registryGeneration is invalid"), QStringLiteral("INVALID_PARAM"));
    QStringList pluginIds;
    for (const QJsonValue& value : params.value(QStringLiteral("pluginIds")).toArray())
        pluginIds.append(value.toString());
    QStringList unsupportedPluginIds;
    for (const QJsonValue& value : params.value(QStringLiteral("unsupportedPluginIds")).toArray())
        unsupportedPluginIds.append(value.toString());

    CameraManager& manager = CameraManager::instance();
    if (QThread::currentThread() != manager.thread())
        return makeToolError(QStringLiteral("Camera discovery must start on the CameraManager thread"),
                             QStringLiteral("CAMERA_THREAD_AFFINITY"));
    quint64 requestId = 0;
    QString error;
    if (!manager.requestCameraDiscoveryBatchAsync(generation, pluginIds, unsupportedPluginIds, &requestId, &error)) {
        const QString message = error == QLatin1String("ENGINE_BUSY")
                                    ? QStringLiteral("Cannot start camera discovery while the flow engine is busy")
                                    : QStringLiteral("Camera discovery batch was not accepted");
        return makeToolError(message, error.isEmpty() ? QStringLiteral("CAMERA_DISCOVERY_START_FAILED") : error,
                             error == QLatin1String("ENGINE_BUSY") || error == QLatin1String("CAMERA_DISCOVERY_BUSY"));
    }
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("pending")},
                       {QStringLiteral("operation"), QStringLiteral("discover_cameras")},
                       {QStringLiteral("requestId"), QString::number(requestId)}};
}

QJsonObject AgentActor::getCameraDiscoveryOperation(const QJsonObject& params) {
    const QString text = params.value(QStringLiteral("requestId")).toString();
    bool requestIdOk = false;
    const quint64 requestId = text.toULongLong(&requestIdOk, 10);
    if (!QRegularExpression(QStringLiteral("^[1-9][0-9]*$")).match(text).hasMatch() || !requestIdOk ||
        QString::number(requestId) != text)
        return makeToolError(QStringLiteral("requestId must be a canonical nonzero decimal string"),
                             QStringLiteral("INVALID_PARAM"));

    CameraManager& manager = CameraManager::instance();
    if (QThread::currentThread() != manager.thread())
        return makeToolError(QStringLiteral("Camera discovery results must be read on the CameraManager thread"),
                             QStringLiteral("CAMERA_THREAD_AFFINITY"));
    QJsonObject result;
    if (!manager.getCameraDiscoveryOperationResult(requestId, &result))
        return makeToolError(QStringLiteral("Camera discovery operation was not found or its result has expired"),
                             QStringLiteral("CAMERA_DISCOVERY_RESULT_NOT_FOUND"));
    return result;
}

QJsonObject AgentActor::getCameraDetails(const QJsonObject& params) {
    const QString deviceId = params.value(QStringLiteral("deviceId")).toString().trimmed();
    if (deviceId.isEmpty())
        return makeToolError(QStringLiteral("deviceId is required"), QStringLiteral("INVALID_PARAM"));

    CameraManager& manager = CameraManager::instance();
    if (QThread::currentThread() != manager.thread())
        return makeToolError(QStringLiteral("Camera details must be queried on the CameraManager thread"),
                             QStringLiteral("CAMERA_THREAD_AFFINITY"));

    CameraLease lease = manager.acquireCamera(deviceId);
    if (!lease) {
        const QList<CameraStatus> known = manager.knownCameras();
        const auto status = std::find_if(known.cbegin(), known.cend(),
                                         [&deviceId](const CameraStatus& value) { return value.deviceId == deviceId; });
        if (status == known.cend())
            return makeToolError(QStringLiteral("Camera was not discovered"), QStringLiteral("CAMERA_NOT_FOUND"));
        if (manager.hasPendingCameraOperation(deviceId))
            return makeToolError(QStringLiteral("A camera operation is already pending for this device"),
                                 QStringLiteral("CAMERA_OPERATION_BUSY"), true);
        if (manager.supportsAsyncOperations(deviceId) &&
            (status->state == CameraState::Connected || status->state == CameraState::Grabbing)) {
            quint64 requestId = 0;
            QString error;
            if (!manager.requestCameraDetailsAsync(deviceId, &requestId, &error))
                return makeToolError(QStringLiteral("Failed to query camera details"), error);
            return QJsonObject{{QStringLiteral("status"), QStringLiteral("pending")},
                               {QStringLiteral("deviceId"), deviceId},
                               {QStringLiteral("requestId"), QString::number(requestId)}};
        }
        return makeToolError(QStringLiteral("Camera is not connected"), QStringLiteral("CAMERA_NOT_CONNECTED"));
    }

    ICamera* camera = lease.get();
    if (QThread::currentThread() != camera->thread())
        return makeToolError(QStringLiteral("Camera details must be queried on the camera object's thread"),
                             QStringLiteral("CAMERA_THREAD_AFFINITY"));
    if (!camera->isConnected())
        return makeToolError(QStringLiteral("Camera is not connected"), QStringLiteral("CAMERA_NOT_CONNECTED"));

    const CameraCapabilities capabilities = camera->capabilities();
    auto triggerModeName = [](TriggerMode mode) {
        switch (mode) {
        case TriggerMode::Software:
            return QStringLiteral("software");
        case TriggerMode::Hardware:
            return QStringLiteral("hardware");
        case TriggerMode::Continuous:
            return QStringLiteral("continuous");
        }
        return QStringLiteral("unknown");
    };
    const QRect roi = camera->roi();

    QJsonObject details{
        {"deviceId", camera->deviceId()},
        {"name", camera->name()},
        {"serialNumber", camera->serialNumber()},
        {"manufacturer", camera->manufacturer()},
        {"capabilities", QJsonObject{{"softwareTrigger", capabilities.softwareTrigger},
                                     {"hardwareTrigger", capabilities.hardwareTrigger},
                                     {"continuousMode", capabilities.continuousMode},
                                     {"exposureControl", capabilities.exposureControl},
                                     {"gainControl", capabilities.gainControl},
                                     {"frameRateControl", capabilities.frameRateControl},
                                     {"roiControl", capabilities.roiControl},
                                     {"pixelFormatControl", capabilities.pixelFormatControl},
                                     {"whiteBalance", capabilities.whiteBalance},
                                     {"depthData", capabilities.depthData},
                                     {"supportedOnWindows", capabilities.supportedOnWindows},
                                     {"supportedOnLinux", capabilities.supportedOnLinux}}},
        {"parameters",
         QJsonObject{
             {"triggerMode", triggerModeName(camera->triggerMode())},
             {"exposureTime", camera->exposureTime()},
             {"gain", camera->gain()},
             {"frameRate", camera->frameRate()},
             {"roi", QJsonObject{{"x", roi.x()}, {"y", roi.y()}, {"width", roi.width()}, {"height", roi.height()}}},
             {"imageWidth", camera->imageWidth()},
             {"imageHeight", camera->imageHeight()}}}};
    details.insert(QStringLiteral("cameraSessionGeneration"),
                   QString::number(manager.cameraParameterBindingVersion(deviceId)));
    return details;
}

QJsonObject AgentActor::setCameraParameter(const QJsonObject& params) {
    static const QSet<QString> allowedKeys{QStringLiteral("deviceId"), QStringLiteral("cameraSessionGeneration"),
                                           QStringLiteral("serialNumber"), QStringLiteral("parameter"),
                                           QStringLiteral("value")};
    for (auto it = params.constBegin(); it != params.constEnd(); ++it) {
        if (!allowedKeys.contains(it.key()))
            return makeToolError(QStringLiteral("Unexpected parameter field: %1").arg(it.key()),
                                 QStringLiteral("INVALID_PARAM"));
    }
    const QString deviceId = params.value(QStringLiteral("deviceId")).toString();
    const QString serialNumber = params.value(QStringLiteral("serialNumber")).toString();
    const QString parameter = params.value(QStringLiteral("parameter")).toString();
    const QJsonValue value = params.value(QStringLiteral("value"));
    const QString generationText = params.value(QStringLiteral("cameraSessionGeneration")).toString();
    static const QRegularExpression canonicalGeneration(QStringLiteral("^(0|[1-9][0-9]*)$"));
    bool generationOk = false;
    const quint64 expectedGeneration = generationText.toULongLong(&generationOk, 10);
    if (deviceId.isEmpty() || deviceId != deviceId.trimmed() || !canonicalGeneration.match(generationText).hasMatch() ||
        !generationOk || QString::number(expectedGeneration) != generationText)
        return makeToolError(QStringLiteral("Camera identity and canonical binding generation are required"),
                             QStringLiteral("INVALID_PARAM"));

    CameraManager& manager = CameraManager::instance();
    if (QThread::currentThread() != manager.thread())
        return makeToolError(QStringLiteral("Camera parameter changes must run on the CameraManager thread"),
                             QStringLiteral("CAMERA_THREAD_AFFINITY"));
    if (RunEngine::instance().isBusy())
        return makeToolError(QStringLiteral("Cannot change camera parameters while the flow engine is busy"),
                             QStringLiteral("ENGINE_BUSY"), true);
    const QList<CameraStatus> known = manager.knownCameras();
    const bool discovered = std::any_of(
        known.cbegin(), known.cend(), [&deviceId](const CameraStatus& status) { return status.deviceId == deviceId; });
    if (!discovered)
        return makeToolError(QStringLiteral("Camera was not discovered"), QStringLiteral("CAMERA_NOT_FOUND"));
    if (manager.hasPendingCameraOperation(deviceId))
        return makeToolError(QStringLiteral("A camera operation is already pending for this device"),
                             QStringLiteral("CAMERA_OPERATION_BUSY"), true);
    if (manager.cameraParameterBindingVersion(deviceId) != expectedGeneration)
        return makeToolError(QStringLiteral("Camera details changed after this write was prepared"),
                             QStringLiteral("CAMERA_TARGET_CHANGED"));

    if (manager.supportsAsyncOperations(deviceId) && !manager.getCamera(deviceId)) {
        quint64 requestId = 0;
        QString error;
        if (!manager.requestCameraParameterWriteAsync(deviceId, expectedGeneration, serialNumber, parameter, value,
                                                      &requestId, &error))
            return makeToolError(QStringLiteral("Failed to start camera parameter write"), error);
        return QJsonObject{{QStringLiteral("status"), QStringLiteral("pending")},
                           {QStringLiteral("deviceId"), deviceId},
                           {QStringLiteral("operation"), QStringLiteral("set_parameter")},
                           {QStringLiteral("requestId"), QString::number(requestId)}};
    }

    CameraLease lease = manager.acquireCamera(deviceId);
    if (!lease)
        return makeToolError(QStringLiteral("Camera is not connected"), QStringLiteral("CAMERA_NOT_CONNECTED"));
    ICamera* camera = lease.get();
    if (QThread::currentThread() != camera->thread())
        return makeToolError(QStringLiteral("Camera parameter changes must run on the camera object's thread"),
                             QStringLiteral("CAMERA_THREAD_AFFINITY"));
    if (camera->deviceId() != deviceId || camera->serialNumber() != serialNumber ||
        manager.cameraParameterBindingVersion(deviceId) != expectedGeneration)
        return makeToolError(QStringLiteral("Camera target changed after confirmation"),
                             QStringLiteral("CAMERA_TARGET_CHANGED"));

    const CameraParameterWriteResult write =
        manager.writeCameraParameterIfCurrent(deviceId, expectedGeneration, camera, serialNumber, parameter, value);
    QJsonObject result{{QStringLiteral("deviceId"), deviceId},
                       {QStringLiteral("parameter"), parameter},
                       {QStringLiteral("requested"), value},
                       {QStringLiteral("sideEffectStatus"), write.sideEffectStatus},
                       {QStringLiteral("retryable"), false}};
    if (!write.before.isUndefined())
        result.insert(QStringLiteral("before"), write.before);
    if (!write.actual.isUndefined())
        result.insert(QStringLiteral("actual"), write.actual);
    const quint64 resultGeneration = manager.cameraParameterBindingVersion(deviceId);
    result.insert(QStringLiteral("cameraSessionGeneration"), QString::number(resultGeneration));
    if (write.status != QLatin1String("success")) {
        result.insert(QStringLiteral("error"), write.errorCode);
        result.insert(QStringLiteral("errorCode"), write.errorCode);
        return result;
    }
    result.insert(QStringLiteral("status"), QStringLiteral("success"));
    return result;
}

QJsonObject AgentActor::getCameraOperation(const QJsonObject& params) {
    const QString text = params.value(QStringLiteral("requestId")).toString();
    static const QRegularExpression decimal(QStringLiteral("^[0-9]+$"));
    if (!decimal.match(text).hasMatch())
        return makeToolError(QStringLiteral("requestId must be a canonical unsigned decimal string"),
                             QStringLiteral("INVALID_PARAM"));
    bool ok = false;
    const qulonglong parsed = text.toULongLong(&ok, 10);
    if (!ok || parsed == 0 || QString::number(parsed) != text)
        return makeToolError(QStringLiteral("requestId must be a canonical nonzero decimal string"),
                             QStringLiteral("INVALID_PARAM"));

    CameraManager& manager = CameraManager::instance();
    if (QThread::currentThread() != manager.thread())
        return makeToolError(QStringLiteral("Camera operation results must be queried on the CameraManager thread"),
                             QStringLiteral("CAMERA_THREAD_AFFINITY"));
    QJsonObject result;
    if (!manager.getCameraOperationResult(static_cast<quint64>(parsed), &result))
        return makeToolError(QStringLiteral("Camera operation was not found or its result has expired"),
                             QStringLiteral("CAMERA_OPERATION_NOT_FOUND"));
    if (result.value(QStringLiteral("operation")).toString() == QLatin1String("disconnect"))
        result.insert(QStringLiteral("hardwareDisconnectConfirmed"),
                      result.value(QStringLiteral("status")).toString() == QLatin1String("success"));
    return result;
}

namespace {
QString pluginLifecycleTargetError(const PluginManager& manager, const QString& name) {
    const QList<PluginInfo> moduleInfos = manager.moduleInfos();
    const bool moduleFound = std::any_of(moduleInfos.cbegin(), moduleInfos.cend(),
                                         [&name](const PluginInfo& info) { return info.name == name; });
    const QList<PluginInfo> cameraInfos = manager.cameraInfos();
    const bool cameraFound = std::any_of(cameraInfos.cbegin(), cameraInfos.cend(),
                                         [&name](const PluginInfo& info) { return info.name == name; });
    if (moduleFound && cameraFound)
        return QStringLiteral("PLUGIN_NAME_AMBIGUOUS");
    if (cameraFound)
        return QStringLiteral("PLUGIN_LIFECYCLE_UNSUPPORTED");
    return moduleFound ? QString() : QStringLiteral("PLUGIN_NOT_FOUND");
}
} // namespace

QJsonObject AgentActor::loadModulePlugin(const QJsonObject& params) {
    const QString name = params.value(QStringLiteral("plugin")).toString();
    if (name != name.trimmed())
        return makeToolError(QStringLiteral("plugin name must not contain leading or trailing whitespace"),
                             QStringLiteral("INVALID_PARAM"));
    PluginManager& manager = PluginManager::instance();
    if (QThread::currentThread() != manager.thread())
        return makeToolError(QStringLiteral("Plugin lifecycle operations must run on the PluginManager thread"),
                             QStringLiteral("PLUGIN_THREAD_AFFINITY"));
    if (RunEngine::instance().isBusy())
        return makeToolError(QStringLiteral("Cannot load a plugin while the flow engine is busy"),
                             QStringLiteral("ENGINE_BUSY"), true);

    const QString targetError = pluginLifecycleTargetError(manager, name);
    if (!targetError.isEmpty())
        return makeToolError(QStringLiteral("Plugin target is not a unique scanned module: %1").arg(name), targetError);
    if (manager.isPluginLoaded(name))
        return QJsonObject{{"status", QStringLiteral("already_loaded")}, {"plugin", name}};

    QString loadError;
    const QMetaObject::Connection failureConnection = connect(
        &manager, &PluginManager::pluginLoadFailed, &manager,
        [&name, &loadError](const QString& failedName, const QString& reason) {
            if (failedName == name)
                loadError = reason;
        },
        Qt::DirectConnection);
    const bool loaded = manager.loadPlugin(name);
    QObject::disconnect(failureConnection);
    if (!loaded) {
        QJsonObject details;
        if (!loadError.isEmpty())
            details.insert(QStringLiteral("reason"), loadError);
        return makeToolError(QStringLiteral("Failed to load module plugin: %1").arg(name),
                             QStringLiteral("PLUGIN_LOAD_FAILED"), false, details);
    }
    return QJsonObject{{"status", QStringLiteral("loaded")}, {"plugin", name}};
}

QJsonObject AgentActor::unloadModulePlugin(const QJsonObject& params) {
    const QString name = params.value(QStringLiteral("plugin")).toString();
    if (name != name.trimmed())
        return makeToolError(QStringLiteral("plugin name must not contain leading or trailing whitespace"),
                             QStringLiteral("INVALID_PARAM"));
    PluginManager& manager = PluginManager::instance();
    if (QThread::currentThread() != manager.thread())
        return makeToolError(QStringLiteral("Plugin lifecycle operations must run on the PluginManager thread"),
                             QStringLiteral("PLUGIN_THREAD_AFFINITY"));
    if (RunEngine::instance().isBusy())
        return makeToolError(QStringLiteral("Cannot unload a plugin while the flow engine is busy"),
                             QStringLiteral("ENGINE_BUSY"), true);

    const QString targetError = pluginLifecycleTargetError(manager, name);
    if (!targetError.isEmpty())
        return makeToolError(QStringLiteral("Plugin target is not a unique scanned module: %1").arg(name), targetError);
    if (!manager.isPluginLoaded(name))
        return makeToolError(QStringLiteral("Module plugin is not loaded: %1").arg(name),
                             QStringLiteral("PLUGIN_NOT_LOADED"));

    QString unloadError;
    if (!manager.tryUnloadPlugin(name, &unloadError))
        return makeToolError(QStringLiteral("Failed to unload module plugin: %1").arg(name), unloadError);
    return QJsonObject{{"status", QStringLiteral("unloaded")}, {"plugin", name}};
}

QJsonObject AgentActor::connectCamera(const QJsonObject& params, const QJsonObject& cameraTargetSnapshot) {
    const QString deviceId = params.value(QStringLiteral("deviceId")).toString();
    if (deviceId != deviceId.trimmed())
        return makeToolError(QStringLiteral("deviceId must not contain leading or trailing whitespace"),
                             QStringLiteral("INVALID_PARAM"));

    CameraManager& manager = CameraManager::instance();
    if (QThread::currentThread() != manager.thread())
        return makeToolError(QStringLiteral("Camera lifecycle operations must run on the CameraManager thread"),
                             QStringLiteral("CAMERA_THREAD_AFFINITY"));
    if (RunEngine::instance().isBusy() && !RunEngine::instance().isPaused())
        return makeToolError(QStringLiteral("Cannot connect a camera while the flow engine is running"),
                             QStringLiteral("ENGINE_BUSY"), true);

    const QList<CameraStatus> known = manager.knownCameras();
    const bool discovered = std::any_of(
        known.cbegin(), known.cend(), [&deviceId](const CameraStatus& status) { return status.deviceId == deviceId; });
    if (!discovered)
        return makeToolError(QStringLiteral("Camera was not discovered: %1").arg(deviceId),
                             QStringLiteral("CAMERA_NOT_FOUND"));
    if (manager.hasPendingCameraOperation(deviceId))
        return makeToolError(QStringLiteral("A camera operation is already pending for this device"),
                             QStringLiteral("CAMERA_OPERATION_BUSY"), true);
    if (manager.isConnected(deviceId))
        return QJsonObject{{"status", QStringLiteral("already_connected")},
                           {"deviceId", deviceId},
                           {"connectionReportedByDriver", true}};
    if (manager.getCamera(deviceId) || !manager.supportsAsyncOperations(deviceId))
        return makeToolError(
            QStringLiteral("This camera uses the legacy synchronous session path; use Camera Settings"),
            QStringLiteral("CAMERA_SESSION_REQUIRED"));

    quint64 requestId = 0;
    QString error;
    const bool accepted = cameraTargetSnapshot.isEmpty()
                              ? manager.requestConnectCameraAsync(deviceId, &requestId, &error)
                              : manager.requestConnectCameraAsync(deviceId, cameraTargetSnapshot, &requestId, &error);
    if (!accepted)
        return makeToolError(QStringLiteral("Failed to start camera connection: %1").arg(deviceId), error);
    return QJsonObject{{"status", QStringLiteral("pending")},
                       {"deviceId", deviceId},
                       {"requestId", QString::number(requestId)},
                       {"connectionReportedByDriver", false}};
}

QJsonObject AgentActor::disconnectCamera(const QJsonObject& params, const QJsonObject& cameraTargetSnapshot) {
    const auto disconnectError = [](const QString& message, const QString& errorCode, bool retryable = false) {
        return makeToolError(message, errorCode, retryable, QJsonObject{{"hardwareDisconnectConfirmed", false}});
    };
    const QString deviceId = params.value(QStringLiteral("deviceId")).toString();
    if (deviceId != deviceId.trimmed())
        return disconnectError(QStringLiteral("deviceId must not contain leading or trailing whitespace"),
                               QStringLiteral("INVALID_PARAM"));

    CameraManager& manager = CameraManager::instance();
    if (QThread::currentThread() != manager.thread())
        return disconnectError(QStringLiteral("Camera lifecycle operations must run on the CameraManager thread"),
                               QStringLiteral("CAMERA_THREAD_AFFINITY"));
    if (RunEngine::instance().isBusy())
        return disconnectError(QStringLiteral("Cannot disconnect a camera while the flow engine is busy"),
                               QStringLiteral("ENGINE_BUSY"), true);

    const QList<CameraStatus> known = manager.knownCameras();
    const bool discovered = std::any_of(
        known.cbegin(), known.cend(), [&deviceId](const CameraStatus& status) { return status.deviceId == deviceId; });
    if (!discovered)
        return disconnectError(QStringLiteral("Camera was not discovered: %1").arg(deviceId),
                               QStringLiteral("CAMERA_NOT_FOUND"));
    if (manager.hasPendingCameraOperation(deviceId))
        return disconnectError(QStringLiteral("A camera operation is already pending for this device"),
                               QStringLiteral("CAMERA_OPERATION_BUSY"), true);

    const CameraState cameraState = manager.cameraState(deviceId);
    if (!manager.isConnected(deviceId) && cameraState != CameraState::Error)
        return QJsonObject{{"status", QStringLiteral("already_disconnected")},
                           {"deviceId", deviceId},
                           {"hardwareDisconnectConfirmed", false}};
    if (manager.getCamera(deviceId) || !manager.supportsAsyncOperations(deviceId))
        return disconnectError(
            QStringLiteral("This camera uses the legacy synchronous session path; use Camera Settings"),
            QStringLiteral("CAMERA_SESSION_REQUIRED"));

    quint64 requestId = 0;
    QString error;
    const bool accepted =
        cameraTargetSnapshot.isEmpty()
            ? manager.requestDisconnectCameraAsync(deviceId, &requestId, &error)
            : manager.requestDisconnectCameraAsync(deviceId, cameraTargetSnapshot, &requestId, &error);
    if (!accepted)
        return disconnectError(QStringLiteral("Failed to start camera disconnection: %1").arg(deviceId), error);
    return QJsonObject{{"status", QStringLiteral("pending")},
                       {"deviceId", deviceId},
                       {"requestId", QString::number(requestId)},
                       {"hardwareDisconnectConfirmed", false}};
}

QJsonObject AgentActor::saveProject(const QJsonObject& params) {
    QString path = params.value("path").toString();
    // 阶段1 §1（F06）：失败必须携带 error+errorCode——控制器与审计以 error 键判定成败，
    // 仅 status:failed 会被记为假成功。保留 status 字段兼容既有调用方（Qt5 的
    // QJsonObject 无 operator|，以 insert 合并）。
    if (!ProjectManager::instance().currentProject()) {
        QJsonObject e = makeToolError(QStringLiteral("No project opened"), QStringLiteral("NO_PROJECT"));
        e.insert(QStringLiteral("status"), QStringLiteral("failed"));
        return e;
    }
    const Project* project = ProjectManager::instance().currentProject();
    if (!path.isEmpty() || (project && !project->filePath().isEmpty()))
        establishUndoBarrier();
    const bool ok = ProjectManager::instance().saveProject(path);
    if (ok)
        return QJsonObject{{"status", QStringLiteral("saved")}};
    QJsonObject e =
        makeToolError(path.isEmpty() ? QStringLiteral("Save failed: no path specified and project has never been saved")
                                     : QStringLiteral("Save failed: %1").arg(path),
                      QStringLiteral("SAVE_FAILED"));
    e.insert(QStringLiteral("status"), QStringLiteral("failed"));
    return e;
}

} // namespace DeepLux

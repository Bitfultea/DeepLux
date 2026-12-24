#include "AgentActor.h"

#include "AgentController.h"
#include "AgentMemoryStore.h"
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

AgentActor::AgentActor(QObject* parent)
    : QObject(parent), m_undoStack(new QUndoStack(this)), m_runWaiter(std::make_unique<AgentRunWaiter>()) {
    ensureAgentResources();
    buildHandlers();
    // 阶7 Agent 评审修复（P2-7）：schema 成员缓存在插件加载/卸载时失效
    connect(&PluginManager::instance(), &PluginManager::pluginLoaded, this,
            [this](const QString&) { m_schemaCache.clear(); });
    connect(&PluginManager::instance(), &PluginManager::pluginUnloaded, this,
            [this](const QString&) { m_schemaCache.clear(); });
    connect(&PluginManager::instance(), &PluginManager::scanCompleted, this, [this]() { m_schemaCache.clear(); });
    connect(&ProjectManager::instance(), &ProjectManager::projectClosed, m_undoStack, &QUndoStack::clear);
    connect(&ProjectManager::instance(), &ProjectManager::projectOpened, m_undoStack, &QUndoStack::clear);
    connect(&ProjectManager::instance(), &ProjectManager::projectCreated, m_undoStack, &QUndoStack::clear);

    const auto clearUndoBarrier = [this]() { m_latestUndoBarrierIndex = -1; };
    connect(&ProjectManager::instance(), &ProjectManager::projectClosed, this, clearUndoBarrier);
    connect(&ProjectManager::instance(), &ProjectManager::projectOpened, this, clearUndoBarrier);
    connect(&ProjectManager::instance(), &ProjectManager::projectCreated, this, clearUndoBarrier);
    const auto markEngineDirty = [this]() { m_engineProjectDirty = true; };
    connect(&ProjectManager::instance(), &ProjectManager::projectClosed, this, markEngineDirty);
    connect(&ProjectManager::instance(), &ProjectManager::projectOpened, this, markEngineDirty);
    connect(&ProjectManager::instance(), &ProjectManager::projectCreated, this, markEngineDirty);

    // B3：与 GUI 撤销栈对称失效。外部（非 Agent）结构编辑后，Agent 栈中的结构
    // 命令不再能安全覆盖后续编辑，通过 setObsolete 让 QUndoStack 跳过并删除。
    const auto attachStructureInvalidation = [this](Project* project) {
        if (!project)
            return;
        disconnect(project, &Project::structureChanged, this, nullptr);
        connect(project, &Project::structureChanged, this, [this](StructureEditOrigin origin) {
            if (origin == StructureEditOrigin::Agent || !m_undoStack)
                return;
            for (int i = 0; i < m_undoStack->count(); ++i) {
                // QUndoStack::command() 返回 const 指针；setObsolete 是命令自身的非 const 操作，
                // 与 QUndoStack 内部处理 obsolete 命令的方式一致。
                const QUndoCommand* stored = m_undoStack->command(i);
                if (QUndoCommand* command = const_cast<QUndoCommand*>(stored)) {
                    command->setObsolete(true);
                }
            }
        });
    };
    // newProject() 只发 projectCreated，openProject() 只发 projectOpened；两者都必须接线，
    // 否则新建工程上 GUI 结构编辑无法让 Agent 撤销栈失效（P0-2 对称跨栈失效）。
    connect(&ProjectManager::instance(), &ProjectManager::projectCreated, this, attachStructureInvalidation);
    connect(&ProjectManager::instance(), &ProjectManager::projectOpened, this, attachStructureInvalidation);
    attachStructureInvalidation(ProjectManager::instance().currentProject());
}

AgentActor::~AgentActor() = default;

void AgentActor::establishUndoBarrier() {
    if (m_undoStack)
        m_latestUndoBarrierIndex = m_undoStack->index();
}

bool AgentActor::undoBlockedByBarrier() const {
    return m_undoStack && m_latestUndoBarrierIndex >= 0 && m_undoStack->index() <= m_latestUndoBarrierIndex;
}

QJsonObject AgentActor::userPermissionPreflight(const QString& toolName, const QJsonObject& params) const {
    QString permission;
    bool communicationConfiguration = false;
    if (toolName == QLatin1String("create_project"))
        permission = QStringLiteral("NewSolution");
    else if (toolName == QLatin1String("open_project"))
        permission = QStringLiteral("Open");
    else if (toolName == QLatin1String("save_project"))
        permission = QStringLiteral("Save");
    else if (toolName == QLatin1String("add_module") || toolName == QLatin1String("remove_module") ||
             toolName == QLatin1String("move_module") || toolName == QLatin1String("set_module_position") ||
             toolName == QLatin1String("rename_module") || toolName == QLatin1String("set_module_enabled") ||
             toolName == QLatin1String("set_breakpoint") || toolName == QLatin1String("set_module_note") ||
             toolName == QLatin1String("set_param") || toolName == QLatin1String("set_module_params") ||
             toolName == QLatin1String("reset_module_params") || toolName == QLatin1String("connect_modules") ||
             toolName == QLatin1String("disconnect_modules") || toolName == QLatin1String("tune_node_and_verify") ||
             toolName == QLatin1String("remove_data_source_reference") ||
             toolName == QLatin1String("import_data_source"))
        permission = QStringLiteral("Edit");
    else if (toolName == QLatin1String("list_global_variables") || toolName == QLatin1String("get_global_variable") ||
             toolName == QLatin1String("create_global_variable") || toolName == QLatin1String("set_global_variable") ||
             toolName == QLatin1String("remove_global_variable") ||
             toolName == QLatin1String("open_global_variables_dialog"))
        permission = QStringLiteral("GlobalVar");
    else if (toolName == QLatin1String("list_cameras") || toolName == QLatin1String("get_camera_discovery_targets") ||
             toolName == QLatin1String("discover_cameras") ||
             toolName == QLatin1String("get_camera_discovery_operation") ||
             toolName == QLatin1String("get_camera_details") || toolName == QLatin1String("get_camera_operation") ||
             toolName == QLatin1String("connect_camera") || toolName == QLatin1String("disconnect_camera"))
        permission = QStringLiteral("Camera");
    else if (toolName == QLatin1String("set_camera_parameter"))
        permission = QStringLiteral("CameraSet");
    else if (toolName == QLatin1String("load_module_plugin") || toolName == QLatin1String("unload_module_plugin"))
        permission = QStringLiteral("SystemConfig");
    else if (toolName == QLatin1String("open_system_settings"))
        permission = QStringLiteral("SystemParam");
    else if (toolName == QLatin1String("read_documentation") || toolName == QLatin1String("list_knowledge_documents") ||
             toolName == QLatin1String("preview_knowledge_document"))
        permission = QStringLiteral("OpenFile");
    else if (toolName == QLatin1String("add_knowledge_document") ||
             toolName == QLatin1String("remove_knowledge_document"))
        permission = QStringLiteral("SaveFile");
    else if (toolName == QLatin1String("get_annotation_session") ||
             toolName == QLatin1String("open_active_annotation_session"))
        permission = QStringLiteral("OpenFile");
    else if (toolName == QLatin1String("save_active_annotation_session") || toolName == QLatin1String("sam_annotate") ||
             toolName == QLatin1String("export_annotation_session") ||
             toolName == QLatin1String("transform_annotation_session"))
        permission = QStringLiteral("SaveFile");
    else if (toolName == QLatin1String("sam_predict") || toolName == QLatin1String("list_active_annotation_objects") ||
             toolName == QLatin1String("list_active_annotation_categories") ||
             toolName == QLatin1String("get_active_annotation_prompt_status"))
        permission = QStringLiteral("OpenFile");
    else if (toolName == QLatin1String("edit_active_annotation_masks") ||
             toolName == QLatin1String("edit_active_annotation_categories"))
        permission = QStringLiteral("Edit");
    else if (toolName == QLatin1String("run_flow"))
        permission = params.value(QStringLiteral("mode")).toString(QStringLiteral("once")) == QLatin1String("cycle")
                         ? QStringLiteral("RunCycle")
                         : QStringLiteral("RunOnce");
    else if (toolName == QLatin1String("step_once") || toolName == QLatin1String("reset_step"))
        permission = QStringLiteral("RunOnce");
    else if (toolName == QLatin1String("pause_flow") || toolName == QLatin1String("resume_flow") ||
             toolName == QLatin1String("stop_flow"))
        permission = QStringLiteral("Stop");

    if (toolName == QLatin1String("add_module")) {
        const PluginInfo info = PluginManager::instance().pluginInfo(params.value(QStringLiteral("plugin")).toString());
        communicationConfiguration = info.category.compare(QStringLiteral("communication"), Qt::CaseInsensitive) == 0;
    } else if (toolName == QLatin1String("set_param") || toolName == QLatin1String("set_module_params") ||
               toolName == QLatin1String("reset_module_params")) {
        const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
        Project* project = ProjectManager::instance().currentProject();
        const std::optional<ModuleInstance> instance = project ? project->moduleById(instanceId) : std::nullopt;
        if (instance) {
            const PluginInfo info = PluginManager::instance().pluginInfo(instance->moduleId);
            communicationConfiguration =
                info.category.compare(QStringLiteral("communication"), Qt::CaseInsensitive) == 0;
        }
    }

    UserManager& users = UserManager::instance();
    const auto permissionError = [](const QString& requiredPermission) {
        QJsonObject denied =
            makeToolError(QStringLiteral("User login or permission is required: %1").arg(requiredPermission),
                          QStringLiteral("PERMISSION_DENIED"), false,
                          QJsonObject{{QStringLiteral("requiredPermission"), requiredPermission}});
        denied.insert(QStringLiteral("status"), QStringLiteral("denied"));
        return denied;
    };
    const auto hasPermission = [&users](const QString& requiredPermission) {
        const bool guestHasExplicitPermission = requiredPermission == QLatin1String("RunOnce") ||
                                                requiredPermission == QLatin1String("RunCycle") ||
                                                requiredPermission == QLatin1String("Stop");
        const bool guestDenied = users.currentUser().type == UserType::Guest && !guestHasExplicitPermission;
        return !guestDenied && users.isLoggedIn() && users.hasPermission(requiredPermission);
    };

    if (permission.isEmpty())
        return {};
    if (!hasPermission(permission))
        return permissionError(permission);
    if (communicationConfiguration && !hasPermission(QStringLiteral("CommunicationSet")))
        return permissionError(QStringLiteral("CommunicationSet"));
    return {};
}

bool AgentActor::undoLastAction() {
    if (!m_undoStack || !m_undoStack->canUndo() || undoBlockedByBarrier() || RunEngine::instance().isBusy())
        return false;
    const QUndoCommand* command = m_undoStack->command(m_undoStack->index() - 1);
    if (command && command->isObsolete()) {
        m_undoStack->undo();
        return false;
    }
    m_positionUndoExpired = false;
    m_moduleOrderUndoExpired = false;
    m_parameterUndoExpired = false;
    m_runtimeFieldUndoExpired = false;
    m_undoStack->undo();
    return !m_positionUndoExpired && !m_moduleOrderUndoExpired && !m_parameterUndoExpired && !m_runtimeFieldUndoExpired;
}

void AgentActor::buildHandlers() {
    m_handlers.clear();
    for (const ToolDefinition& definition : ToolSchema::instance().allTools()) {
        ToolHandler handler;
        const QString name = definition.name;
        handler.fn = [this, name](const QJsonObject& params) { return executeTool(name, params); };
        handler.mutatesProject = !definition.readOnly;
        handler.undoable = name == QLatin1String("add_module") || name == QLatin1String("remove_module") ||
                           name == QLatin1String("set_param") || name == QLatin1String("connect_modules") ||
                           name == QLatin1String("disconnect_modules");
        m_handlers.insert(name, std::move(handler));
    }
}

QStringList AgentActor::supportedTools() const {
    QStringList names;
    for (const ToolDefinition& definition : ToolSchema::instance().allTools())
        names.append(definition.name);
    names.removeDuplicates();
    names.sort();
    return names;
}

bool AgentActor::toolUndoable(const QString& toolName) const {
    const auto it = m_handlers.constFind(toolName);
    return it != m_handlers.constEnd() && it->undoable;
}

void AgentActor::setViewportImageProvider(ViewportImageProvider provider) {
    m_viewportImageProvider = std::move(provider);
}

void AgentActor::abortRunningTool() {
    if (m_runWaiter && m_runWaiter->isActive())
        m_runWaiter->abort();
    FlowExecutionService& service = FlowExecutionService::instance();
    if (service.isActive())
        service.stop();
    else if (RunEngine::instance().isBusy())
        RunEngine::instance().stop();
}

bool AgentActor::resultSucceeded(const QJsonObject& result) {
    if (result.value(QStringLiteral("success")).isBool())
        return result.value(QStringLiteral("success")).toBool();
    if (result.contains(QStringLiteral("error")))
        return false;
    const QString status = result.value(QStringLiteral("status")).toString();
    return status != QLatin1String("failed") && status != QLatin1String("uncertain") &&
           status != QLatin1String("unavailable") && status != QLatin1String("rejected");
}

QString AgentActor::resultFailureCode(const QJsonObject& result) {
    if (resultSucceeded(result))
        return {};
    const QString errorCode = result.value(QStringLiteral("errorCode")).toString();
    if (!errorCode.isEmpty())
        return errorCode;
    const QString code = result.value(QStringLiteral("code")).toString();
    return code.isEmpty() ? QStringLiteral("tool_error") : code;
}

QJsonObject AgentActor::executeTool(const QString& toolName, const QJsonObject& params) {
    return executeToolWithCameraTarget(toolName, params, {}, {}, {});
}

QJsonObject AgentActor::executeToolWithCameraTarget(const QString& toolName, const QJsonObject& params,
                                                    const QJsonObject& cameraTargetSnapshot,
                                                    const QJsonObject& folderDeleteTargetAuthorization,
                                                    const QJsonObject& variableSnapshot,
                                                    const QJsonObject& dataSourceImportSnapshot, const QString& callId,
                                                    const QJsonObject& annotationExportSnapshot,
                                                    const QJsonObject& annotationTransformSnapshot) {
    QElapsedTimer timer;
    timer.start();
    QJsonObject result = executeToolWithCameraTargetInternal(
        toolName, params, cameraTargetSnapshot, folderDeleteTargetAuthorization, variableSnapshot,
        dataSourceImportSnapshot, callId, annotationExportSnapshot, annotationTransformSnapshot);
    result.insert(QStringLiteral("_elapsedMs"), static_cast<int>(timer.elapsed()));
    return result;
}

QJsonObject AgentActor::executeToolWithCameraTargetInternal(
    const QString& toolName, const QJsonObject& params, const QJsonObject& cameraTargetSnapshot,
    const QJsonObject& folderDeleteTargetAuthorization, const QJsonObject& variableSnapshot,
    const QJsonObject& dataSourceImportSnapshot, const QString& callId, const QJsonObject& annotationExportSnapshot,
    const QJsonObject& annotationTransformSnapshot) {
    ToolSchema& schema = ToolSchema::instance();
    if (!schema.hasTool(toolName)) {
        QString err = QString("Unknown tool: %1").arg(toolName);
        emit toolError(toolName, err);
        return makeToolError(err, QStringLiteral("UNKNOWN_TOOL"));
    }

    QString invalid = validationError(toolName, params);
    if (!invalid.isEmpty()) {
        emit toolError(toolName, invalid);
        return makeToolValidationError(toolName, invalid);
    }

    const QJsonObject userPermissionError = userPermissionPreflight(toolName, params);
    if (!userPermissionError.isEmpty()) {
        emit toolError(toolName, userPermissionError.value(QStringLiteral("error")).toString());
        return userPermissionError;
    }

    if (toolName == QLatin1String("import_data_source") && QThread::currentThread() != thread()) {
        const QString error = QStringLiteral("Data source import must run on the Agent owner thread");
        emit toolError(toolName, error);
        return makeToolError(error, QStringLiteral("THREAD_AFFINITY"));
    }

    const QJsonObject selectorError = flowSelectorPreflight(toolName, params);
    if (!selectorError.isEmpty()) {
        emit toolError(toolName, selectorError.value(QStringLiteral("error")).toString());
        return selectorError;
    }

    const bool mutatesFlow =
        toolName == "create_project" || toolName == "open_project" || toolName == "add_module" ||
        toolName == "remove_module" || toolName == "move_module" || toolName == "set_module_position" ||
        toolName == "rename_module" || toolName == "set_module_enabled" || toolName == "set_breakpoint" ||
        toolName == "set_module_note" || toolName == "set_param" || toolName == "set_module_params" ||
        toolName == "reset_module_params" || toolName == "connect_modules" || toolName == "disconnect_modules" ||
        toolName == "remove_data_source_reference" || toolName == "import_data_source";
    if (mutatesFlow && RunEngine::instance().isBusy()) {
        const QString error = toolName == QLatin1String("import_data_source")
                                  ? QStringLiteral("Project is busy with flow execution or maintenance")
                                  : QStringLiteral("Flow is running; stop it before changing the project");
        emit toolError(toolName, error);
        return makeToolError(error, QStringLiteral("ENGINE_BUSY"), toolName != QLatin1String("import_data_source"));
    }

    QJsonObject result;
    if (toolName == "create_project")
        result = createProject(params);
    else if (toolName == "add_module")
        result = addModule(params);
    else if (toolName == "remove_module")
        result = removeModule(params);
    else if (toolName == "move_module")
        result = moveModule(params);
    else if (toolName == "set_module_position")
        result = setModulePosition(params);
    else if (toolName == "rename_module")
        result = renameModule(params);
    else if (toolName == "set_module_enabled")
        result = setModuleEnabled(params);
    else if (toolName == "set_breakpoint")
        result = setBreakpoint(params);
    else if (toolName == "set_module_note")
        result = setModuleNote(params);
    else if (toolName == "set_param")
        result = setParam(params);
    else if (toolName == "set_module_params")
        result = setModuleParams(params);
    else if (toolName == "reset_module_params")
        result = resetModuleParams(params);
    else if (toolName == "connect_modules")
        result = connectModules(params);
    else if (toolName == "disconnect_modules")
        result = disconnectModules(params);
    else if (toolName == "run_flow")
        result = runFlow(params, folderDeleteTargetAuthorization);
    else if (toolName == "step_once")
        result = stepOnce(params, folderDeleteTargetAuthorization);
    else if (toolName == "reset_step")
        result = resetStep(params);
    else if (toolName == "validate_flow")
        result = validateFlow(params);
    else if (toolName == "stop_flow")
        result = stopFlow(params);
    else if (toolName == "get_flow_state")
        result = getFlowState(params);
    else if (toolName == "list_flows")
        result = listFlows(params);
    else if (toolName == "create_flow")
        result = createFlow(params);
    else if (toolName == "set_active_flow")
        result = setActiveFlow(params);
    else if (toolName == "get_available_plugins")
        result = getAvailablePlugins(params);
    else if (toolName == "list_cameras")
        result = listCameras(params);
    else if (toolName == "get_camera_discovery_targets")
        result = getCameraDiscoveryTargets(params);
    else if (toolName == "discover_cameras")
        result = discoverCameras(params);
    else if (toolName == "get_camera_discovery_operation")
        result = getCameraDiscoveryOperation(params);
    else if (toolName == "get_camera_details")
        result = getCameraDetails(params);
    else if (toolName == "get_camera_operation")
        result = getCameraOperation(params);
    else if (toolName == "set_camera_parameter")
        result = setCameraParameter(params);
    else if (toolName == "list_communications")
        result = listCommunications(params);
    else if (toolName == "load_module_plugin")
        result = loadModulePlugin(params);
    else if (toolName == "unload_module_plugin")
        result = unloadModulePlugin(params);
    else if (toolName == "connect_camera")
        result = connectCamera(params, cameraTargetSnapshot);
    else if (toolName == "disconnect_camera")
        result = disconnectCamera(params, cameraTargetSnapshot);
    else if (toolName == "save_project")
        result = saveProject(params);
    else if (toolName == "get_module_params_schema")
        result = getModuleParamsSchema(params);
    else if (toolName == "get_run_results")
        result = getRunResults(params);
    else if (toolName == "get_module_output")
        result = getModuleOutput(params);
    else if (toolName == "wait_for_run")
        result = waitForRun(params);
    else if (toolName == "open_project")
        result = openProject(params);
    else if (toolName == "pause_flow")
        result = pauseFlow(params);
    else if (toolName == "resume_flow") {
        if (m_confirmedResumeSnapshotValid) {
            const QString runId = m_confirmedResumeRunId;
            const QString sessionId = m_confirmedResumeSessionId;
            const int state = m_confirmedResumeState;
            const quint64 generation = m_confirmedResumeLifecycleGeneration;
            clearConfirmedResumeSnapshot();
            result = resumeFlowForSnapshot(runId, sessionId, state, generation, folderDeleteTargetAuthorization);
        } else {
            result = resumeFlow(params, folderDeleteTargetAuthorization);
        }
    } else if (toolName == "read_documentation")
        result = readDocumentation(params);
    else if (toolName == "list_knowledge_documents") {
        const QJsonArray documents = listKnowledgeDocuments();
        result = QJsonObject{{QStringLiteral("documents"), documents}, {QStringLiteral("total"), documents.size()}};
    } else if (toolName == "preview_knowledge_document")
        result = previewKnowledgeDocument(params.value(QStringLiteral("documentId")).toString());
    else if (toolName == "add_knowledge_document")
        result = addKnowledgeDocument(params.value(QStringLiteral("sourcePath")).toString());
    else if (toolName == "remove_knowledge_document")
        result = removeKnowledgeDocument(params.value(QStringLiteral("documentId")).toString());
    else if (toolName == QLatin1String("list_global_variables")) {
        const QString typeName = params.value(QStringLiteral("type")).toString();
        if (!typeName.isEmpty() && !isAgentVariableType(VarModel::stringToDataType(typeName))) {
            result = makeToolError(QStringLiteral("Unsupported global variable type filter"),
                                   QStringLiteral("UNSUPPORTED_TYPE"));
        } else {
            const QList<GlobalVariableSnapshot> snapshots =
                GlobalVarManager::instance().userVariableSnapshots(typeName);
            QJsonArray variables;
            for (const GlobalVariableSnapshot& snapshot : snapshots)
                variables.append(variableDto(snapshot, false));
            result = QJsonObject{{QStringLiteral("variables"), variables}, {QStringLiteral("total"), variables.size()}};
        }
    } else if (toolName == QLatin1String("list_data_sources")) {
        const QString typeFilter = params.value(QStringLiteral("type")).toString();
        Project* project = ProjectManager::instance().currentProject();
        if (!project) {
            result = makeToolError(QStringLiteral("No project is open"), QStringLiteral("NO_PROJECT"));
        } else {
            QJsonArray sources;
            for (const DataSource& source : project->dataSources()) {
                if (!typeFilter.isEmpty() && source.type != typeFilter)
                    continue;
                sources.append(QJsonObject{{QStringLiteral("id"), source.id},
                                           {QStringLiteral("name"), source.name},
                                           {QStringLiteral("type"), source.type},
                                           {QStringLiteral("filePath"), source.filePath},
                                           {QStringLiteral("fileExists"), QFileInfo::exists(source.filePath)}});
            }
            result = QJsonObject{{QStringLiteral("dataSources"), sources}, {QStringLiteral("total"), sources.size()}};
        }
    } else if (toolName == QLatin1String("remove_data_source_reference")) {
        Project* project = ProjectManager::instance().currentProject();
        if (QThread::currentThread() != thread() || (project && QThread::currentThread() != project->thread())) {
            result = makeToolError(QStringLiteral("Project mutation must run on its owner thread"),
                                   QStringLiteral("THREAD_AFFINITY"));
        } else {
            const QString dataSourceId = params.value(QStringLiteral("dataSourceId")).toString();
            QString rejectionCode;
            const auto mutation = RunEngine::instance().withProjectMutationLease([&]() {
                if (ProjectManager::instance().currentProject() != project) {
                    rejectionCode = QStringLiteral("PROJECT_CHANGED");
                    return false;
                }
                if (!project) {
                    rejectionCode = QStringLiteral("NO_PROJECT");
                    return false;
                }
                int matches = 0;
                for (const DataSource& source : project->dataSources())
                    matches += source.id == dataSourceId ? 1 : 0;
                if (matches != 1) {
                    rejectionCode = matches > 1 ? QStringLiteral("DATA_SOURCE_ID_AMBIGUOUS")
                                                : QStringLiteral("DATA_SOURCE_NOT_FOUND");
                    return false;
                }
                project->removeDataSource(dataSourceId);
                return true;
            });
            if (mutation == RunEngine::ProjectMutationResult::Busy) {
                result = makeToolError(QStringLiteral("Project is busy with flow execution or maintenance"),
                                       QStringLiteral("ENGINE_BUSY"), true);
            } else if (mutation == RunEngine::ProjectMutationResult::Applied) {
                result = QJsonObject{{QStringLiteral("status"), QStringLiteral("removed")},
                                     {QStringLiteral("dataSourceId"), dataSourceId},
                                     {QStringLiteral("filePreserved"), true}};
            } else if (!project) {
                result = makeToolError(QStringLiteral("No project is open"), QStringLiteral("NO_PROJECT"));
            } else {
                if (rejectionCode == QStringLiteral("PROJECT_CHANGED"))
                    result = makeToolError(QStringLiteral("Project changed before the removal could be applied"),
                                           rejectionCode);
                else if (rejectionCode == QStringLiteral("DATA_SOURCE_ID_AMBIGUOUS"))
                    result = makeToolError(QStringLiteral("Data source ID is ambiguous"), rejectionCode);
                else
                    result = makeToolError(QStringLiteral("Data source was not found"),
                                           rejectionCode.isEmpty() ? QStringLiteral("DATA_SOURCE_NOT_FOUND")
                                                                   : rejectionCode);
            }
        }
    } else if (toolName == QLatin1String("import_data_source")) {
        result = importDataSource(params, dataSourceImportSnapshot, callId);
    } else if (toolName == QLatin1String("get_data_source_view_state") ||
               toolName == QLatin1String("display_data_source") ||
               toolName == QLatin1String("display_data_source_in_dedicated_viewport") ||
               toolName == QLatin1String("set_data_source_visibility") ||
               toolName == QLatin1String("set_workspace_panel_visibility") ||
               toolName == QLatin1String("set_log_level_filter") || toolName == QLatin1String("select_log_panel_tab") ||
               toolName == QLatin1String("scroll_agent_chat_to_latest") ||
               toolName == QLatin1String("clear_runtime_logs") || toolName == QLatin1String("list_recent_projects") ||
               toolName == QLatin1String("set_theme") || toolName == QLatin1String("open_system_settings") ||
               toolName == QLatin1String("open_global_variables_dialog") ||
               toolName == QLatin1String("save_viewport_snapshot_for_user") ||
               toolName == QLatin1String("open_sam_environment_setup") ||
               toolName == QLatin1String("open_sam_annotator_dialog") ||
               toolName == QLatin1String("open_sam_image_picker_for_user") ||
               toolName == QLatin1String("open_user_login_dialog") ||
               toolName == QLatin1String("open_agent_settings_dialog") ||
               toolName == QLatin1String("open_about_dialog") ||
               toolName == QLatin1String("open_knowledge_base_dialog") ||
               toolName == QLatin1String("open_user_knowledge_folder_for_user") ||
               toolName == QLatin1String("set_inspector_pinned") ||
               toolName == QLatin1String("set_inspector_collapsed") ||
               toolName == QLatin1String("set_inspector_visibility") ||
               toolName == QLatin1String("set_primary_viewport_zoom") ||
               toolName == QLatin1String("set_primary_viewport_point_size") ||
               toolName == QLatin1String("set_primary_viewport_display_mode") ||
               toolName == QLatin1String("set_point_cloud_render_mode") ||
               toolName == QLatin1String("close_viewport") ||
               toolName == QLatin1String("copy_data_source_path_to_clipboard") ||
               toolName == QLatin1String("open_data_source_folder_for_user") ||
               toolName == QLatin1String("select_flow_module") || toolName == QLatin1String("list_viewports") ||
               toolName == QLatin1String("set_viewport_layout") || toolName == QLatin1String("set_viewport_binding") ||
               toolName == QLatin1String("toggle_solo_viewport") || toolName == QLatin1String("set_viewport_popout") ||
               toolName == QLatin1String("begin_quick_measurement") ||
               toolName == QLatin1String("get_quick_measurement_status") ||
               toolName == QLatin1String("cancel_quick_measurement") ||
               toolName == QLatin1String("list_active_annotation_objects") ||
               toolName == QLatin1String("edit_active_annotation_masks") ||
               toolName == QLatin1String("list_active_annotation_categories") ||
               toolName == QLatin1String("edit_active_annotation_categories") ||
               toolName == QLatin1String("get_active_annotation_prompt_status") ||
               toolName == QLatin1String("cancel_active_annotation_prompt") ||
               toolName == QLatin1String("save_active_annotation_session") ||
               toolName == QLatin1String("open_active_annotation_session")) {
        result = AgentController::instance().executeDataSourceViewAction(toolName, params);
    } else if (toolName == QLatin1String("get_global_variable")) {
        const QString name = params.value(QStringLiteral("name")).toString().trimmed();
        const GlobalVariableSnapshot snapshot = GlobalVarManager::instance().userVariableSnapshot(name);
        if (!snapshot.exists) {
            result =
                makeToolError(QStringLiteral("Global variable was not found"), QStringLiteral("VARIABLE_NOT_FOUND"));
        } else if (!isAgentVariableType(snapshot.type)) {
            result = makeToolError(QStringLiteral("Global variable type is not supported by Agent tools"),
                                   QStringLiteral("UNSUPPORTED_TYPE"));
        } else {
            result = variableDto(snapshot, true);
        }
    } else if (toolName == QLatin1String("create_global_variable")) {
        const QString name = params.value(QStringLiteral("name")).toString().trimmed();
        const QString typeName = params.value(QStringLiteral("type")).toString();
        const VarDataType type = VarModel::stringToDataType(typeName);
        QVariant value;
        QString errorCode;
        if (name.isEmpty()) {
            result = makeToolError(QStringLiteral("Variable name cannot be empty"), QStringLiteral("INVALID_ARGUMENT"));
        } else if (!isAgentVariableType(type)) {
            result = makeToolError(QStringLiteral("Global variable type is not supported by Agent tools"),
                                   QStringLiteral("UNSUPPORTED_TYPE"));
        } else if (!jsonValueToVariableValue(type, params.value(QStringLiteral("value")), value, errorCode)) {
            result = makeToolError(QStringLiteral("Value does not match the declared global variable type"), errorCode);
        } else {
            GlobalVariableSnapshot created;
            if (!GlobalVarManager::instance().tryCreateUserVariable(name, type, value, variableSnapshot, &created,
                                                                    &errorCode)) {
                result = makeToolError(QStringLiteral("Global variable could not be created"), errorCode);
            } else {
                result = variableDto(created, true);
                result.insert(QStringLiteral("status"), QStringLiteral("created"));
            }
        }
    } else if (toolName == QLatin1String("set_global_variable")) {
        const QString name = params.value(QStringLiteral("name")).toString().trimmed();
        const GlobalVariableSnapshot current = GlobalVarManager::instance().userVariableSnapshot(name);
        const QString typeName = variableSnapshot.isEmpty() ? VarModel::dataTypeToString(current.type)
                                                            : variableSnapshot.value(QStringLiteral("type")).toString();
        const VarDataType type = VarModel::stringToDataType(typeName);
        QVariant value;
        QString errorCode;
        if (!current.exists) {
            result =
                makeToolError(QStringLiteral("Global variable was not found"), QStringLiteral("VARIABLE_NOT_FOUND"));
        } else if (!isAgentVariableType(type)) {
            result = makeToolError(QStringLiteral("Global variable type is not supported by Agent tools"),
                                   QStringLiteral("UNSUPPORTED_TYPE"));
        } else if (!jsonValueToVariableValue(type, params.value(QStringLiteral("value")), value, errorCode)) {
            result = makeToolError(QStringLiteral("Value does not match the global variable type"), errorCode);
        } else {
            GlobalVariableSnapshot updated;
            if (!GlobalVarManager::instance().trySetUserVariable(name, value, variableSnapshot, &updated, &errorCode)) {
                result = makeToolError(QStringLiteral("Global variable could not be updated"), errorCode);
            } else {
                result = variableDto(updated, true);
                result.insert(QStringLiteral("status"), QStringLiteral("updated"));
            }
        }
    } else if (toolName == QLatin1String("remove_global_variable")) {
        const QString name = params.value(QStringLiteral("name")).toString().trimmed();
        QString errorCode;
        const GlobalVariableSnapshot current = GlobalVarManager::instance().userVariableSnapshot(name);
        if (current.exists && !isAgentVariableType(current.type)) {
            result = makeToolError(QStringLiteral("Global variable type is not supported by Agent tools"),
                                   QStringLiteral("UNSUPPORTED_TYPE"));
        } else if (!GlobalVarManager::instance().tryRemoveUserVariable(name, variableSnapshot, &errorCode)) {
            result = makeToolError(QStringLiteral("Global variable could not be removed"), errorCode);
        } else {
            result = QJsonObject{{QStringLiteral("status"), QStringLiteral("removed")}, {QStringLiteral("name"), name}};
        }
    } else if (toolName == "sam_predict")
        result = samPredict(params);
    else if (toolName == "sam_annotate")
        result = samAnnotate(params);
    else if (toolName == "get_annotation_session")
        result = getAnnotationSession(params);
    else if (toolName == "export_annotation_session")
        result = AnnotationSessionExport::execute(params, annotationExportSnapshot);
    else if (toolName == "transform_annotation_session")
        result = AnnotationSessionTransform::execute(params, annotationTransformSnapshot);
    else if (toolName == QLatin1String("validate_workflow"))
        result = validateWorkflow(params);
    else if (toolName == QLatin1String("get_node_runtime_outputs"))
        result = getNodeRuntimeOutputs(params);
    else if (toolName == QLatin1String("get_execution_logs"))
        result = getExecutionLogs(params);
    else if (toolName == QLatin1String("tune_node_and_verify"))
        result = tuneNodeAndVerify(params);
    else if (toolName == QLatin1String("tune_node_with_rollback"))
        result = tuneNodeWithRollback(params);
    else if (toolName == QLatin1String("analyze_image_region"))
        result = analyzeImageRegion(params);
    else if (toolName == QLatin1String("preview_parameter_sweep"))
        result = previewParameterSweep(params);
    else if (toolName == QLatin1String("capture_viewport_image"))
        result = captureViewportImage(params);
    else if (toolName == QLatin1String("export_node_output"))
        result = exportNodeOutput(params);
    else if (toolName == QLatin1String("inspect_viewport_or_port"))
        result = inspectViewportOrPort(params);
    else if (toolName == QLatin1String("search_tools"))
        result = searchTools(params);
    else if (toolName == QLatin1String("find_plugins_by_port"))
        result = findPluginsByPort(params);
    else if (toolName == QLatin1String("update_plan"))
        result = updatePlan(params);
    else if (toolName == QLatin1String("search_memory"))
        result = searchMemory(params);
    else if (toolName == QLatin1String("remember_rule"))
        result = rememberRule(params);
    else if (toolName == QLatin1String("forget_memory"))
        result = forgetMemory(params);
    else if (toolName == QLatin1String("promote_memory"))
        result = promoteMemory(params);
    else {
        QString err = QString("Tool not yet implemented: %1").arg(toolName);
        emit toolError(toolName, err);
        return makeToolError(err, QStringLiteral("UNKNOWN_TOOL"));
    }

    // Phase 2（后编辑覆写追踪）：Agent 成功写参后登记最近参数值，供用户在检查器覆写并跑通时自动识别纠错。
    if (!result.contains(QStringLiteral("error")) && !result.value(QStringLiteral("parametersRolledBack")).toBool()) {
        if (Project* proj = ProjectManager::instance().currentProject()) {
            if (toolName == QLatin1String("set_module_params")) {
                const QString idOrName = params.value(QStringLiteral("instanceId")).toString();
                const QJsonObject values = params.value(QStringLiteral("values")).toObject();
                if (!idOrName.isEmpty() && !values.isEmpty()) {
                    ModuleInstance inst;
                    if (resolveProjectModule(proj, idOrName, &inst))
                        AgentMemoryStore::recordAgentParamEdit(proj, inst.id, inst.moduleId, values);
                }
            } else if (toolName == QLatin1String("set_param")) {
                const QString idOrName = params.value(QStringLiteral("instanceId")).toString();
                const QString key = params.value(QStringLiteral("key")).toString();
                if (!idOrName.isEmpty() && !key.isEmpty()) {
                    ModuleInstance inst;
                    if (resolveProjectModule(proj, idOrName, &inst))
                        AgentMemoryStore::recordAgentParamEdit(
                            proj, inst.id, inst.moduleId, QJsonObject{{key, params.value(QStringLiteral("value"))}});
                }
            } else if (toolName == QLatin1String("tune_node_with_rollback") &&
                       result.value(QStringLiteral("applied")).toInt() > 0) {
                const QString nodeName = params.value(QStringLiteral("nodeName")).toString();
                const QJsonObject patch = params.value(QStringLiteral("parameters")).toObject();
                if (!nodeName.isEmpty() && !patch.isEmpty()) {
                    ModuleInstance inst;
                    if (resolveProjectModule(proj, nodeName, &inst))
                        AgentMemoryStore::recordAgentParamEdit(proj, inst.id, inst.moduleId, patch);
                }
            }
        }
    }

    if (toolName == QLatin1String("create_project") || toolName == QLatin1String("open_project") ||
        toolName == QLatin1String("add_module") || toolName == QLatin1String("remove_module") ||
        toolName == QLatin1String("move_module") || toolName == QLatin1String("set_module_position") ||
        toolName == QLatin1String("rename_module") || toolName == QLatin1String("set_module_enabled") ||
        toolName == QLatin1String("set_breakpoint") || toolName == QLatin1String("set_module_note") ||
        toolName == QLatin1String("set_param") || toolName == QLatin1String("set_module_params") ||
        toolName == QLatin1String("reset_module_params") || toolName == QLatin1String("connect_modules") ||
        toolName == QLatin1String("disconnect_modules") || toolName == QLatin1String("create_flow") ||
        toolName == QLatin1String("set_active_flow"))
        m_engineProjectDirty = true;
    emit toolExecuted(toolName, result);
    return result;
}

QJsonObject AgentActor::importDataSource(const QJsonObject& params, const QJsonObject& confirmedSnapshot,
                                         const QString& callId) {
    if (QThread::currentThread() != thread())
        return makeToolError(QStringLiteral("Data source import must run on the Agent owner thread"),
                             QStringLiteral("THREAD_AFFINITY"));

    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError(QStringLiteral("No project is open"), QStringLiteral("NO_PROJECT"));
    if (QThread::currentThread() != project->thread())
        return makeToolError(QStringLiteral("Project access must run on its owner thread"),
                             QStringLiteral("THREAD_AFFINITY"));

    const QString inputPath = params.value(QStringLiteral("path")).toString();
    if (inputPath.trimmed().isEmpty() || inputPath != inputPath.trimmed() ||
        inputPath.contains(QStringLiteral("://")) || inputPath.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
        return makeToolError(QStringLiteral("path must be a local file path"), QStringLiteral("INVALID_PATH"));
    const QFileInfo inputInfo(inputPath);
    if (!inputInfo.exists())
        return makeToolError(QStringLiteral("Data source file does not exist"), QStringLiteral("FILE_NOT_FOUND"));
    if (!inputInfo.isFile())
        return makeToolError(QStringLiteral("Data source path is not a regular file"), QStringLiteral("INVALID_PATH"));
    const QString canonicalPath = inputInfo.canonicalFilePath();
    if (canonicalPath.isEmpty())
        return makeToolError(QStringLiteral("Data source path cannot be canonicalized"),
                             QStringLiteral("INVALID_PATH"));

    if (callId.isEmpty() || confirmedSnapshot.value(QStringLiteral("callId")).toString() != callId ||
        confirmedSnapshot.isEmpty())
        return makeToolError(QStringLiteral("A per-call confirmation snapshot is required"),
                             QStringLiteral("CONFIRMATION_SNAPSHOT_MISSING"));
    const QJsonObject initialFileSnapshot = dataSourceFileSnapshot(inputPath);
    if (!initialFileSnapshot.value(QStringLiteral("readable")).toBool())
        return makeToolError(QStringLiteral("Data source file is not readable"), QStringLiteral("FILE_UNREADABLE"));
    if (!initialFileSnapshot.value(QStringLiteral("fileIdentityAvailable")).toBool())
        return makeToolError(QStringLiteral("Stable data source file identity is unavailable"),
                             QStringLiteral("FILE_IDENTITY_UNAVAILABLE"));
    if (!sameDataSourceFileSnapshot(confirmedSnapshot, initialFileSnapshot))
        return makeToolError(QStringLiteral("Data source file changed after confirmation"),
                             QStringLiteral("DATA_SOURCE_FILE_CHANGED"));

    const QString extension = QFileInfo(canonicalPath).suffix().toLower();
    const bool imageType = extension == QLatin1String("png") || extension == QLatin1String("jpg") ||
                           extension == QLatin1String("jpeg") || extension == QLatin1String("bmp");
    const bool plyType = extension == QLatin1String("ply");
    const bool tiffType = extension == QLatin1String("tif") || extension == QLatin1String("tiff");
    if (!imageType && !plyType && !tiffType)
        return makeToolError(QStringLiteral("Unsupported data source file format"),
                             QStringLiteral("UNSUPPORTED_FORMAT"));

    QString type = imageType ? QStringLiteral("image") : QStringLiteral("pointcloud");
    QVariantMap metadata;
    metadata.insert(QStringLiteral("fileSize"), initialFileSnapshot.value(QStringLiteral("byteCount")).toVariant());
    if (imageType) {
        QImageReader reader(canonicalPath);
        reader.setAutoTransform(true);
        const QImage decoded = reader.read();
        if (decoded.isNull())
            return makeToolError(QStringLiteral("Image file could not be fully decoded: %1").arg(reader.errorString()),
                                 QStringLiteral("INVALID_IMAGE"));
        metadata.insert(QStringLiteral("width"), decoded.width());
        metadata.insert(QStringLiteral("height"), decoded.height());
    } else {
        PointCloudData cloud;
        QString error;
        const bool loaded =
            plyType ? PlyLoader::load(canonicalPath, cloud, error) : TiffLoader::load(canonicalPath, cloud, error);
        if (!loaded)
            return makeToolError(QStringLiteral("Point cloud file could not be fully decoded: %1").arg(error),
                                 QStringLiteral("INVALID_POINT_CLOUD"));
        metadata.insert(QStringLiteral("pointCount"), static_cast<qint64>(cloud.size()));
    }

    DataSource source;
    source.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    source.name = QFileInfo(canonicalPath).fileName();
    source.filePath = canonicalPath;
    source.type = type;
    source.metadata = metadata;
    source.importTime = QDateTime::currentMSecsSinceEpoch();

    const qint64 approvedProjectIdentity =
        confirmedSnapshot.value(QStringLiteral("projectRuntimeIdentity")).toVariant().toLongLong();
    const qint64 approvedGeneration =
        confirmedSnapshot.value(QStringLiteral("dataSourceGeneration")).toVariant().toLongLong();
    const QString approvedFingerprint = confirmedSnapshot.value(QStringLiteral("projectFingerprint")).toString();
    const QJsonObject approvedProjectBaseline = confirmedSnapshot.value(QStringLiteral("projectBaseline")).toObject();
    const bool approvedProjectDirty = confirmedSnapshot.value(QStringLiteral("projectDirty")).toBool();
    const QString currentFingerprint = QString::fromLatin1(dataSourceImportProjectFingerprint(project->toJson()));
    if (approvedProjectIdentity == 0 || approvedGeneration < 0 || approvedFingerprint.isEmpty() ||
        approvedProjectBaseline.isEmpty() ||
        QString::fromLatin1(dataSourceImportProjectFingerprint(approvedProjectBaseline)) != approvedFingerprint)
        return makeToolError(QStringLiteral("Project was not present when the operation was confirmed"),
                             QStringLiteral("CONFIRMATION_EXPIRED"));
    if (approvedProjectIdentity != static_cast<qint64>(project->runtimeIdentity()) ||
        approvedGeneration != static_cast<qint64>(project->dataSourceCollectionGeneration()) ||
        approvedFingerprint != currentFingerprint || project->isModified() != approvedProjectDirty)
        return makeToolError(QStringLiteral("Project or data source collection changed after confirmation"),
                             QStringLiteral("CONFIRMATION_EXPIRED"));

    QString rejectionCode;
    QString rejectionMessage;
    QString existingId;
    QString existingType;
    const RunEngine::ProjectMutationResult mutation = RunEngine::instance().withProjectMutationLease([&]() {
        if (QThread::currentThread() != project->thread()) {
            rejectionCode = QStringLiteral("THREAD_AFFINITY");
            rejectionMessage = QStringLiteral("Project mutation must run on its owner thread");
            return false;
        }
        if (ProjectManager::instance().currentProject() != project ||
            static_cast<qint64>(project->runtimeIdentity()) != approvedProjectIdentity ||
            static_cast<qint64>(project->dataSourceCollectionGeneration()) != approvedGeneration ||
            QString::fromLatin1(dataSourceImportProjectFingerprint(project->toJson())) != approvedFingerprint ||
            project->isModified() != approvedProjectDirty) {
            rejectionCode = QStringLiteral("CONFIRMATION_EXPIRED");
            rejectionMessage = QStringLiteral("Project or data source collection changed before commit");
            return false;
        }
        const QJsonObject commitFileSnapshot = dataSourceFileSnapshot(inputPath);
        if (!sameDataSourceFileSnapshot(confirmedSnapshot, commitFileSnapshot)) {
            rejectionCode = QStringLiteral("DATA_SOURCE_FILE_CHANGED");
            rejectionMessage = QStringLiteral("Data source file changed before commit");
            return false;
        }

        int pathMatches = 0;
        for (const DataSource& existing : project->dataSources()) {
            if (QFileInfo(existing.filePath).canonicalFilePath() == canonicalPath) {
                ++pathMatches;
                existingId = existing.id;
                existingType = existing.type;
            }
        }
        if (pathMatches > 1) {
            rejectionCode = QStringLiteral("DATA_SOURCE_PATH_AMBIGUOUS");
            rejectionMessage = QStringLiteral("More than one project reference points to this file");
            return false;
        }
        if (pathMatches == 1) {
            rejectionCode = QStringLiteral("ALREADY_IMPORTED");
            return false;
        }

        project->addDataSource(source);
        return true;
    });

    if (mutation == RunEngine::ProjectMutationResult::Busy)
        return makeToolError(QStringLiteral("Project is busy with flow execution or maintenance"),
                             QStringLiteral("ENGINE_BUSY"));
    if (mutation == RunEngine::ProjectMutationResult::Rejected) {
        if (rejectionCode == QLatin1String("ALREADY_IMPORTED"))
            return QJsonObject{{QStringLiteral("status"), QStringLiteral("already_imported")},
                               {QStringLiteral("dataSourceId"), existingId},
                               {QStringLiteral("type"), existingType},
                               {QStringLiteral("filePath"), canonicalPath}};
        return makeToolError(rejectionMessage.isEmpty() ? QStringLiteral("Data source could not be registered")
                                                        : rejectionMessage,
                             rejectionCode.isEmpty() ? QStringLiteral("DATA_SOURCE_IMPORT_FAILED") : rejectionCode);
    }
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("imported")},
                       {QStringLiteral("dataSourceId"), source.id},
                       {QStringLiteral("type"), source.type},
                       {QStringLiteral("filePath"), source.filePath}};
}

QJsonObject AgentActor::flowSelectorPreflight(const QString& toolName, const QJsonObject& params) const {
    if (toolName == QLatin1String("export_annotation_session"))
        return AnnotationSessionExport::preflight(params);
    if (toolName == QLatin1String("transform_annotation_session"))
        return AnnotationSessionTransform::preflight(params);
    if (toolName == QLatin1String("resume_flow") && RunEngine::instance().isPaused()) {
        const RunResumeSnapshot snapshot = RunEngine::instance().resumeSnapshot();
        Project* currentProject = ProjectManager::instance().currentProject();
        if (snapshot.runId.isEmpty() || snapshot.project != currentProject ||
            snapshot.projectFingerprint != projectFingerprint(currentProject))
            return makeToolError(QStringLiteral("Paused flow configuration differs from the current project"),
                                 QStringLiteral("FLOW_CONFIGURATION_CHANGED"));
    }

    if (toolName == QLatin1String("discover_cameras")) {
        const QString invalid = validationError(toolName, params);
        if (!invalid.isEmpty())
            return makeToolValidationError(toolName, invalid);
        const QJsonObject targets = CameraManager::instance().cameraDiscoveryTargets();
        if (targets.value(QStringLiteral("status")).toString() != QLatin1String("success"))
            return makeToolError(QStringLiteral("Camera discovery targets could not be read"),
                                 targets.value(QStringLiteral("errorCode")).toString());
        if (targets.value(QStringLiteral("registryGeneration")).toString() !=
            params.value(QStringLiteral("registryGeneration")).toString())
            return makeToolError(QStringLiteral("Camera plugin registry changed; query targets again"),
                                 QStringLiteral("CAMERA_TARGET_CHANGED"));
        QStringList currentAsync;
        for (const QJsonValue& value : targets.value(QStringLiteral("asyncPluginIds")).toArray())
            currentAsync.append(value.toString());
        QStringList currentUnsupported;
        for (const QJsonValue& value : targets.value(QStringLiteral("unsupportedPluginIds")).toArray())
            currentUnsupported.append(value.toString());
        QStringList requestedPlugins;
        for (const QJsonValue& value : params.value(QStringLiteral("pluginIds")).toArray())
            requestedPlugins.append(value.toString());
        if (currentAsync.isEmpty() || requestedPlugins.isEmpty())
            return makeToolError(QStringLiteral("No registered camera plugin supports asynchronous discovery"),
                                 QStringLiteral("CAMERA_DISCOVERY_ASYNC_UNSUPPORTED"));
        const bool legacyOnly =
            std::all_of(requestedPlugins.cbegin(), requestedPlugins.cend(),
                        [&currentUnsupported](const QString& id) { return currentUnsupported.contains(id); });
        if (legacyOnly)
            return makeToolError(QStringLiteral("The requested camera plugins do not support asynchronous discovery"),
                                 QStringLiteral("CAMERA_DISCOVERY_ASYNC_UNSUPPORTED"));
        if (targets.value(QStringLiteral("asyncPluginIds")).toArray() !=
                params.value(QStringLiteral("pluginIds")).toArray() ||
            targets.value(QStringLiteral("unsupportedPluginIds")).toArray() !=
                params.value(QStringLiteral("unsupportedPluginIds")).toArray())
            return makeToolError(QStringLiteral("Camera plugin registry changed; query targets again"),
                                 QStringLiteral("CAMERA_TARGET_CHANGED"));
        return {};
    }
    static const QStringList selectorTools{QStringLiteral("run_flow"),       QStringLiteral("validate_flow"),
                                           QStringLiteral("get_flow_state"), QStringLiteral("step_once"),
                                           QStringLiteral("resume_flow"),    QStringLiteral("reset_step")};
    if (!selectorTools.contains(toolName))
        return {};

    if (params.contains(QStringLiteral("flowId"))) {
        const QString flowId = params.value(QStringLiteral("flowId")).toString().trimmed();
        if (flowId.isEmpty())
            return makeToolError(QStringLiteral("Invalid string parameter: flowId"), QStringLiteral("INVALID_PARAM"));
        return QJsonObject{{QStringLiteral("status"), QStringLiteral("unavailable")},
                           {QStringLiteral("error"), QStringLiteral("Flow selection by flowId is not supported")},
                           {QStringLiteral("errorCode"), QStringLiteral("FLOW_UNAVAILABLE")},
                           {QStringLiteral("retryable"), false},
                           {QStringLiteral("flowId"), flowId},
                           {QStringLiteral("flowSwitchSupported"), false}};
    }

    if (toolName == QLatin1String("run_flow")) {
        const QString mode = params.value(QStringLiteral("mode")).toString(QStringLiteral("once"));
        const QJsonValue maxCycles = params.value(QStringLiteral("maxCycles"));
        if (mode == QLatin1String("cycle")) {
            const double value = maxCycles.toDouble(-1.0);
            if (!maxCycles.isDouble() || std::floor(value) != value || value < 1 || value > kMaxAgentCycleIterations)
                return makeToolError(QStringLiteral("cycle mode requires integer maxCycles in the range 1..10"),
                                     maxCycles.isUndefined() ? QStringLiteral("MISSING_PARAM")
                                                             : QStringLiteral("INVALID_PARAM"));
        } else if (!maxCycles.isUndefined()) {
            return makeToolError(QStringLiteral("maxCycles is only valid for cycle mode"),
                                 QStringLiteral("INVALID_PARAM"));
        }
    }

    static const QStringList executionTools{QStringLiteral("run_flow"), QStringLiteral("step_once"),
                                            QStringLiteral("resume_flow")};
    if (executionTools.contains(toolName)) {
        const Project* project = ProjectManager::instance().currentProject();
        if (project) {
            const PluginManager& plugins = PluginManager::instance();
            for (const ModuleInstance& instance : project->modules()) {
                if (plugins.pluginInfo(instance.moduleId).id != QLatin1String("com.deeplux.plugin.grabimage"))
                    continue;
                const QString source = instance.params.value(QStringLiteral("grabSource")).toString("Camera");
                const QString cameraId = instance.params.value(QStringLiteral("cameraId")).toString().trimmed();
                if ((source.isEmpty() || source == QLatin1String("Camera")) && cameraId.isEmpty())
                    return makeToolError(
                        QStringLiteral("Agent camera capture requires an explicit GrabImage cameraId; implicit camera "
                                       "discovery/connection and OpenCV index fallback are not allowed"),
                        QStringLiteral("MISSING_PARAM"));
            }
        }
    }

    return {};
}

QJsonObject AgentActor::executeTools(const QList<QPair<QString, QJsonObject>>& tools, const QString& macroName) {
    // 兼容入口：为无 callId 的旧调用方生成稳定占位 id
    QList<ToolInvocation> invocations;
    invocations.reserve(tools.size());
    for (int i = 0; i < tools.size(); ++i)
        invocations.append({QStringLiteral("auto_%1").arg(i), tools[i].first, tools[i].second});
    return executeTools(invocations, macroName);
}

QJsonObject AgentActor::executeTools(const QList<QPair<QString, QJsonObject>>& tools, const QString& macroName,
                                     const BatchGate& gate) {
    if (!gate)
        return executeTools(tools, macroName);
    QList<QPair<QString, QJsonObject>> allowed;
    int blockedAt = -1;
    QString blockedCode;
    for (int i = 0; i < tools.size(); ++i) {
        const QString code = gate(i, tools[i].first, tools[i].second);
        if (!code.isEmpty()) {
            blockedAt = i;
            blockedCode = code;
            break;
        }
        allowed.append(tools[i]);
    }
    QJsonObject allowedBatch;
    if (!allowed.isEmpty())
        allowedBatch = executeTools(allowed, macroName);
    QJsonArray results = allowedBatch.value(QStringLiteral("results")).toArray();
    const bool prefixFailed =
        allowedBatch.value(QStringLiteral("status")).toString() == QLatin1String("partial_failed");
    int executed = allowedBatch.value(QStringLiteral("executed")).toInt();
    QString failedTool = allowedBatch.value(QStringLiteral("failedTool")).toString();
    QString failedCallId = allowedBatch.value(QStringLiteral("failedCallId")).toString();
    QString error = allowedBatch.value(QStringLiteral("error")).toString();
    QString errorCode = allowedBatch.value(QStringLiteral("errorCode")).toString();
    const int firstSkipped = prefixFailed ? allowed.size() : (blockedAt >= 0 ? blockedAt + 1 : tools.size());
    if (!prefixFailed && blockedAt >= 0) {
        failedTool = tools[blockedAt].first;
        failedCallId = QStringLiteral("auto_%1").arg(blockedAt);
        error = QStringLiteral("Tool blocked by the current execution gate");
        errorCode = blockedCode;
        results.append(QJsonObject{{QStringLiteral("callId"), failedCallId},
                                   {QStringLiteral("tool"), failedTool},
                                   {QStringLiteral("executed"), false},
                                   {QStringLiteral("result"), makeToolError(error, errorCode)}});
    }
    for (int i = firstSkipped; i < tools.size(); ++i) {
        const QString callId = QStringLiteral("auto_%1").arg(i);
        results.append(
            QJsonObject{{QStringLiteral("callId"), callId},
                        {QStringLiteral("tool"), tools[i].first},
                        {QStringLiteral("executed"), false},
                        {QStringLiteral("result"),
                         makeSkippedToolError(tools[i].first, QStringLiteral("Batch stopped after previous error"),
                                              failedCallId)}});
    }
    const bool failed = prefixFailed || blockedAt >= 0;
    if (!failed)
        return QJsonObject{{QStringLiteral("status"), QStringLiteral("completed")},
                           {QStringLiteral("executed"), executed},
                           {QStringLiteral("results"), results}};
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("partial_failed")},
                       {QStringLiteral("executed"), executed},
                       {QStringLiteral("results"), results},
                       {QStringLiteral("failedTool"), failedTool},
                       {QStringLiteral("failedCallId"), failedCallId},
                       {QStringLiteral("error"), error},
                       {QStringLiteral("errorCode"), errorCode},
                       {QStringLiteral("retryable"), false}};
}

QJsonObject AgentActor::executeTools(const QList<ToolInvocation>& tools, const QString& macroName) {
    if (tools.isEmpty())
        return makeToolError("No tools to execute", QStringLiteral("MISSING_PARAM"));

    // 阶段1 §7：参数校验失败也保留全部原始 callId——违规项带自身错误码，
    // 其余项补 SKIPPED_DUE_TO_PREVIOUS_ERROR；批次在执行前整体拒绝，零副作用
    for (int i = 0; i < tools.size(); ++i) {
        const QString invalid = validationError(tools[i].tool, tools[i].params);
        if (invalid.isEmpty())
            continue;
        QJsonArray results;
        for (int j = 0; j < tools.size(); ++j) {
            QJsonObject entry{{"callId", tools[j].callId}, {"tool", tools[j].tool}, {"executed", false}};
            entry["result"] =
                (j == i) ? makeToolValidationError(tools[j].tool, invalid)
                         : makeSkippedToolError(tools[j].tool,
                                                QStringLiteral("Batch rejected before execution: validation failed "
                                                               "for call %1")
                                                    .arg(tools[i].callId),
                                                tools[i].callId);
            results.append(entry);
        }
        return QJsonObject{{"status", QStringLiteral("partial_failed")},
                           {"executed", 0},
                           {"failedTool", tools[i].tool},
                           {"failedCallId", tools[i].callId},
                           {"error", invalid},
                           {"errorCode", validationErrorCode(invalid)},
                           {"retryable", false},
                           {"results", results}};
    }

    QMap<QString, int> cameraParameterWrites;
    for (int i = 0; i < tools.size(); ++i) {
        if (tools.at(i).tool != QLatin1String("set_camera_parameter"))
            continue;
        const QString deviceId = tools.at(i).params.value(QStringLiteral("deviceId")).toString();
        if (!cameraParameterWrites.contains(deviceId)) {
            cameraParameterWrites.insert(deviceId, i);
            continue;
        }
        QJsonArray rejectedResults;
        for (int j = 0; j < tools.size(); ++j) {
            QJsonObject entry{{QStringLiteral("callId"), tools.at(j).callId},
                              {QStringLiteral("tool"), tools.at(j).tool},
                              {QStringLiteral("executed"), false}};
            const QJsonObject result =
                j == i ? makeToolError(QStringLiteral("Only one camera parameter write per device is allowed in a "
                                                      "tool batch"),
                                       QStringLiteral("CAMERA_OPERATION_BATCH_CONFLICT"))
                       : makeSkippedToolError(tools.at(j).tool,
                                              QStringLiteral("Batch rejected before execution: duplicate camera "
                                                             "parameter target"),
                                              tools.at(i).callId);
            entry.insert(QStringLiteral("result"), result);
            rejectedResults.append(entry);
        }
        return QJsonObject{{QStringLiteral("status"), QStringLiteral("partial_failed")},
                           {QStringLiteral("executed"), 0},
                           {QStringLiteral("failedTool"), tools.at(i).tool},
                           {QStringLiteral("failedCallId"), tools.at(i).callId},
                           {QStringLiteral("error"), QStringLiteral("Duplicate camera parameter target")},
                           {QStringLiteral("errorCode"), QStringLiteral("CAMERA_OPERATION_BATCH_CONFLICT")},
                           {QStringLiteral("retryable"), false},
                           {QStringLiteral("results"), rejectedResults}};
    }

    for (int i = 0; i < tools.size(); ++i) {
        const QJsonObject selectorError = flowSelectorPreflight(tools[i].tool, tools[i].params);
        if (selectorError.isEmpty())
            continue;
        QJsonArray results;
        for (int j = 0; j < tools.size(); ++j) {
            QJsonObject entry{{QStringLiteral("callId"), tools[j].callId},
                              {QStringLiteral("tool"), tools[j].tool},
                              {QStringLiteral("executed"), false}};
            entry[QStringLiteral("result")] =
                (j == i) ? selectorError
                         : makeSkippedToolError(tools[j].tool,
                                                QStringLiteral("Batch rejected before execution: flow selector is not "
                                                               "available for call %1")
                                                    .arg(tools[i].callId),
                                                tools[i].callId);
            results.append(entry);
        }
        return QJsonObject{{QStringLiteral("status"), QStringLiteral("partial_failed")},
                           {QStringLiteral("executed"), 0},
                           {QStringLiteral("failedTool"), tools[i].tool},
                           {QStringLiteral("failedCallId"), tools[i].callId},
                           {QStringLiteral("error"), selectorError.value(QStringLiteral("error"))},
                           {QStringLiteral("errorCode"), selectorError.value(QStringLiteral("errorCode"))},
                           {QStringLiteral("retryable"), false},
                           {QStringLiteral("results"), results}};
    }
    QJsonArray results;
    int executed = 0;
    bool failed = false;
    QString failedTool;
    QString failedCallId;
    QString error;
    QString errorCode;
    Q_ASSERT(!m_batchUndoMacroOpen);
    m_batchUndoMacroName = macroName;
    m_batchUndoMacroEligible = false;
    QJsonObject chainedImportProjectSnapshot;
    for (int i = 0; i < tools.size(); ++i) {
        ToolInvocation invocation = tools[i];
        if (failed) {
            // 阶段1 §7：遇错停止后，为每个未执行的原始 call 补一个结果（零副作用）
            QJsonObject entry{{"callId", invocation.callId}, {"tool", invocation.tool}, {"executed", false}};
            entry["result"] = makeSkippedToolError(invocation.tool,
                                                   QStringLiteral("Batch stopped after previous error"), failedCallId);
            results.append(entry);
            continue;
        }
        const bool switchesProject =
            invocation.tool == QStringLiteral("create_project") || invocation.tool == QStringLiteral("open_project");
        const bool isUndoBarrierTool = invocation.tool == QStringLiteral("save_project") ||
                                       invocation.tool == QStringLiteral("run_flow") ||
                                       invocation.tool == QStringLiteral("step_once");
        // Position commands can expire independently across GUI/Agent edits. Keep them out
        // of mixed macros so a stale no-op cannot partially undo sibling tool calls.
        const bool isolatesPositionUndo = invocation.tool == QStringLiteral("set_module_position");
        // Parameter commands have per-key expiry and must never partially undo a mixed macro.
        const bool isolatesParameterUndo = invocation.tool == QStringLiteral("set_param") ||
                                           invocation.tool == QStringLiteral("set_module_params") ||
                                           invocation.tool == QStringLiteral("reset_module_params");
        // Runtime-field commands can expire independently after a GUI edit, so they cannot
        // share a macro with sibling calls that would otherwise be partially undone.
        const bool isolatesRuntimeFieldUndo = invocation.tool == QStringLiteral("set_module_note") ||
                                              invocation.tool == QStringLiteral("set_module_enabled") ||
                                              invocation.tool == QStringLiteral("set_breakpoint");
        // Module order commands can expire after an external reorder and must stay independent too.
        const bool isolatesModuleOrderUndo = invocation.tool == QStringLiteral("move_module");
        if ((switchesProject || isolatesPositionUndo || isolatesParameterUndo || isolatesRuntimeFieldUndo ||
             isolatesModuleOrderUndo || isUndoBarrierTool) &&
            m_batchUndoMacroOpen) {
            m_undoStack->endMacro();
            m_batchUndoMacroOpen = false;
        }
        m_batchUndoMacroEligible = !switchesProject && !isolatesPositionUndo && !isolatesParameterUndo &&
                                   !isolatesRuntimeFieldUndo && !isolatesModuleOrderUndo && !isUndoBarrierTool;
        if (invocation.tool == QLatin1String("import_data_source") && !chainedImportProjectSnapshot.isEmpty() &&
            invocation.dataSourceImportSnapshot.value(QStringLiteral("projectRuntimeIdentity")) ==
                chainedImportProjectSnapshot.value(QStringLiteral("projectRuntimeIdentity"))) {
            invocation.dataSourceImportSnapshot.insert(
                QStringLiteral("projectFingerprint"),
                chainedImportProjectSnapshot.value(QStringLiteral("projectFingerprint")));
            invocation.dataSourceImportSnapshot.insert(
                QStringLiteral("dataSourceGeneration"),
                chainedImportProjectSnapshot.value(QStringLiteral("dataSourceGeneration")));
            invocation.dataSourceImportSnapshot.insert(
                QStringLiteral("projectBaseline"),
                chainedImportProjectSnapshot.value(QStringLiteral("projectBaseline")));
            invocation.dataSourceImportSnapshot.insert(
                QStringLiteral("projectDirty"), chainedImportProjectSnapshot.value(QStringLiteral("projectDirty")));
        }
        QJsonObject result =
            executeToolWithCameraTarget(invocation.tool, invocation.params, invocation.cameraTargetSnapshot,
                                        invocation.folderDeleteTargetAuthorization, invocation.variableSnapshot,
                                        invocation.dataSourceImportSnapshot, invocation.callId,
                                        invocation.annotationExportSnapshot, invocation.annotationTransformSnapshot);
        m_batchUndoMacroEligible = false;
        if (invocation.tool == QLatin1String("import_data_source") && !result.contains(QStringLiteral("error")) &&
            (result.value(QStringLiteral("status")) == QLatin1String("imported") ||
             result.value(QStringLiteral("status")) == QLatin1String("already_imported"))) {
            Project* currentProject = ProjectManager::instance().currentProject();
            if (currentProject) {
                QJsonObject expectedProject =
                    invocation.dataSourceImportSnapshot.value(QStringLiteral("projectBaseline")).toObject();
                qint64 expectedGeneration =
                    invocation.dataSourceImportSnapshot.value(QStringLiteral("dataSourceGeneration"))
                        .toVariant()
                        .toLongLong();
                bool expectedDirty = invocation.dataSourceImportSnapshot.value(QStringLiteral("projectDirty")).toBool();
                if (result.value(QStringLiteral("status")) == QLatin1String("imported")) {
                    const QString dataSourceId = result.value(QStringLiteral("dataSourceId")).toString();
                    const std::optional<DataSource> added = currentProject->findDataSource(dataSourceId);
                    if (added) {
                        QJsonObject resources = expectedProject.value(QStringLiteral("resources")).toObject();
                        QJsonArray expectedSources = resources.value(QStringLiteral("dataSources")).toArray();
                        expectedSources.append(added->toJson());
                        resources.insert(QStringLiteral("dataSources"), expectedSources);
                        expectedProject.insert(QStringLiteral("resources"), resources);
                        ++expectedGeneration;
                        expectedDirty = true;
                    } else {
                        expectedProject = {};
                    }
                }
                if (!expectedProject.isEmpty()) {
                    chainedImportProjectSnapshot = QJsonObject{
                        {QStringLiteral("projectRuntimeIdentity"),
                         invocation.dataSourceImportSnapshot.value(QStringLiteral("projectRuntimeIdentity"))},
                        {QStringLiteral("projectFingerprint"),
                         QString::fromLatin1(dataSourceImportProjectFingerprint(expectedProject))},
                        {QStringLiteral("dataSourceGeneration"), expectedGeneration},
                        {QStringLiteral("projectBaseline"), expectedProject},
                        {QStringLiteral("projectDirty"), expectedDirty}};
                } else {
                    chainedImportProjectSnapshot = {};
                }
            }
        }
        QJsonObject entry;
        entry["callId"] = invocation.callId;
        entry["tool"] = invocation.tool;
        entry["executed"] = true;
        entry["result"] = result;
        results.append(entry);
        if (result.contains("error")) {
            failed = true;
            failedTool = invocation.tool;
            failedCallId = invocation.callId;
            error = result["error"].toString();
            errorCode = result.value("errorCode").toString();
        } else {
            ++executed;
            if (switchesProject) {
                failed = true;
                failedTool = invocation.tool;
                failedCallId = invocation.callId;
                error = QStringLiteral("Project switched; replan against the new project");
                errorCode = QStringLiteral("PROJECT_SWITCHED");
            }
        }
    }
    if (m_batchUndoMacroOpen) {
        m_undoStack->endMacro();
        m_batchUndoMacroOpen = false;
    }
    m_batchUndoMacroEligible = false;
    m_batchUndoMacroName.clear();

    if (failed) {
        QJsonObject out{{"status", QStringLiteral("partial_failed")},
                        {"results", results},
                        {"executed", executed},
                        {"failedTool", failedTool},
                        {"failedCallId", failedCallId},
                        {"error", error}};
        if (!errorCode.isEmpty())
            out.insert(QStringLiteral("errorCode"), errorCode);
        out.insert(QStringLiteral("retryable"), false);
        return out;
    }
    return QJsonObject{{"status", "completed"}, {"results", results}, {"executed", executed}};
}

void AgentActor::pushUndoCommand(QUndoCommand* command) {
    if (m_batchUndoMacroEligible && !m_batchUndoMacroOpen) {
        m_undoStack->beginMacro(m_batchUndoMacroName);
        m_batchUndoMacroOpen = true;
    }
    m_undoStack->push(command);
}

} // namespace DeepLux

#include "AgentActor.h"
#include "AgentAuditLog.h"
#include "AgentBridge.h"
#include "AgentController.h"
#include "AgentMemoryStore.h"
#include "AgentObserver.h"
#include "AgentToolImage.h"
#include "AnnotationSessionExport.h"
#include "AnnotationSessionTransform.h"
#include "GuiEvent.h"
#include "ILLMClient.h"
#include "ToolSchema.h"
#include "common/Logger.h"
#include "device/CameraManager.h"
#include "engine/RunEngine.h"
#include "interface/IModule.h"
#include "manager/ConfigManager.h"
#include "manager/GlobalVarManager.h"
#include "manager/PluginManager.h"
#include "manager/ProjectManager.h"
#include "model/ImageData.h"
#include "model/Project.h"
#include "platform/PathUtils.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QPixmap>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QUndoStack>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#elif defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#endif

#include "AgentControllerInternal.h"

namespace DeepLux {

using namespace AgentControllerDetail;

void AgentController::onGuiEvent(const GuiEvent& event) {
    // Phase 2（隐式学习收敛点）：流程运行成功或工程保存时，将缓冲的用户检查器改参与近期 Agent 写参比对，
    // 自动沉淀 post_edit_override 纠正记忆；工程关闭时丢弃未验证的临时观察。
    if ((event.type == GuiEventType::RunFinished && event.details.value(QStringLiteral("success")).toBool()) ||
        event.type == GuiEventType::ProjectSaved) {
        AgentMemoryStore::onFlowVerified(ProjectManager::instance().currentProject());
    } else if (event.type == GuiEventType::ProjectClosed) {
        AgentMemoryStore::clearPendingObservations(ProjectManager::instance().currentProject());
    }
}

QJsonObject AgentController::handleToolCall(const QString& toolName, const QJsonObject& params) {
    if (state() != AgentState::Idle)
        return QJsonObject{{"error", QStringLiteral("Agent is busy processing another request")},
                           {"errorCode", QStringLiteral("ENGINE_BUSY")},
                           {"retryable", true}};
    if (!ToolSchema::instance().hasTool(toolName)) {
        QJsonObject result = m_actor->executeTool(toolName, params); // UNKNOWN_TOOL,零副作用
        takeElapsedMs(result);
        return result;
    }

    const QJsonObject strictParamError = preConfirmationParameterError(toolName, params);
    if (!strictParamError.isEmpty())
        return strictParamError;

    // 阶段1 §2（F08）：Bridge 路径与聊天路径共用同一权限判定
    switch (evaluateToolGate(toolName, params)) {
    case ToolGate::Deny: {
        const QJsonObject userPermissionError =
            m_actor ? m_actor->userPermissionPreflight(toolName, params) : QJsonObject();
        if (!userPermissionError.isEmpty())
            return userPermissionError;
        return QJsonObject{{"error", QStringLiteral("Permission denied: %1 mode does not allow '%2'")
                                         .arg(permissionLevelName(m_permissionLevel), toolName)},
                           {"errorCode", QStringLiteral("PERMISSION_DENIED")},
                           {"retryable", false}};
    }
    case ToolGate::RequireConfirmation: {
        QJsonObject selectorError = cameraCyclePreflight(toolName, params);
        if (selectorError.isEmpty())
            selectorError = cameraSessionPreflight(toolName);
        if (selectorError.isEmpty())
            selectorError = m_actor->flowSelectorPreflight(toolName, params);
        if (selectorError.isEmpty() && toolName == QLatin1String("edit_active_annotation_masks"))
            selectorError = executeDataSourceViewAction(QStringLiteral("__sam_mask_edit_preflight"), params);
        if (selectorError.isEmpty() && toolName == QLatin1String("edit_active_annotation_categories"))
            selectorError = executeDataSourceViewAction(QStringLiteral("__sam_category_edit_preflight"), params);
        if (selectorError.isEmpty() && toolName == QLatin1String("cancel_active_annotation_prompt"))
            selectorError = executeDataSourceViewAction(QStringLiteral("__sam_prompt_cancel_preflight"), params);
        if (selectorError.isEmpty() && toolName == QLatin1String("save_active_annotation_session"))
            selectorError = executeDataSourceViewAction(QStringLiteral("__sam_session_save_preflight"), params);
        if (selectorError.isEmpty() && toolName == QLatin1String("open_active_annotation_session"))
            selectorError = executeDataSourceViewAction(QStringLiteral("__sam_session_open_preflight"), params);
        if (selectorError.isEmpty())
            selectorError = unresolvedFileTargetPreflight(toolName);
        if (!selectorError.isEmpty()) {
            Logger::instance().warning(QStringLiteral("[ToolCall] %1 rejected: %2")
                                           .arg(toolName, selectorError.value(QStringLiteral("errorCode")).toString()),
                                       QStringLiteral("Agent"));
            AgentActionLogEntry entry;
            entry.timestamp = QDateTime::currentDateTime();
            entry.actor = QStringLiteral("Agent");
            entry.action = toolName;
            entry.params = compactAuditParams(toolName, params);
            entry.result = QStringLiteral("error");
            emit actionLogEntryAdded(entry);
            return selectorError;
        }
        QJsonArray calls;
        calls.append(makeToolCall(toolName, params));
        beginPendingConfirmation(calls, QString(), false);
        QJsonObject response{{"status", QStringLiteral("pending_confirmation")},
                             {"tools", pendingToolCallsForUiAndBridge(m_pendingToolCalls)}};
        response.insert(QStringLiteral("confirmation"), pendingConfirmationPayload());
        return response;
    }
    case ToolGate::Allow:
        break;
    }

    QJsonObject selectorError = cameraCyclePreflight(toolName, params);
    if (selectorError.isEmpty())
        selectorError = cameraSessionPreflight(toolName);
    if (selectorError.isEmpty())
        selectorError = m_actor->flowSelectorPreflight(toolName, params);
    if (selectorError.isEmpty())
        selectorError = unresolvedFileTargetPreflight(toolName);
    if (!selectorError.isEmpty()) {
        AgentActionLogEntry entry;
        entry.timestamp = QDateTime::currentDateTime();
        entry.actor = QStringLiteral("Agent");
        entry.action = toolName;
        entry.params = compactAuditParams(toolName, params);
        entry.result = QStringLiteral("error");
        emit actionLogEntryAdded(entry);
        return selectorError;
    }

    Logger::instance().addLog(QString("[ToolCall] %1").arg(toolName), LogLevel::Info, "Agent");
    emit agentActionReceived(toolName, params);
    QJsonObject result = m_actor->executeTool(toolName, params);
    AgentActionLogEntry e;
    e.timestamp = QDateTime::currentDateTime();
    e.actor = "Agent";
    e.action = toolName;
    e.params = compactAuditParams(toolName, params);
    e.durationMs = takeElapsedMs(result);
    e.result = result.contains("error")
                   ? "error"
                   : (result.value(QStringLiteral("status")) == QLatin1String("pending") ? "pending" : "success");
    // 阶段1 §6：undoable = 本次成功且确属可撤销的工程编辑命令
    e.undoable = isUndoableChange(toolName, result);
    emit actionLogEntryAdded(e);
    return result;
}

bool AgentController::toolRequiresConfirmation(PermissionLevel level, const QString& toolName) {
    const bool known = ToolSchema::instance().hasTool(toolName);
    const bool readOnly = known && isReadOnlyToolName(toolName);
    const bool dangerous = known && isDangerousToolName(toolName);
    if (level == PermissionLevel::Observer)
        return !readOnly;
    if (level == PermissionLevel::Advisor)
        return !readOnly;
    return dangerous || isExecutionEntryPoint(toolName);
}

AgentController::ToolGate AgentController::evaluateToolGate(const QString& toolName, const QJsonObject& params) const {
    if (m_actor && !m_actor->userPermissionPreflight(toolName, params).isEmpty())
        return ToolGate::Deny;
    const bool readOnly = isReadOnlyToolName(toolName);
    switch (m_permissionLevel) {
    case PermissionLevel::Observer:
        // 阶段1 §2（F08）：Observer 只读工具三入口一致放行,写操作一致拒绝
        return readOnly ? ToolGate::Allow : ToolGate::Deny;
    case PermissionLevel::Advisor:
        return readOnly ? ToolGate::Allow : ToolGate::RequireConfirmation;
    case PermissionLevel::Autopilot:
        // 阶段1 §5：run_flow 等执行入口按保守口径必须确认（不因未标 dangerous 绕过）
        return (isDangerousToolName(toolName) || isExecutionEntryPoint(toolName, params) ||
                hasImplicitProjectSaveTarget(toolName, params, ProjectManager::instance().currentProject()))
                   ? ToolGate::RequireConfirmation
                   : ToolGate::Allow;
    }
    return ToolGate::Deny;
}

QJsonObject AgentController::unresolvedFileTargetPreflight(const QString& toolName) const {
    static const QStringList fileExecutionTools{QStringLiteral("run_flow"), QStringLiteral("step_once"),
                                                QStringLiteral("resume_flow")};
    if (!fileExecutionTools.contains(toolName) ||
        (m_permissionLevel != PermissionLevel::Autopilot && m_permissionLevel != PermissionLevel::Advisor))
        return {};

    const Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return {};

    const QJsonObject execution = cameraExecutionSnapshot(toolName, project);
    QSet<QString> executionModuleIds;
    for (const QJsonValue& value : execution.value(QStringLiteral("moduleIds")).toArray())
        executionModuleIds.insert(value.toString());
    const bool executionScopeKnown = execution.value(QStringLiteral("complete")).toBool();

    const PluginManager& plugins = PluginManager::instance();
    QJsonArray unresolvedCandidates;
    QJsonArray unresolvedExecutionTargets;
    for (const ModuleInstance& instance : project->modules()) {
        if (!instance.enabled)
            continue;
        const QString pluginId = plugins.pluginInfo(instance.moduleId).id;
        if (pluginId != QLatin1String("com.deeplux.plugin.writetext") &&
            pluginId != QLatin1String("com.deeplux.plugin.savedata") &&
            pluginId != QLatin1String("com.deeplux.plugin.saveimage") &&
            pluginId != QLatin1String("com.deeplux.plugin.folder"))
            continue;

        PluginManager::ModulePtr module = PluginManager::instance().createManagedModule(instance.moduleId);
        QJsonObject effective = module ? module->defaultParams() : QJsonObject();
        for (auto it = instance.params.begin(); it != instance.params.end(); ++it)
            effective.insert(it.key(), it.value());
        const QString configuredFilePath = effective.value(QStringLiteral("filePath")).toString();
        const bool isFileOutput = pluginId == QLatin1String("com.deeplux.plugin.writetext") ||
                                  pluginId == QLatin1String("com.deeplux.plugin.savedata") ||
                                  pluginId == QLatin1String("com.deeplux.plugin.saveimage");
        const bool unresolvedFilePath = isFileOutput && (configuredFilePath.trimmed().isEmpty() ||
                                                         resolvedFileTargetPath(configuredFilePath).isEmpty());
        const bool unresolvedFolderCreate =
            pluginId == QLatin1String("com.deeplux.plugin.folder") &&
            effective.value(QStringLiteral("operation")).toString() == QLatin1String("Create") &&
            effective.value(QStringLiteral("folderPath")).toString().trimmed().isEmpty();
        if (!unresolvedFilePath && !unresolvedFolderCreate)
            continue;

        unresolvedCandidates.append(instance.id);
        if (executionScopeKnown && executionModuleIds.contains(instance.id))
            unresolvedExecutionTargets.append(instance.id);
    }
    if (unresolvedCandidates.isEmpty())
        return {};

    if (!executionScopeKnown) {
        return QJsonObject{
            {QStringLiteral("error"),
             QStringLiteral("Cannot confirm file side effects because the execution scope is unresolved")},
            {QStringLiteral("errorCode"), QStringLiteral("EXECUTION_SCOPE_UNRESOLVED")},
            {QStringLiteral("retryable"), false},
            {QStringLiteral("details"), QJsonObject{{QStringLiteral("instanceIds"), unresolvedCandidates},
                                                    {QStringLiteral("candidateScopeComplete"), false}}}};
    }
    if (unresolvedExecutionTargets.isEmpty())
        return {};

    return QJsonObject{
        {QStringLiteral("error"), QStringLiteral("%1 cannot confirm enabled file side effects whose target path is "
                                                 "unresolved at confirmation time")
                                      .arg(permissionLevelName(m_permissionLevel))},
        {QStringLiteral("errorCode"), QStringLiteral("SIDE_EFFECT_TARGET_UNRESOLVED")},
        {QStringLiteral("retryable"), false},
        {QStringLiteral("details"), QJsonObject{{QStringLiteral("instanceIds"), unresolvedExecutionTargets}}}};
}

QJsonObject AgentController::cameraCyclePreflight(const QString& toolName, const QJsonObject& params) const {
    if (toolName != QLatin1String("run_flow") ||
        (m_permissionLevel != PermissionLevel::Autopilot && m_permissionLevel != PermissionLevel::Advisor) ||
        params.value(QStringLiteral("mode")).toString(QStringLiteral("once")) != QLatin1String("cycle") ||
        params.value(QStringLiteral("maxCycles")).toInt() <= 1)
        return {};

    const QJsonObject snapshots = cameraCycleCapabilitySnapshot(ProjectManager::instance().currentProject());
    QJsonArray rejectedInstances;
    QJsonArray unavailableInstances;
    for (auto it = snapshots.begin(); it != snapshots.end(); ++it) {
        const QJsonObject snapshot = it.value().toObject();
        const QString instanceId = snapshot.value(QStringLiteral("instanceId")).toString();
        const QString configuredDeviceId = snapshot.value(QStringLiteral("configuredDeviceId")).toString();
        const QJsonObject targetSnapshot = snapshot.value(QStringLiteral("targetSnapshot")).toObject();
        if (!snapshot.value(QStringLiteral("sourceResolved")).toBool() ||
            !snapshot.value(QStringLiteral("queryAvailable")).toBool() ||
            snapshot.value(QStringLiteral("pendingDiscoveries")).toInt(-1) != 0 ||
            (!configuredDeviceId.isEmpty() && !targetSnapshot.value(QStringLiteral("found")).toBool())) {
            rejectedInstances.append(instanceId);
            unavailableInstances.append(instanceId);
        } else if (snapshot.value(QStringLiteral("asyncCapable")).toBool()) {
            rejectedInstances.append(instanceId);
        }
    }
    if (rejectedInstances.isEmpty())
        return {};

    QJsonObject details{{QStringLiteral("instanceIds"), rejectedInstances}};
    if (!unavailableInstances.isEmpty())
        details.insert(QStringLiteral("unavailableInstanceIds"), unavailableInstances);
    return QJsonObject{{QStringLiteral("error"), QStringLiteral("Multi-cycle execution is unsupported for the "
                                                                "configured asynchronous camera lifecycle")},
                       {QStringLiteral("errorCode"), QStringLiteral("CAMERA_CYCLE_UNSUPPORTED")},
                       {QStringLiteral("retryable"), false},
                       {QStringLiteral("details"), details}};
}

QJsonObject AgentController::cameraSessionPreflight(const QString& toolName) const {
    if ((toolName != QLatin1String("run_flow") && toolName != QLatin1String("step_once") &&
         toolName != QLatin1String("resume_flow")) ||
        (m_permissionLevel != PermissionLevel::Autopilot && m_permissionLevel != PermissionLevel::Advisor))
        return {};

    const Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return {};
    const QJsonObject snapshot = cameraExecutionSnapshot(toolName, project);
    const QJsonArray candidates = snapshot.value(QStringLiteral("candidates")).toArray();
    if (!snapshot.value(QStringLiteral("complete")).toBool()) {
        if (toolName == QLatin1String("resume_flow"))
            return {};

        QJsonArray unresolvedInstances;
        PluginManager& plugins = PluginManager::instance();
        for (const ModuleInstance& instance : project->modules()) {
            if (!instance.enabled ||
                plugins.pluginInfo(instance.moduleId).id != QLatin1String("com.deeplux.plugin.grabimage"))
                continue;
            PluginManager::ModulePtr module = plugins.createManagedModule(instance.moduleId);
            QJsonObject effective = module ? module->defaultParams() : QJsonObject();
            for (auto it = instance.params.begin(); it != instance.params.end(); ++it)
                effective.insert(it.key(), it.value());
            const bool possibleCameraSource =
                !effective.contains(QStringLiteral("grabSource")) ||
                effective.value(QStringLiteral("grabSource")).toString() == QLatin1String("Camera");
            if (possibleCameraSource && !effective.value(QStringLiteral("cameraId")).toString().trimmed().isEmpty())
                unresolvedInstances.append(instance.id);
        }
        if (unresolvedInstances.isEmpty())
            return {};
        return QJsonObject{
            {QStringLiteral("error"), QStringLiteral("Camera execution scope does not match a "
                                                     "current, fully analyzed flow plan")},
            {QStringLiteral("errorCode"), QStringLiteral("CAMERA_LIFECYCLE_UNAVAILABLE")},
            {QStringLiteral("retryable"), false},
            {QStringLiteral("details"), QJsonObject{{QStringLiteral("instanceIds"), unresolvedInstances}}}};
    }
    if (candidates.isEmpty())
        return {};

    QJsonArray instanceIds;
    QJsonArray unavailableIds;
    QJsonArray missingSessionIds;
    int asyncCandidateCount = 0;
    bool hasRepeatableAsyncCapture = false;
    for (const QJsonValue& value : candidates) {
        const QJsonObject candidate = value.toObject();
        const QString instanceId = candidate.value(QStringLiteral("instanceId")).toString();
        const QString deviceId = candidate.value(QStringLiteral("deviceId")).toString();
        if (!candidate.value(QStringLiteral("sourceResolved")).toBool() ||
            (!deviceId.isEmpty() && !candidate.value(QStringLiteral("queryAvailable")).toBool())) {
            unavailableIds.append(instanceId);
            continue;
        }
        if (!candidate.value(QStringLiteral("asyncCapable")).toBool())
            continue;

        ++asyncCandidateCount;
        instanceIds.append(instanceId);
        hasRepeatableAsyncCapture = hasRepeatableAsyncCapture || snapshot.value(QStringLiteral("mayRepeat")).toBool();
        const QJsonObject lifecycle = candidate.value(QStringLiteral("lifecycle")).toObject();
        const QString state = lifecycle.value(QStringLiteral("state")).toString();
        const bool settled = candidate.value(QStringLiteral("hasAsyncSession")).toBool() &&
                             (state == QLatin1String("connected") || state == QLatin1String("grabbing")) &&
                             lifecycle.value(QStringLiteral("hasSession")).toBool() &&
                             !lifecycle.value(QStringLiteral("operationPending")).toBool();
        if (!deviceId.isEmpty() && !settled)
            missingSessionIds.append(
                QJsonObject{{QStringLiteral("instanceId"), instanceId}, {QStringLiteral("deviceId"), deviceId}});
    }

    if (!unavailableIds.isEmpty()) {
        return QJsonObject{{QStringLiteral("error"), QStringLiteral("Camera execution candidates or lifecycle "
                                                                    "cannot be resolved safely")},
                           {QStringLiteral("errorCode"), QStringLiteral("CAMERA_LIFECYCLE_UNAVAILABLE")},
                           {QStringLiteral("retryable"), false},
                           {QStringLiteral("details"), QJsonObject{{QStringLiteral("instanceIds"), unavailableIds}}}};
    }
    if (asyncCandidateCount == 0)
        return {};
    if (asyncCandidateCount > 1 || hasRepeatableAsyncCapture) {
        return QJsonObject{
            {QStringLiteral("error"),
             QStringLiteral("A single async camera session cannot safely serve multiple captures")},
            {QStringLiteral("errorCode"), QStringLiteral("CAMERA_SESSION_MULTIPLE_CAPTURES_UNSUPPORTED")},
            {QStringLiteral("retryable"), false},
            {QStringLiteral("details"), QJsonObject{{QStringLiteral("instanceIds"), instanceIds}}}};
    }
    if (!missingSessionIds.isEmpty()) {
        return QJsonObject{{QStringLiteral("error"), QStringLiteral("Connect the async camera and wait for its session "
                                                                    "to settle before running this flow")},
                           {QStringLiteral("errorCode"), QStringLiteral("CAMERA_SESSION_REQUIRED")},
                           {QStringLiteral("retryable"), false},
                           {QStringLiteral("details"), QJsonObject{{QStringLiteral("targets"), missingSessionIds}}}};
    }
    return {};
}

QJsonObject AgentController::cameraCycleBatchPreflight(const QJsonArray& calls) const {
    if (m_permissionLevel != PermissionLevel::Autopilot && m_permissionLevel != PermissionLevel::Advisor)
        return {};

    bool hasCameraLifecycleChange = false;
    bool hasMultiCycle = false;
    for (int callIndex = 0; callIndex < calls.size(); ++callIndex) {
        const QJsonObject call = calls.at(callIndex).toObject();
        const QString name = toolCallName(call);
        hasCameraLifecycleChange = hasCameraLifecycleChange || name == QLatin1String("discover_cameras") ||
                                   name == QLatin1String("connect_camera");
        const QJsonObject params = toolCallParams(call);
        hasMultiCycle = hasMultiCycle || (name == QLatin1String("run_flow") &&
                                          params.value(QStringLiteral("mode")).toString() == QLatin1String("cycle") &&
                                          params.value(QStringLiteral("maxCycles")).toInt() > 1);
    }
    if (!hasCameraLifecycleChange || !hasMultiCycle)
        return {};

    const QJsonObject snapshots = cameraCycleCapabilitySnapshot(ProjectManager::instance().currentProject());
    if (snapshots.isEmpty())
        return {};

    QJsonArray instanceIds;
    for (auto it = snapshots.begin(); it != snapshots.end(); ++it)
        instanceIds.append(it.value().toObject().value(QStringLiteral("instanceId")));
    return QJsonObject{
        {QStringLiteral("error"), QStringLiteral("Camera lifecycle changes and multi-cycle camera execution cannot "
                                                 "share a tool batch")},
        {QStringLiteral("errorCode"), QStringLiteral("CAMERA_CYCLE_UNSUPPORTED")},
        {QStringLiteral("retryable"), false},
        {QStringLiteral("details"),
         QJsonObject{{QStringLiteral("instanceIds"), instanceIds},
                     {QStringLiteral("reason"), QStringLiteral("CAMERA_LIFECYCLE_BATCH_CONFLICT")}}}};
}

void AgentController::beginPendingConfirmation(const QJsonArray& calls, const QString& content, bool continueAfter) {
    QJsonArray normalizedCalls = calls;
    for (int index = 0; index < normalizedCalls.size(); ++index) {
        QJsonObject call = normalizedCalls.at(index).toObject();
        if (toolCallName(call) != QLatin1String("edit_active_annotation_categories"))
            continue;
        QJsonObject params = toolCallParams(call);
        for (const QString& key : {QStringLiteral("category"), QStringLiteral("label")}) {
            if (params.value(key).isString())
                params.insert(key, params.value(key).toString().trimmed());
        }
        if (call.contains(QStringLiteral("name"))) {
            call.insert(QStringLiteral("arguments"), params);
        } else {
            QJsonObject function = call.value(QStringLiteral("function")).toObject();
            function.insert(QStringLiteral("arguments"), params);
            call.insert(QStringLiteral("function"), function);
        }
        normalizedCalls.replace(index, call);
    }
    m_pendingToolCalls = normalizedCalls;
    m_continueAfterPendingTools = continueAfter;
    m_pendingConfirmationId = QStringLiteral("cfm_") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(12);
    // 阶段1 §4：绑定当前工程与配置版本快照（filePath + Agent 撤销栈位置 + 内容指纹）
    Project* proj = ProjectManager::instance().currentProject();
    m_pendingHasProject = (proj != nullptr);
    m_pendingProjectPath = proj ? proj->filePath() : QString();
    m_pendingProjectName = proj ? proj->name() : QString();
    m_pendingProjectFingerprint = projectFingerprint(proj);
    m_pendingDataSourceEpochCaptured = false;
    m_pendingDataSourceProjectIdentity = 0;
    m_pendingDataSourceGeneration = 0;
    m_pendingDataSourceViewOwnerCaptured = false;
    m_pendingDataSourceViewOwner.clear();
    m_pendingDataSourceViewOwnerIdentity = 0;
    m_pendingFileTargetsCaptured = false;
    for (const QJsonValue& call : normalizedCalls) {
        const QString toolName = toolCallName(call.toObject());
        const bool dataSourceTool = toolName == QLatin1String("remove_data_source_reference") ||
                                    toolName == QLatin1String("display_data_source") ||
                                    toolName == QLatin1String("set_data_source_visibility") ||
                                    toolName == QLatin1String("display_data_source_in_dedicated_viewport") ||
                                    toolName == QLatin1String("copy_data_source_path_to_clipboard") ||
                                    toolName == QLatin1String("open_data_source_folder_for_user") ||
                                    toolName == QLatin1String("import_data_source");
        if (dataSourceTool && !m_pendingDataSourceEpochCaptured) {
            m_pendingDataSourceEpochCaptured = true;
            m_pendingDataSourceProjectIdentity = proj ? proj->runtimeIdentity() : 0;
            m_pendingDataSourceGeneration = proj ? proj->dataSourceCollectionGeneration() : 0;
        }
        if (!m_pendingDataSourceViewOwnerCaptured &&
            (toolName == QLatin1String("display_data_source") ||
             toolName == QLatin1String("set_data_source_visibility") ||
             toolName == QLatin1String("display_data_source_in_dedicated_viewport") ||
             toolName == QLatin1String("copy_data_source_path_to_clipboard") ||
             toolName == QLatin1String("open_data_source_folder_for_user") ||
             toolName == QLatin1String("open_user_knowledge_folder_for_user") ||
             toolName == QLatin1String("save_viewport_snapshot_for_user"))) {
            m_pendingDataSourceViewOwnerCaptured = true;
            m_pendingDataSourceViewOwner = m_dataSourceViewOwner;
            m_pendingDataSourceViewOwnerIdentity = reinterpret_cast<quintptr>(m_dataSourceViewOwner.data());
        }
        if (!m_pendingDataSourceViewOwnerCaptured && (toolName == QLatin1String("begin_quick_measurement") ||
                                                      toolName == QLatin1String("edit_active_annotation_masks") ||
                                                      toolName == QLatin1String("edit_active_annotation_categories") ||
                                                      toolName == QLatin1String("cancel_active_annotation_prompt") ||
                                                      toolName == QLatin1String("save_active_annotation_session") ||
                                                      toolName == QLatin1String("open_active_annotation_session"))) {
            m_pendingDataSourceViewOwnerCaptured = true;
            m_pendingDataSourceViewOwner = m_dataSourceViewOwner;
            m_pendingDataSourceViewOwnerIdentity = reinterpret_cast<quintptr>(m_dataSourceViewOwner.data());
        }
    }
    for (const QJsonValue& call : normalizedCalls) {
        const QString name = toolCallName(call.toObject());
        if (name == QLatin1String("open_project") || name == QLatin1String("run_flow") ||
            name == QLatin1String("step_once") || name == QLatin1String("resume_flow") ||
            name == QLatin1String("save_project") || name == QLatin1String("sam_annotate") ||
            name == QLatin1String("sam_predict") || name == QLatin1String("export_annotation_session") ||
            name == QLatin1String("transform_annotation_session") || name == QLatin1String("load_module_plugin") ||
            name == QLatin1String("unload_module_plugin") || name == QLatin1String("connect_camera") ||
            name == QLatin1String("disconnect_camera") || name == QLatin1String("import_data_source")) {
            m_pendingFileTargetsCaptured = true;
            break;
        }
        if (name == QLatin1String("add_knowledge_document") || name == QLatin1String("remove_knowledge_document")) {
            m_pendingFileTargetsCaptured = true;
            break;
        }
        if (name == QLatin1String("create_global_variable") || name == QLatin1String("set_global_variable") ||
            name == QLatin1String("remove_global_variable")) {
            m_pendingFileTargetsCaptured = true;
            break;
        }
        if (hasImplicitProjectSaveTarget(name, toolCallParams(call.toObject()), proj)) {
            m_pendingFileTargetsCaptured = true;
            break;
        }
    }
    m_pendingFileTargetPaths =
        m_pendingFileTargetsCaptured ? fileTargetPathsForCalls(normalizedCalls, proj) : QJsonObject();
    for (int callIndex = 0; callIndex < normalizedCalls.size(); ++callIndex) {
        const QJsonObject call = normalizedCalls.at(callIndex).toObject();
        const QString name = toolCallName(call);
        const bool isQuickMeasure = name == QLatin1String("begin_quick_measurement");
        const bool isSamMaskEdit = name == QLatin1String("edit_active_annotation_masks");
        const bool isSamCategoryEdit = name == QLatin1String("edit_active_annotation_categories");
        const bool isSamPromptCancel = name == QLatin1String("cancel_active_annotation_prompt");
        const bool isSamSessionSave = name == QLatin1String("save_active_annotation_session");
        const bool isSamSessionOpen = name == QLatin1String("open_active_annotation_session");
        if (!isQuickMeasure && !isSamMaskEdit && !isSamCategoryEdit && !isSamPromptCancel && !isSamSessionSave &&
            !isSamSessionOpen)
            continue;
        QJsonObject snapshot;
        if (m_dataSourceViewOwner && m_dataSourceViewHandler) {
            const QString snapshotTool =
                isQuickMeasure
                    ? QStringLiteral("__quick_measurement_confirmation_snapshot")
                    : (isSamMaskEdit
                           ? QStringLiteral("__sam_mask_edit_confirmation_snapshot")
                           : (isSamCategoryEdit
                                  ? QStringLiteral("__sam_category_edit_confirmation_snapshot")
                                  : (isSamPromptCancel
                                         ? QStringLiteral("__sam_prompt_cancel_confirmation_snapshot")
                                         : (isSamSessionSave
                                                ? QStringLiteral("__sam_session_save_confirmation_snapshot")
                                                : QStringLiteral("__sam_session_open_confirmation_snapshot")))));
            snapshot = m_dataSourceViewHandler(snapshotTool, toolCallParams(call));
        }
        QString snapshotKey;
        if (isQuickMeasure)
            snapshotKey = QStringLiteral("quick-measure-call:%1").arg(callIndex);
        else if (isSamMaskEdit)
            snapshotKey = QStringLiteral("sam-mask-edit-call:%1").arg(callIndex);
        else if (isSamCategoryEdit)
            snapshotKey = QStringLiteral("sam-category-edit-call:%1").arg(callIndex);
        else if (isSamPromptCancel)
            snapshotKey = QStringLiteral("sam-prompt-cancel-call:%1").arg(callIndex);
        else if (isSamSessionSave)
            snapshotKey = QStringLiteral("sam-session-save-path:") +
                          QDir::cleanPath(toolCallParams(call).value(QStringLiteral("outputPath")).toString());
        else
            snapshotKey = QStringLiteral("sam-session-open-path:") +
                          QDir::cleanPath(toolCallParams(call).value(QStringLiteral("sessionPath")).toString());
        m_pendingFileTargetPaths.insert(snapshotKey, snapshot);
    }
    for (int callIndex = 0; callIndex < normalizedCalls.size(); ++callIndex) {
        const QJsonObject call = normalizedCalls.at(callIndex).toObject();
        const QString name = toolCallName(call);
        if (name != QLatin1String("create_global_variable") && name != QLatin1String("set_global_variable") &&
            name != QLatin1String("remove_global_variable"))
            continue;
        m_pendingFileTargetPaths.insert(variableSnapshotKey(callIndex),
                                        GlobalVarManager::instance().userVariableSnapshotJson(
                                            toolCallParams(call).value(QStringLiteral("name")).toString().trimmed()));
    }
    QUndoStack* stack = m_actor ? m_actor->undoStack() : nullptr;
    m_pendingUndoIndex = stack ? stack->index() : -1;
    m_pendingUndoCount = stack ? stack->count() : -1;

    m_pendingResumeSnapshotValid = false;
    m_pendingResumeRunId.clear();
    m_pendingResumeSessionId.clear();
    m_pendingResumeState = 0;
    m_pendingResumeLifecycleGeneration = 0;
    for (const QJsonValue& call : normalizedCalls) {
        if (toolCallName(call.toObject()) == QLatin1String("resume_flow")) {
            const RunResumeSnapshot snapshot = RunEngine::instance().resumeSnapshot();
            m_pendingResumeSnapshotValid = true;
            m_pendingResumeRunId = snapshot.runId;
            m_pendingResumeSessionId = snapshot.sessionId;
            m_pendingResumeState = static_cast<int>(snapshot.state);
            m_pendingResumeLifecycleGeneration = snapshot.lifecycleGeneration;
            break;
        }
    }

    transitionTo(AgentState::Confirming);
    if (!content.isNull())
        emit llmResponseReceived(content, normalizedCalls); // 聊天路径;Bridge 路径不发对话消息
    emit toolsPendingConfirmation(normalizedCalls);
}

bool AgentController::confirmationContextStillValid(const QJsonArray& calls, QString* reason) const {
    Project* proj = ProjectManager::instance().currentProject();
    const bool hasProject = (proj != nullptr);
    if (hasProject != m_pendingHasProject) {
        if (reason)
            *reason = hasProject ? QStringLiteral("确认窗口内工程已被切换") : QStringLiteral("确认窗口内工程已被关闭");
        return false;
    }
    if (hasProject && (proj->filePath() != m_pendingProjectPath || proj->name() != m_pendingProjectName)) {
        if (reason)
            *reason = QStringLiteral("确认窗口内工程身份已变化");
        return false;
    }
    if (projectFingerprint(proj) != m_pendingProjectFingerprint) {
        if (reason)
            *reason = QStringLiteral("确认窗口内工程内容已被修改（含 GUI 编辑）");
        return false;
    }
    if (m_pendingDataSourceEpochCaptured &&
        ((proj ? proj->runtimeIdentity() : 0) != m_pendingDataSourceProjectIdentity ||
         (proj && proj->dataSourceCollectionGeneration() != m_pendingDataSourceGeneration))) {
        if (reason)
            *reason = QStringLiteral("确认窗口内工程或数据源集合身份已变化");
        return false;
    }
    if (m_pendingDataSourceViewOwnerCaptured) {
        const QObject* capturedOwner = m_pendingDataSourceViewOwner.data();
        const QObject* currentOwner = m_dataSourceViewOwner.data();
        const quintptr currentIdentity = reinterpret_cast<quintptr>(currentOwner);
        if (m_pendingDataSourceViewOwnerIdentity != currentIdentity || capturedOwner != currentOwner) {
            if (reason)
                *reason = QStringLiteral("确认窗口内 GUI 主窗口已关闭或被替换");
            return false;
        }
    }
    for (int callIndex = 0; callIndex < calls.size(); ++callIndex) {
        const QJsonObject call = calls.at(callIndex).toObject();
        const QString toolName = toolCallName(call);
        const bool isQuickMeasure = toolName == QLatin1String("begin_quick_measurement");
        const bool isSamMaskEdit = toolName == QLatin1String("edit_active_annotation_masks");
        const bool isSamCategoryEdit = toolName == QLatin1String("edit_active_annotation_categories");
        const bool isSamPromptCancel = toolName == QLatin1String("cancel_active_annotation_prompt");
        const bool isSamSessionSave = toolName == QLatin1String("save_active_annotation_session");
        const bool isSamSessionOpen = toolName == QLatin1String("open_active_annotation_session");
        if (!isQuickMeasure && !isSamMaskEdit && !isSamCategoryEdit && !isSamPromptCancel && !isSamSessionSave &&
            !isSamSessionOpen)
            continue;
        if (!m_dataSourceViewOwner || !m_dataSourceViewHandler) {
            if (reason)
                *reason = QStringLiteral("确认窗口内 GUI 主窗口不可用");
            return false;
        }
        QString snapshotKey;
        if (isQuickMeasure)
            snapshotKey = QStringLiteral("quick-measure-call:%1").arg(callIndex);
        else if (isSamMaskEdit)
            snapshotKey = QStringLiteral("sam-mask-edit-call:%1").arg(callIndex);
        else if (isSamCategoryEdit)
            snapshotKey = QStringLiteral("sam-category-edit-call:%1").arg(callIndex);
        else if (isSamPromptCancel)
            snapshotKey = QStringLiteral("sam-prompt-cancel-call:%1").arg(callIndex);
        else if (isSamSessionSave)
            snapshotKey = QStringLiteral("sam-session-save-path:") +
                          QDir::cleanPath(toolCallParams(call).value(QStringLiteral("outputPath")).toString());
        else
            snapshotKey = QStringLiteral("sam-session-open-path:") +
                          QDir::cleanPath(toolCallParams(call).value(QStringLiteral("sessionPath")).toString());
        const QJsonObject approved = m_pendingFileTargetPaths.value(snapshotKey).toObject();
        if (isSamSessionOpen && !approved.value(QStringLiteral("available")).toBool()) {
            if (reason)
                *reason = QStringLiteral("确认期间源 SAM 会话无法保持有效快照，必须重新发起操作");
            return false;
        }
        const QString snapshotTool =
            isQuickMeasure
                ? QStringLiteral("__quick_measurement_confirmation_snapshot")
                : (isSamMaskEdit ? QStringLiteral("__sam_mask_edit_confirmation_snapshot")
                                 : (isSamCategoryEdit
                                        ? QStringLiteral("__sam_category_edit_confirmation_snapshot")
                                        : (isSamPromptCancel
                                               ? QStringLiteral("__sam_prompt_cancel_confirmation_snapshot")
                                               : (isSamSessionSave
                                                      ? QStringLiteral("__sam_session_save_confirmation_snapshot")
                                                      : QStringLiteral("__sam_session_open_confirmation_snapshot")))));
        const QJsonObject current = m_dataSourceViewHandler(snapshotTool, toolCallParams(call));
        if (approved != current) {
            if (reason)
                *reason = isQuickMeasure ? QStringLiteral("确认期间测量目标视口、工程或内容发生变化")
                                         : QStringLiteral("确认期间 SAM 对话框、图像、活动会话或源会话文件发生变化");
            return false;
        }
    }
    if (m_pendingFileTargetsCaptured) {
        if (containsInvalidatedExecutionImageSnapshot(m_pendingFileTargetPaths)) {
            if (reason)
                *reason = QStringLiteral("确认快照期间运行上下文发生变化，必须重新发起操作");
            return false;
        }
        QJsonObject currentTargets = fileTargetPathsForCalls(calls, proj);
        for (int callIndex = 0; callIndex < calls.size(); ++callIndex) {
            const QJsonObject call = calls.at(callIndex).toObject();
            const QString name = toolCallName(call);
            if (name != QLatin1String("create_global_variable") && name != QLatin1String("set_global_variable") &&
                name != QLatin1String("remove_global_variable"))
                continue;
            const QString variableName = toolCallParams(call).value(QStringLiteral("name")).toString().trimmed();
            currentTargets.insert(variableSnapshotKey(callIndex),
                                  GlobalVarManager::instance().userVariableSnapshotJson(variableName));
        }
        for (const QJsonValue& value : calls) {
            const QJsonObject call = value.toObject();
            const QString toolName = toolCallName(call);
            if (toolName != QLatin1String("add_knowledge_document") &&
                toolName != QLatin1String("remove_knowledge_document"))
                continue;
            const QString snapshotKey = QStringLiteral("knowledge-call:") + call.value(QStringLiteral("id")).toString();
            if (!m_pendingFileTargetPaths.value(snapshotKey)
                     .toObject()
                     .value(QStringLiteral("fileIdentityAvailable"))
                     .toBool() ||
                !currentTargets.value(snapshotKey).toObject().value(QStringLiteral("fileIdentityAvailable")).toBool()) {
                if (reason)
                    *reason = QStringLiteral("知识库文档文件身份不可验证，已拒绝确认操作");
                return false;
            }
        }
        for (int callIndex = 0; callIndex < calls.size(); ++callIndex) {
            const QJsonObject call = calls.at(callIndex).toObject();
            if (toolCallName(call) != QLatin1String("import_data_source"))
                continue;
            const QString snapshotKey = QStringLiteral("data-source-import:%1").arg(callIndex);
            const QJsonObject approved = m_pendingFileTargetPaths.value(snapshotKey).toObject();
            const QJsonObject current = currentTargets.value(snapshotKey).toObject();
            if (approved.value(QStringLiteral("readable")).toBool() &&
                (!approved.value(QStringLiteral("fileIdentityAvailable")).toBool() ||
                 !current.value(QStringLiteral("fileIdentityAvailable")).toBool())) {
                if (reason)
                    *reason = QStringLiteral("数据源文件身份不可验证，已拒绝确认操作");
                return false;
            }
        }
        if (containsInvalidatedExecutionImageSnapshot(currentTargets)) {
            if (reason)
                *reason = QStringLiteral("确认复核期间运行上下文发生变化，已拒绝执行");
            return false;
        }
        if (!pluginLifecycleTargetsAreHashable(m_pendingFileTargetPaths) ||
            !pluginLifecycleTargetsAreHashable(currentTargets)) {
            if (reason)
                *reason = QStringLiteral("确认窗口内插件 metadata 或候选二进制无法计算 SHA-256，已拒绝执行");
            return false;
        }
        if (currentTargets != m_pendingFileTargetPaths) {
            if (reason)
                *reason = QStringLiteral(
                    "确认窗口内工程候选/相机目标/会话、插件目标/加载状态、文件输出或 SAM 输入图像目标/内容已变化");
            return false;
        }
    }
    if (m_pendingResumeSnapshotValid) {
        const RunResumeSnapshot current = RunEngine::instance().resumeSnapshot();
        if (current.runId != m_pendingResumeRunId || current.sessionId != m_pendingResumeSessionId ||
            static_cast<int>(current.state) != m_pendingResumeState ||
            current.lifecycleGeneration != m_pendingResumeLifecycleGeneration) {
            if (reason)
                *reason = QStringLiteral("确认窗口内暂停运行会话或位置已变化");
            return false;
        }
    }
    QUndoStack* stack = m_actor ? m_actor->undoStack() : nullptr;
    const int index = stack ? stack->index() : -1;
    const int count = stack ? stack->count() : -1;
    if (index != m_pendingUndoIndex || count != m_pendingUndoCount) {
        if (reason)
            *reason = QStringLiteral("确认窗口内 Agent 撤销栈已变化");
        return false;
    }
    return true;
}

QJsonObject AgentController::pendingConfirmationPayload() const {
    if (m_pendingToolCalls.isEmpty())
        return {};
    QStringList summaryLines;
    QJsonArray sideEffects;
    bool undoableIfSuccessful = true;
    bool implicitProjectSaveDisclosed = false;
    for (int callIndex = 0; callIndex < m_pendingToolCalls.size(); ++callIndex) {
        const QJsonValue& v = m_pendingToolCalls.at(callIndex);
        const QJsonObject tc = v.toObject();
        const QString name = toolCallName(tc);
        const QJsonObject params = toolCallParams(tc);
        undoableIfSuccessful = undoableIfSuccessful && isUndoCapableToolName(name);
        if (name == QLatin1String("sam_predict")) {
            const QString serverUrl =
                params.value(QStringLiteral("serverUrl")).toString(QStringLiteral("http://127.0.0.1:8990"));
            summaryLines << QStringLiteral("sam_predict server=%1").arg(safeSamServerOrigin(serverUrl));
        } else if (name == QLatin1String("sam_annotate")) {
            const QString imagePath = params.value(QStringLiteral("imagePath")).toString(QStringLiteral("<未配置>"));
            const QString sessionPath =
                params.value(QStringLiteral("sessionPath")).toString(QStringLiteral("<未配置>"));
            const QString serverUrl =
                params.value(QStringLiteral("serverUrl")).toString(QStringLiteral("http://127.0.0.1:8990"));
            const int promptCount = params.value(QStringLiteral("items")).isArray()
                                        ? params.value(QStringLiteral("items")).toArray().size()
                                        : 0;
            summaryLines << QStringLiteral("sam_annotate image=%1 session=%2 server=%3 prompts=%4")
                                .arg(imagePath, sessionPath, safeSamServerOrigin(serverUrl))
                                .arg(promptCount);
        } else if (name == QLatin1String("export_annotation_session")) {
            summaryLines << QStringLiteral("导出标注 session=%1 format=%2 new_target=%3 categories=%4")
                                .arg(params.value(QStringLiteral("sessionPath")).toString(),
                                     params.value(QStringLiteral("format")).toString(),
                                     params.value(QStringLiteral("outputPath")).toString())
                                .arg(params.value(QStringLiteral("categories")).toArray().size());
        } else if (name == QLatin1String("transform_annotation_session")) {
            const QString label = params.value(QStringLiteral("label")).toString().trimmed();
            summaryLines << QStringLiteral("变换标注会话副本 session=%1 operation=%2 objects=%3 label=%4 new_target=%5")
                                .arg(params.value(QStringLiteral("sessionPath")).toString(),
                                     params.value(QStringLiteral("operation")).toString())
                                .arg(params.value(QStringLiteral("objectIds")).toArray().size())
                                .arg(label.isEmpty() ? QStringLiteral("<不适用>") : label,
                                     params.value(QStringLiteral("outputPath")).toString());
        } else if (name == QLatin1String("add_knowledge_document")) {
            const QJsonObject snapshot =
                m_pendingFileTargetPaths
                    .value(QStringLiteral("knowledge-call:") + tc.value(QStringLiteral("id")).toString())
                    .toObject();
            const QString source = snapshot.value(QStringLiteral("path")).toString();
            summaryLines << QStringLiteral("导入知识库文档 source=%1 target=%2")
                                .arg(source, snapshot.value(QStringLiteral("targetName")).toString());
        } else if (name == QLatin1String("remove_knowledge_document")) {
            const QString documentId = params.value(QStringLiteral("documentId")).toString();
            const QJsonObject snapshot =
                m_pendingFileTargetPaths
                    .value(QStringLiteral("knowledge-call:") + tc.value(QStringLiteral("id")).toString())
                    .toObject();
            summaryLines << QStringLiteral("从知识库移除文档 %1 target=%2")
                                .arg(documentId.mid(QStringLiteral("user:").size()),
                                     snapshot.value(QStringLiteral("path")).toString());
        } else if (name == QLatin1String("import_data_source")) {
            const QJsonObject snapshot =
                m_pendingFileTargetPaths.value(QStringLiteral("data-source-import:%1").arg(callIndex)).toObject();
            summaryLines << QStringLiteral("验证并登记数据源引用 path=%1；不显示、不修改源文件")
                                .arg(snapshot.value(QStringLiteral("resolvedPath"))
                                         .toString(params.value(QStringLiteral("path")).toString()));
        } else if (name == QLatin1String("create_global_variable")) {
            const QString value = QString::fromUtf8(
                QJsonDocument(QJsonArray{params.value(QStringLiteral("value"))}).toJson(QJsonDocument::Compact));
            summaryLines << QStringLiteral("创建全局变量 %1 type=%2 value=%3")
                                .arg(params.value(QStringLiteral("name")).toString(),
                                     params.value(QStringLiteral("type")).toString(), value.mid(1, value.size() - 2));
        } else if (name == QLatin1String("set_global_variable")) {
            const QString value = QString::fromUtf8(
                QJsonDocument(QJsonArray{params.value(QStringLiteral("value"))}).toJson(QJsonDocument::Compact));
            const QJsonObject snapshot = m_pendingFileTargetPaths.value(variableSnapshotKey(callIndex)).toObject();
            summaryLines << QStringLiteral("设置全局变量 %1 type=%2 value=%3；保留现有 expression/link 元数据")
                                .arg(params.value(QStringLiteral("name")).toString(),
                                     snapshot.value(QStringLiteral("type")).toString(), value.mid(1, value.size() - 2));
        } else if (name == QLatin1String("remove_global_variable")) {
            const QJsonObject snapshot = m_pendingFileTargetPaths.value(variableSnapshotKey(callIndex)).toObject();
            summaryLines << QStringLiteral("移除全局变量 %1 type=%2")
                                .arg(params.value(QStringLiteral("name")).toString(),
                                     snapshot.value(QStringLiteral("type")).toString());
        } else if (name == QLatin1String("display_data_source")) {
            summaryLines << QStringLiteral("在主视图显示数据源 %1 (只读源文件)")
                                .arg(params.value(QStringLiteral("dataSourceId")).toString());
        } else if (name == QLatin1String("display_data_source_in_dedicated_viewport")) {
            summaryLines << QStringLiteral("在专用视口显示数据源 %1 (只读源文件，不改变主视图)")
                                .arg(params.value(QStringLiteral("dataSourceId")).toString());
        } else if (name == QLatin1String("open_data_source_folder_for_user")) {
            summaryLines << QStringLiteral("请求桌面文件管理器显示数据源 %1 的所在目录；不返回目录路径")
                                .arg(params.value(QStringLiteral("dataSourceId")).toString());
        } else if (name == QLatin1String("open_user_knowledge_folder_for_user")) {
            summaryLines << QStringLiteral("请求桌面文件管理器打开用户知识库目录；不显示目录路径或文档信息");
        } else if (name == QLatin1String("copy_data_source_path_to_clipboard")) {
            QString path = QStringLiteral("<路径不可用>");
            if (const Project* project = ProjectManager::instance().currentProject()) {
                int matches = 0;
                for (const DataSource& source : project->dataSources()) {
                    if (source.id == params.value(QStringLiteral("dataSourceId")).toString()) {
                        ++matches;
                        path = source.filePath;
                    }
                }
                if (matches > 1)
                    path = QStringLiteral("<数据源 ID 不唯一>");
                else if (matches == 0 || path.isEmpty())
                    path = QStringLiteral("<路径不可用>");
            }
            summaryLines << QStringLiteral("复制数据源 %1 的路径 %2 到系统剪贴板 (将替换剪贴板内容)")
                                .arg(params.value(QStringLiteral("dataSourceId")).toString(), path);
        } else if (name == QLatin1String("begin_quick_measurement")) {
            summaryLines << QStringLiteral("在人机协作视口 %1 中开始 %2 %3；用户按步骤手动采点，不修改工程或文件")
                                .arg(params.value(QStringLiteral("viewportId")).toString(),
                                     params.value(QStringLiteral("dimension")).toString(),
                                     params.value(QStringLiteral("measurementType")).toString());
        } else if (name == QLatin1String("edit_active_annotation_masks")) {
            const QString operation = params.value(QStringLiteral("operation")).toString();
            const QJsonArray strokePoints = params.value(QStringLiteral("strokePoints")).toArray();
            summaryLines << QStringLiteral("编辑活动 SAM 会话 operation=%1 objects=%2 radiusPx=%3 strokePointCount=%4；"
                                           "不改工程或磁盘文件")
                                .arg(operation,
                                     QString::number(params.value(QStringLiteral("objectIds")).toArray().size()),
                                     params.contains(QStringLiteral("radiusPx"))
                                         ? QString::number(params.value(QStringLiteral("radiusPx")).toInt())
                                         : QStringLiteral("<不适用>"),
                                     QString::number(strokePoints.size()));
        } else if (name == QLatin1String("edit_active_annotation_categories")) {
            const QString operation = params.value(QStringLiteral("operation")).toString();
            if (operation == QLatin1String("set_object_label")) {
                summaryLines << QStringLiteral(
                                    "修改活动 SAM 对象类别 label=%1 objects=%2；保留其他对象字段并可在 GUI 撤销")
                                    .arg(params.value(QStringLiteral("label")).toString(),
                                         QString::number(params.value(QStringLiteral("objectIds")).toArray().size()));
            } else {
                summaryLines << QStringLiteral("%1 活动 SAM 临时类别“%2”；不修改已有对象或磁盘会话")
                                    .arg(operation == QLatin1String("add_category") ? QStringLiteral("添加")
                                                                                    : QStringLiteral("移除"),
                                         params.value(QStringLiteral("category")).toString());
            }
        } else if (name == QLatin1String("cancel_active_annotation_prompt")) {
            summaryLines << QStringLiteral(
                "取消活动 SAM 对话框中的临时点/框提示、预测预览、候选及当前预测请求；保留已确认标注和 GUI 撤销/重做");
        } else if (name == QLatin1String("save_active_annotation_session")) {
            const QString pathKey = QStringLiteral("sam-session-save-path:") +
                                    QDir::cleanPath(params.value(QStringLiteral("outputPath")).toString());
            const QJsonObject snapshot = m_pendingFileTargetPaths.value(pathKey).toObject();
            const QJsonObject target = snapshot.value(QStringLiteral("outputTarget")).toObject();
            const QString resolvedPath = QDir(target.value(QStringLiteral("outputCanonicalParent")).toString())
                                             .filePath(target.value(QStringLiteral("outputFileName")).toString());
            summaryLines << QStringLiteral(
                                "创建新的活动 SAM 会话文件 %1，包含 %2 个已确认对象的几何/掩膜和图像路径元数据；"
                                "不覆盖现有文件")
                                .arg(QDir::cleanPath(resolvedPath))
                                .arg(snapshot.value(QStringLiteral("objectCount")).toInt());
        } else if (name == QLatin1String("open_active_annotation_session")) {
            const QString pathKey = QStringLiteral("sam-session-open-path:") +
                                    QDir::cleanPath(params.value(QStringLiteral("sessionPath")).toString());
            const QJsonObject snapshot = m_pendingFileTargetPaths.value(pathKey).toObject();
            const QString binding = snapshot.value(QStringLiteral("imageBound")).toBool()
                                        ? QStringLiteral("会话绑定图像 %1×%2")
                                              .arg(snapshot.value(QStringLiteral("imageWidth")).toInt())
                                              .arg(snapshot.value(QStringLiteral("imageHeight")).toInt())
                                        : QStringLiteral("未绑定图像，保留当前画面");
            summaryLines << QStringLiteral("在活动 SAM 窗口打开 %1 个对象的会话 %2（%3）；替换当前会话并清除 "
                                           "Undo/Redo、未确认点/框提示、预测预览和候选；会创建 SAM 后端临时图像快照，"
                                           "快照在被替换或对话框销毁时自动删除")
                                .arg(snapshot.value(QStringLiteral("objectCount")).toInt())
                                .arg(snapshot.value(QStringLiteral("sessionPath")).toString(), binding);
            if (snapshot.value(QStringLiteral("legacyImageBindingUnverified")).toBool())
                summaryLines << QStringLiteral("警告：旧会话无像素摘要，无法验证图像内容历史");
        } else if (name == QLatin1String("set_data_source_visibility")) {
            summaryLines << QStringLiteral("设置数据源 %1 可见=%2 (GUI 临时状态)")
                                .arg(params.value(QStringLiteral("dataSourceId")).toString(),
                                     params.value(QStringLiteral("visible")).toBool() ? QStringLiteral("true")
                                                                                      : QStringLiteral("false"));
        } else {
            summaryLines << QStringLiteral("%1 %2").arg(name,
                                                        QString(QJsonDocument(params).toJson(QJsonDocument::Compact)));
        }
        const QString directTarget =
            m_pendingFileTargetPaths.value(QStringLiteral("call:") + tc.value(QStringLiteral("id")).toString())
                .toString();
        const QJsonObject imageSnapshot =
            m_pendingFileTargetPaths.value(QStringLiteral("sam-image:") + tc.value(QStringLiteral("id")).toString())
                .toObject();
        const QJsonObject cameraSnapshot =
            m_pendingFileTargetPaths.value(QStringLiteral("camera-call:") + tc.value(QStringLiteral("id")).toString())
                .toObject();
        const QJsonObject projectInputSnapshot =
            m_pendingFileTargetPaths.value(QStringLiteral("project-input:") + QString::number(callIndex)).toObject();
        const QJsonObject knowledgeSnapshot =
            m_pendingFileTargetPaths
                .value(QStringLiteral("knowledge-call:") + tc.value(QStringLiteral("id")).toString())
                .toObject();
        const QJsonObject dataSourceImportSnapshot =
            m_pendingFileTargetPaths.value(QStringLiteral("data-source-import:%1").arg(callIndex)).toObject();
        const QStringList effects =
            sideEffectsForToolCall(name, params, m_pendingFileTargetPaths, directTarget, imageSnapshot, cameraSnapshot,
                                   projectInputSnapshot, knowledgeSnapshot, dataSourceImportSnapshot);
        for (const QString& effect : effects) {
            const bool implicitProjectSave =
                effect.contains(QLatin1String("(implicit current project save before switch)"));
            if (implicitProjectSave && implicitProjectSaveDisclosed)
                continue;
            if (implicitProjectSave)
                implicitProjectSaveDisclosed = true;
            sideEffects.append(effect);
        }
    }
    QJsonObject context{
        {"summary", summaryLines.join(QStringLiteral("; "))},
        {"projectName", m_pendingProjectName},
        {"projectPath", m_pendingProjectPath},
        {"projectVersion", QJsonObject{{"filePath", m_pendingProjectPath},
                                       {"contentFingerprint", QString::fromLatin1(m_pendingProjectFingerprint)},
                                       {"undoIndex", m_pendingUndoIndex},
                                       {"undoCount", m_pendingUndoCount}}},
        {"sideEffects", sideEffects}};
    if (!undoableIfSuccessful)
        context.insert(QStringLiteral("reversibilityLabel"), QStringLiteral("不可撤销：Agent Undo 不会回滚外部副作用"));
    if (m_pendingResumeSnapshotValid) {
        context.insert(
            QStringLiteral("executionSnapshot"),
            QJsonObject{{QStringLiteral("runId"), m_pendingResumeRunId},
                        {QStringLiteral("sessionId"), m_pendingResumeSessionId},
                        {QStringLiteral("state"), m_pendingResumeState},
                        {QStringLiteral("pauseEpoch"), QString::number(m_pendingResumeLifecycleGeneration)}});
    }
    return QJsonObject{{"confirmationId", m_pendingConfirmationId},
                       {"tools", pendingToolCallsForUiAndBridge(m_pendingToolCalls)},
                       {"context", context}};
}

} // namespace DeepLux

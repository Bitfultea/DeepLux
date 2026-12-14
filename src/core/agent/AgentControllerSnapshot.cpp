#include "AgentActor.h"
#include "AgentAuditLog.h"
#include "AgentBridge.h"
#include "AgentController.h"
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

namespace DeepLux::AgentControllerDetail {

int takeElapsedMs(QJsonObject& result) {
    const QJsonValue value = result.value(QStringLiteral("_elapsedMs"));
    if (!value.isDouble())
        return -1;
    result.remove(QStringLiteral("_elapsedMs"));
    return value.toInt(-1);
}

bool isImageProducingTool(const QString& toolName) {
    static const QSet<QString> tools{QStringLiteral("capture_viewport_image"), QStringLiteral("export_node_output")};
    return tools.contains(toolName);
}

QString safeToolErrorText(const QString& errorCode) {
    static const QMap<QString, QString> descriptions = {
        {QStringLiteral("INVALID_PARAM"), QStringLiteral("参数无效")},
        {QStringLiteral("MISSING_PARAM"), QStringLiteral("缺少必需参数")},
        {QStringLiteral("INSTANCE_NOT_FOUND"), QStringLiteral("模块实例不存在")},
        {QStringLiteral("PLUGIN_NOT_FOUND"), QStringLiteral("插件未找到")},
        {QStringLiteral("PLUGIN_NOT_LOADED"), QStringLiteral("插件未加载")},
        {QStringLiteral("PERMISSION_DENIED"), QStringLiteral("当前权限不允许此操作")},
        {QStringLiteral("SKIPPED_DUE_TO_PREVIOUS_ERROR"), QStringLiteral("因前序调用失败而未执行")},
        {QStringLiteral("UNKNOWN_TOOL"), QStringLiteral("工具不可用")},
        {QStringLiteral("RUN_NOT_FOUND"), QStringLiteral("运行记录不存在")},
        {QStringLiteral("SAVE_FAILED"), QStringLiteral("保存失败")},
        {QStringLiteral("OPEN_FAILED"), QStringLiteral("打开工程失败")},
        {QStringLiteral("NO_PROJECT"), QStringLiteral("当前没有打开工程")},
        {QStringLiteral("FLOW_UNAVAILABLE"), QStringLiteral("当前不支持按 flowId 选择流程")},
    };
    return descriptions.value(errorCode, QStringLiteral("工具执行失败"));
}

QString toolOutcomeLabel(const ToolOutcome& outcome) {
    const QString errorCode = outcome.result.value(QStringLiteral("errorCode")).toString();
    if (outcome.denied || errorCode == QLatin1String("PERMISSION_DENIED") || errorCode == QLatin1String("UNKNOWN_TOOL"))
        return QStringLiteral("未执行（权限拒绝或工具不可用，%1）")
            .arg(errorCode.isEmpty() ? QStringLiteral("UNKNOWN_TOOL") : errorCode);
    if (!outcome.executed)
        return QStringLiteral("未执行（%1，%2）")
            .arg(safeToolErrorText(errorCode), errorCode.isEmpty() ? QStringLiteral("UNKNOWN_ERROR") : errorCode);
    if (outcome.result.value(QStringLiteral("status")) == QLatin1String("uncertain"))
        return QStringLiteral("结果不确定（禁止自动重试）");
    if (outcome.result.contains(QStringLiteral("error")))
        return QStringLiteral("执行失败（%1：%2）")
            .arg(errorCode.isEmpty() ? QStringLiteral("UNKNOWN_ERROR") : errorCode, safeToolErrorText(errorCode));

    const QString status = outcome.result.value(QStringLiteral("status")).toString();
    if (status == QLatin1String("no_op"))
        return QStringLiteral("无操作");
    if (status == QLatin1String("started") || status == QLatin1String("pending") ||
        status == QLatin1String("stopping") || status == QLatin1String("resumed"))
        return QStringLiteral("已受理/进行中（%1）").arg(status);

    static const QStringList synchronousStatuses = {
        QStringLiteral("added"),     QStringLiteral("created"),      QStringLiteral("updated"),
        QStringLiteral("renamed"),   QStringLiteral("removed"),      QStringLiteral("moved"),
        QStringLiteral("connected"), QStringLiteral("disconnected"), QStringLiteral("saved"),
        QStringLiteral("deleted"),   QStringLiteral("reset"),        QStringLiteral("completed"),
        QStringLiteral("success"),   QStringLiteral("valid"),        QStringLiteral("valid_with_warnings"),
        QStringLiteral("paused"),    QStringLiteral("cancelled"),    QStringLiteral("rejected"),
    };
    if (status.isEmpty())
        return QStringLiteral("调用已返回");
    if (synchronousStatuses.contains(status))
        return QStringLiteral("已完成");
    return QStringLiteral("调用已返回（状态未确认：%1）").arg(status);
}

QString batchFailureSummary(const QString& heading, const QList<ToolOutcome>& outcomes, bool sideEffectsMayRemain) {
    QStringList lines;
    lines.reserve(outcomes.size() + 1);
    lines.append(heading);
    if (sideEffectsMayRemain)
        lines.append(QStringLiteral("已发生的副作用未自动回滚。"));
    for (int i = 0; i < outcomes.size(); ++i) {
        const ToolOutcome& outcome = outcomes.at(i);
        const QString callId = outcome.callId.isEmpty() ? QStringLiteral("(无 callId)") : outcome.callId;
        const QString tool = outcome.toolName.isEmpty() ? QStringLiteral("(未知工具)") : outcome.toolName;
        lines.append(QStringLiteral("%1. %2 · %3 · %4").arg(i + 1).arg(callId, tool, toolOutcomeLabel(outcome)));
    }
    return lines.join(QLatin1Char('\n'));
}

bool isReadOnlyToolName(const QString& toolName) {
    static const QStringList readOnlyTools = {
        "get_flow_state",
        "get_available_plugins",
        "get_module_params_schema",
        "get_run_results",
        "get_module_output",
        "wait_for_run",
        "read_documentation",
        "list_knowledge_documents",
        "preview_knowledge_document",
        "open_system_settings",
        "open_global_variables_dialog",
        "open_sam_environment_setup",
        "open_sam_annotator_dialog",
        "open_sam_image_picker_for_user",
        "open_user_login_dialog",
        "open_agent_settings_dialog",
        "open_about_dialog",
        "open_knowledge_base_dialog",
        "get_annotation_session",
        "list_global_variables",
        "get_global_variable",
        "list_data_sources",
        "list_recent_projects",
        "list_active_annotation_objects",
        "list_active_annotation_categories",
        "get_active_annotation_prompt_status",
        "get_data_source_view_state",
        "set_log_level_filter",
        "select_log_panel_tab",
        "scroll_agent_chat_to_latest",
        "set_workspace_panel_visibility",
        "set_inspector_pinned",
        "set_inspector_collapsed",
        "set_inspector_visibility",
        "set_primary_viewport_zoom",
        "set_primary_viewport_point_size",
        "set_primary_viewport_display_mode",
        "set_point_cloud_render_mode",
        "close_viewport",
        "list_viewports",
        "get_quick_measurement_status",
        "select_flow_module",
        "validate_flow",
        "validate_workflow",
        "get_node_runtime_outputs",
        "get_execution_logs",
        "capture_viewport_image",
        "export_node_output",
        "list_cameras",
        "get_camera_discovery_targets",
        "get_camera_discovery_operation",
        "get_camera_details",
        "get_camera_operation",
        "list_communications",
    };
    return readOnlyTools.contains(toolName);
}

QString toolCallName(const QJsonObject& tc) {
    QString name = tc["name"].toString();
    if (name.isEmpty())
        name = tc["function"].toObject()["name"].toString();
    return name;
}

QString permissionLevelName(AgentController::PermissionLevel level) {
    switch (level) {
    case AgentController::PermissionLevel::Observer:
        return QStringLiteral("Observer");
    case AgentController::PermissionLevel::Advisor:
        return QStringLiteral("Advisor");
    case AgentController::PermissionLevel::Autopilot:
        return QStringLiteral("Autopilot");
    }
    return QStringLiteral("Unknown");
}

QJsonObject toolCallParams(const QJsonObject& tc, bool* valid) {
    if (valid)
        *valid = true;
    QJsonValue arguments = tc.value(QStringLiteral("arguments"));
    if (arguments.isUndefined())
        arguments = tc.value(QStringLiteral("function")).toObject().value(QStringLiteral("arguments"));
    if (arguments.isUndefined())
        return {};
    if (arguments.isObject())
        return arguments.toObject();
    if (arguments.isString()) {
        QJsonParseError error;
        const QJsonDocument document = QJsonDocument::fromJson(arguments.toString().toUtf8(), &error);
        if (error.error == QJsonParseError::NoError && document.isObject())
            return document.object();
    }
    if (valid)
        *valid = false;
    return {};
}

QJsonArray pendingToolCallsForUiAndBridge(const QJsonArray& calls) {
    QJsonArray safeCalls;
    for (const QJsonValue& value : calls) {
        QJsonObject call = value.toObject();
        if (toolCallName(call) == QLatin1String("edit_active_annotation_masks")) {
            const QJsonObject params = toolCallParams(call);
            QJsonObject safeParams{
                {QStringLiteral("operation"), params.value(QStringLiteral("operation"))},
                {QStringLiteral("objectIds"), params.value(QStringLiteral("objectIds"))},
                {QStringLiteral("strokePointCount"), params.value(QStringLiteral("strokePoints")).toArray().size()}};
            if (params.contains(QStringLiteral("radiusPx")))
                safeParams.insert(QStringLiteral("radiusPx"), params.value(QStringLiteral("radiusPx")));
            if (call.contains(QStringLiteral("name"))) {
                call.insert(QStringLiteral("arguments"), safeParams);
            } else {
                QJsonObject function = call.value(QStringLiteral("function")).toObject();
                function.insert(QStringLiteral("arguments"), safeParams);
                call.insert(QStringLiteral("function"), function);
            }
        } else if (toolCallName(call) == QLatin1String("edit_active_annotation_categories")) {
            const QJsonObject params = toolCallParams(call);
            QJsonObject safeParams{{QStringLiteral("operation"), params.value(QStringLiteral("operation"))}};
            for (const QString& key :
                 {QStringLiteral("category"), QStringLiteral("objectIds"), QStringLiteral("label")}) {
                if (params.contains(key))
                    safeParams.insert(key, params.value(key));
            }
            if (call.contains(QStringLiteral("name"))) {
                call.insert(QStringLiteral("arguments"), safeParams);
            } else {
                QJsonObject function = call.value(QStringLiteral("function")).toObject();
                function.insert(QStringLiteral("arguments"), safeParams);
                call.insert(QStringLiteral("function"), function);
            }
        }
        safeCalls.append(call);
    }
    return safeCalls;
}

QJsonObject auditParamsForTool(const QString& toolName, const QJsonObject& params) {
    if (toolName == QLatin1String("save_viewport_snapshot_for_user"))
        return {{QStringLiteral("viewportId"), params.value(QStringLiteral("viewportId"))}};
    if (toolName == QLatin1String("open_data_source_folder_for_user"))
        return {{QStringLiteral("dataSourceId"), params.value(QStringLiteral("dataSourceId"))}};
    if (toolName == QLatin1String("open_user_knowledge_folder_for_user"))
        return {};
    if (toolName == QLatin1String("open_global_variables_dialog"))
        return {};
    if (toolName == QLatin1String("list_active_annotation_categories")) {
        QJsonObject safe;
        if (params.contains(QStringLiteral("offset")))
            safe.insert(QStringLiteral("offset"), params.value(QStringLiteral("offset")));
        if (params.contains(QStringLiteral("limit")))
            safe.insert(QStringLiteral("limit"), params.value(QStringLiteral("limit")));
        return safe;
    }
    if (toolName == QLatin1String("edit_active_annotation_categories")) {
        QJsonObject safe{{QStringLiteral("operation"), params.value(QStringLiteral("operation"))}};
        for (const QString& key : {QStringLiteral("category"), QStringLiteral("objectIds"), QStringLiteral("label")}) {
            if (params.contains(key))
                safe.insert(key, params.value(key));
        }
        return safe;
    }
    if (toolName == QLatin1String("get_active_annotation_prompt_status") ||
        toolName == QLatin1String("cancel_active_annotation_prompt"))
        return {};
    if (toolName == QLatin1String("save_active_annotation_session"))
        return {{QStringLiteral("outputPath"), params.value(QStringLiteral("outputPath"))}};
    if (toolName == QLatin1String("open_active_annotation_session"))
        return {{QStringLiteral("sessionPath"), params.value(QStringLiteral("sessionPath"))}};
    if (toolName == QLatin1String("list_active_annotation_objects")) {
        QJsonObject safe;
        if (params.contains(QStringLiteral("offset")))
            safe.insert(QStringLiteral("offset"), params.value(QStringLiteral("offset")));
        if (params.contains(QStringLiteral("limit")))
            safe.insert(QStringLiteral("limit"), params.value(QStringLiteral("limit")));
        return safe;
    }
    if (toolName == QLatin1String("edit_active_annotation_masks")) {
        QJsonObject safe{
            {QStringLiteral("operation"), params.value(QStringLiteral("operation"))},
            {QStringLiteral("objectIds"), params.value(QStringLiteral("objectIds"))},
            {QStringLiteral("strokePointCount"), params.value(QStringLiteral("strokePoints")).toArray().size()}};
        if (params.contains(QStringLiteral("radiusPx")))
            safe.insert(QStringLiteral("radiusPx"), params.value(QStringLiteral("radiusPx")));
        return safe;
    }
    if (toolName == QLatin1String("select_flow_module")) {
        return QJsonObject{{QStringLiteral("instanceId"), params.value(QStringLiteral("instanceId"))}};
    }
    if (toolName == QLatin1String("display_data_source_in_dedicated_viewport"))
        return QJsonObject{{QStringLiteral("dataSourceId"), params.value(QStringLiteral("dataSourceId"))}};
    if (toolName == QLatin1String("set_workspace_panel_visibility")) {
        return QJsonObject{{QStringLiteral("panel"), params.value(QStringLiteral("panel"))},
                           {QStringLiteral("visible"), params.value(QStringLiteral("visible"))}};
    }
    if (toolName == QLatin1String("set_log_level_filter")) {
        return QJsonObject{{QStringLiteral("minimumLevel"), params.value(QStringLiteral("minimumLevel"))}};
    }
    if (toolName == QLatin1String("set_theme"))
        return QJsonObject{{QStringLiteral("theme"), params.value(QStringLiteral("theme"))}};
    if (toolName == QLatin1String("open_system_settings"))
        return {};
    if (toolName == QLatin1String("set_inspector_pinned")) {
        const QJsonValue pinned = params.value(QStringLiteral("pinned"));
        return pinned.isBool() ? QJsonObject{{QStringLiteral("pinned"), pinned}} : QJsonObject();
    }
    if (toolName == QLatin1String("set_inspector_collapsed")) {
        const QJsonValue collapsed = params.value(QStringLiteral("collapsed"));
        return collapsed.isBool() ? QJsonObject{{QStringLiteral("collapsed"), collapsed}} : QJsonObject();
    }
    if (toolName == QLatin1String("set_inspector_visibility")) {
        const QJsonValue visible = params.value(QStringLiteral("visible"));
        return visible.isBool() ? QJsonObject{{QStringLiteral("visible"), visible}} : QJsonObject();
    }
    if (toolName == QLatin1String("close_viewport")) {
        const QJsonValue viewportId = params.value(QStringLiteral("viewportId"));
        return viewportId.isString() && !viewportId.toString().trimmed().isEmpty()
                   ? QJsonObject{{QStringLiteral("viewportId"), viewportId}}
                   : QJsonObject();
    }
    if (toolName == QLatin1String("copy_data_source_path_to_clipboard")) {
        const QJsonValue dataSourceId = params.value(QStringLiteral("dataSourceId"));
        return dataSourceId.isString() && !dataSourceId.toString().trimmed().isEmpty()
                   ? QJsonObject{{QStringLiteral("dataSourceId"), dataSourceId}}
                   : QJsonObject();
    }
    if (toolName == QLatin1String("set_primary_viewport_zoom"))
        return QJsonObject{{QStringLiteral("action"), params.value(QStringLiteral("action"))}};
    if (toolName == QLatin1String("set_primary_viewport_point_size")) {
        const QJsonValue sizeValue = params.value(QStringLiteral("size"));
        if (!sizeValue.isDouble())
            return {};
        const double size = sizeValue.toDouble();
        if (!std::isfinite(size) || size < 1.0 || size > 8.0 || std::abs(size * 10.0 - std::round(size * 10.0)) > 1e-8)
            return {};
        return QJsonObject{{QStringLiteral("size"), size}};
    }
    if (toolName == QLatin1String("set_primary_viewport_display_mode")) {
        const QString mode = params.value(QStringLiteral("mode")).toString();
        return mode == QLatin1String("2d") || mode == QLatin1String("3d") ? QJsonObject{{QStringLiteral("mode"), mode}}
                                                                          : QJsonObject();
    }
    if (toolName == QLatin1String("set_point_cloud_render_mode")) {
        const QString mode = params.value(QStringLiteral("mode")).toString();
        static const QStringList modes{QStringLiteral("uniform"), QStringLiteral("rgb"),
                                       QStringLiteral("height"),  QStringLiteral("intensity"),
                                       QStringLiteral("normal"),  QStringLiteral("blinn_phong")};
        return modes.contains(mode) ? QJsonObject{{QStringLiteral("mode"), mode}} : QJsonObject();
    }
    if (toolName == QLatin1String("select_log_panel_tab")) {
        return QJsonObject{{QStringLiteral("tab"), params.value(QStringLiteral("tab"))}};
    }
    if (toolName == QLatin1String("scroll_agent_chat_to_latest"))
        return {};
    if (toolName == QLatin1String("list_recent_projects"))
        return {};
    if (toolName == QLatin1String("clear_runtime_logs"))
        return {};
    if (toolName == QLatin1String("export_annotation_session")) {
        return QJsonObject{
            {QStringLiteral("sessionPath"), params.value(QStringLiteral("sessionPath"))},
            {QStringLiteral("format"), params.value(QStringLiteral("format"))},
            {QStringLiteral("outputPath"), params.value(QStringLiteral("outputPath"))},
            {QStringLiteral("categoryCount"), params.value(QStringLiteral("categories")).toArray().size()}};
    }
    if (toolName == QLatin1String("transform_annotation_session")) {
        return QJsonObject{{QStringLiteral("sessionPath"), params.value(QStringLiteral("sessionPath"))},
                           {QStringLiteral("outputPath"), params.value(QStringLiteral("outputPath"))},
                           {QStringLiteral("operation"), params.value(QStringLiteral("operation"))},
                           {QStringLiteral("objectCount"), params.value(QStringLiteral("objectIds")).toArray().size()}};
    }
    if (toolName == QLatin1String("list_global_variables")) {
        QJsonObject safe;
        if (params.contains(QStringLiteral("type")))
            safe.insert(QStringLiteral("type"), params.value(QStringLiteral("type")));
        return safe;
    }
    if (toolName == QLatin1String("get_global_variable") || toolName == QLatin1String("create_global_variable") ||
        toolName == QLatin1String("set_global_variable") || toolName == QLatin1String("remove_global_variable")) {
        QJsonObject safe;
        if (params.contains(QStringLiteral("name")))
            safe.insert(QStringLiteral("name"), params.value(QStringLiteral("name")));
        if (params.contains(QStringLiteral("type")))
            safe.insert(QStringLiteral("type"), params.value(QStringLiteral("type")));
        return safe;
    }
    return params;
}

QJsonObject preConfirmationParameterError(const QString& toolName, const QJsonObject& params) {
    if (toolName == QLatin1String("save_viewport_snapshot_for_user")) {
        const QJsonValue viewportId = params.value(QStringLiteral("viewportId"));
        if (params.size() != 1 || !viewportId.isString() || viewportId.toString().trimmed().isEmpty())
            return {{QStringLiteral("error"), QStringLiteral("Only a non-empty viewportId parameter is accepted")},
                    {QStringLiteral("errorCode"), QStringLiteral("INVALID_PARAM")},
                    {QStringLiteral("retryable"), false}};
    }
    if (toolName == QLatin1String("open_data_source_folder_for_user")) {
        const QJsonValue dataSourceId = params.value(QStringLiteral("dataSourceId"));
        if (params.size() != 1 || !dataSourceId.isString() || dataSourceId.toString().trimmed().isEmpty())
            return {{QStringLiteral("error"), QStringLiteral("Only a non-empty dataSourceId parameter is accepted")},
                    {QStringLiteral("errorCode"), QStringLiteral("INVALID_PARAM")},
                    {QStringLiteral("retryable"), false}};
    }
    if (toolName == QLatin1String("open_user_knowledge_folder_for_user") && !params.isEmpty())
        return {{QStringLiteral("error"), QStringLiteral("This knowledge folder action does not accept parameters")},
                {QStringLiteral("errorCode"), QStringLiteral("INVALID_PARAM")},
                {QStringLiteral("retryable"), false}};
    if (toolName == QLatin1String("open_global_variables_dialog") && !params.isEmpty())
        return {{QStringLiteral("error"), QStringLiteral("This global variables action does not accept parameters")},
                {QStringLiteral("errorCode"), QStringLiteral("INVALID_PARAM")},
                {QStringLiteral("retryable"), false}};
    return {};
}

QString compactAuditParams(const QString& toolName, const QJsonObject& params) {
    return QString(QJsonDocument(auditParamsForTool(toolName, params)).toJson(QJsonDocument::Compact));
}

QString compactAuditResultParams(const QString& toolName, const QJsonObject& params, const QJsonObject& result) {
    QJsonObject auditParams = auditParamsForTool(toolName, params);
    if (toolName == QLatin1String("save_active_annotation_session") &&
        result.value(QStringLiteral("status")) == QLatin1String("saved")) {
        for (const QString& key : {QStringLiteral("objectCount"), QStringLiteral("bytes"), QStringLiteral("sha256")})
            auditParams.insert(key, result.value(key));
    }
    if (toolName == QLatin1String("open_active_annotation_session") &&
        result.value(QStringLiteral("status")) == QLatin1String("opened")) {
        for (const QString& key :
             {QStringLiteral("objectCount"), QStringLiteral("imageWidth"), QStringLiteral("imageHeight"),
              QStringLiteral("imageBound"), QStringLiteral("legacyImageBindingUnverified")})
            auditParams.insert(key, result.value(key));
    }
    return QString(QJsonDocument(auditParams).toJson(QJsonDocument::Compact));
}

QString variableSnapshotKey(int callIndex) {
    return QStringLiteral("variable-call-index:") + QString::number(callIndex);
}

QJsonArray uniqueToolCallIds(const QJsonArray& calls) {
    QSet<QString> seen;
    QJsonArray uniqueCalls;
    for (const QJsonValue& value : calls) {
        QJsonObject call = value.toObject();
        QString id = call.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty() || seen.contains(id)) {
            do {
                id = QStringLiteral("deeplux-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
            } while (seen.contains(id));
            call.insert(QStringLiteral("id"), id);
        }
        seen.insert(id);
        uniqueCalls.append(call);
    }
    return uniqueCalls;
}

bool isDangerousToolName(const QString& toolName) {
    return ToolSchema::instance().findTool(toolName).dangerous;
}

// 阶段1 §5（F13）保守口径：流程执行入口可间接触发文件删除/写入、PLC/网络写，
// Autopilot 也必须确认；阶段 5 再按流程实际副作用精细判定
bool isExecutionEntryPoint(const QString& toolName, const QJsonObject& params) {
    return toolName == QLatin1String("run_flow") || toolName == QLatin1String("step_once") ||
           toolName == QLatin1String("resume_flow") ||
           (toolName == QLatin1String("tune_node_and_verify") &&
            params.value(QStringLiteral("runMode")).toString(QStringLiteral("flow")) == QLatin1String("flow"));
}

// 阶段1 §6：undoable 由实际命令能力决定——仅压入 QUndoStack 的工程编辑命令可撤销；
// 保存/网络/推理/设备/执行/工程切换类动作一律不可撤销，不因"非只读"就显示可撤销
bool isUndoCapableToolName(const QString& toolName) {
    static const QStringList undoCapable = {
        "add_module",          "remove_module",   "move_module",        "set_module_position", "rename_module",
        "set_module_enabled",  "set_breakpoint",  "set_module_note",    "set_param",           "set_module_params",
        "reset_module_params", "connect_modules", "disconnect_modules",
    };
    return undoCapable.contains(toolName);
}

bool isUndoableChange(const QString& toolName, const QJsonObject& result) {
    const QString status = result.value(QStringLiteral("status")).toString();
    return !result.contains(QStringLiteral("error")) && status != QStringLiteral("no_op") &&
           status != QStringLiteral("already_connected") && isUndoCapableToolName(toolName);
}

QString confirmedToolAuditOutcome(const QJsonObject& result) {
    if (result.value(QStringLiteral("errorCode")) == QLatin1String("CONFIRMATION_EXPIRED"))
        return QStringLiteral("expired");
    if (result.value(QStringLiteral("status")) == QLatin1String("uncertain"))
        return QStringLiteral("uncertain");
    if (result.value(QStringLiteral("status")) == QLatin1String("cancelled"))
        return QStringLiteral("cancelled");
    if (result.value(QStringLiteral("status")) == QLatin1String("open_requested"))
        return QStringLiteral("open_requested");
    if (result.contains(QStringLiteral("error")))
        return QStringLiteral("error");
    if (result.value(QStringLiteral("status")) == QLatin1String("pending"))
        return QStringLiteral("pending");
    return QStringLiteral("success");
}

// 阶段1 §4：按工具与参数声明副作用（确认内容具体化；设备目标细化属阶段 5）
QString safeSamServerOrigin(const QString& serverUrl) {
    const QUrl url(serverUrl);
    if (!url.isValid() || url.scheme().isEmpty() || url.host().isEmpty())
        return QStringLiteral("<invalid>");

    const QString scheme = url.scheme().toLower();
    int port = url.port();
    if (port < 0) {
        if (scheme == QLatin1String("http"))
            port = 80;
        else if (scheme == QLatin1String("https"))
            port = 443;
    }
    QString host = url.host();
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        host = QLatin1Char('[') + host + QLatin1Char(']');
    const QString effectivePort = port >= 0 ? QString::number(port) : QStringLiteral("<unknown>");
    return QStringLiteral("%1://%2:%3").arg(scheme, host, effectivePort);
}

QString resolvedFileTargetPath(const QString& configuredPath) {
    return PathUtils::resolveFileTargetPath(configuredPath);
}

QJsonObject currentProjectSaveTargetSnapshot(const Project* project) {
    if (!project)
        return {};
    const QString configuredPath = project->filePath();
    const QString resolvedTarget =
        configuredPath.trimmed().isEmpty() ? QString() : resolvedFileTargetPath(configuredPath);
    return QJsonObject{{QStringLiteral("configuredPath"), configuredPath},
                       {QStringLiteral("resolvedTarget"), resolvedTarget}};
}

bool hasImplicitProjectSaveTarget(const QString& toolName, const QJsonObject& params, const Project* project) {
    if ((toolName != QLatin1String("create_project") && toolName != QLatin1String("open_project")) ||
        params.value(QStringLiteral("onUnsaved")).toString(QStringLiteral("cancel")) != QLatin1String("save") ||
        !project || !project->isModified())
        return false;
    const QJsonObject target = currentProjectSaveTargetSnapshot(project);
    return !target.value(QStringLiteral("configuredPath")).toString().trimmed().isEmpty() &&
           !target.value(QStringLiteral("resolvedTarget")).toString().isEmpty();
}

QString directFileTargetPath(const QString& toolName, const QJsonObject& params, const Project* project) {
    QString configuredPath;
    if (toolName == QLatin1String("save_project")) {
        configuredPath = params.value(QStringLiteral("path")).toString();
        if (configuredPath.isEmpty() && project)
            configuredPath = project->filePath();
    } else if (toolName == QLatin1String("sam_annotate")) {
        configuredPath = params.value(QStringLiteral("sessionPath")).toString();
    }
    if (configuredPath.isEmpty())
        return {};
    return resolvedFileTargetPath(configuredPath);
}

QJsonObject fileHashSnapshot(const QString& path) {
    const QFileInfo info(path);
    QJsonObject snapshot{{QStringLiteral("path"), info.absoluteFilePath()},
                         {QStringLiteral("resolvedPath"), info.canonicalFilePath()},
                         {QStringLiteral("readable"), false}};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return snapshot;

    bool fileIdentityAvailable = false;
    QString fileIdentity;
#ifdef Q_OS_UNIX
    struct stat fileStatus {};
    if (fstat(file.handle(), &fileStatus) == 0) {
        fileIdentity = QStringLiteral("%1:%2").arg(QString::number(static_cast<qulonglong>(fileStatus.st_dev)),
                                                   QString::number(static_cast<qulonglong>(fileStatus.st_ino)));
        fileIdentityAvailable = true;
    }
#elif defined(Q_OS_WIN)
    const intptr_t nativeHandle = _get_osfhandle(file.handle());
    BY_HANDLE_FILE_INFORMATION fileInfo{};
    if (nativeHandle != -1 && GetFileInformationByHandle(reinterpret_cast<HANDLE>(nativeHandle), &fileInfo)) {
        fileIdentity = QStringLiteral("%1:%2:%3")
                           .arg(fileInfo.dwVolumeSerialNumber)
                           .arg(fileInfo.nFileIndexHigh, 8, 16, QLatin1Char('0'))
                           .arg(fileInfo.nFileIndexLow, 8, 16, QLatin1Char('0'));
        fileIdentityAvailable = true;
    }
#endif

    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 byteCount = 0;
    constexpr qint64 kChunkBytes = 1024 * 1024;
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(kChunkBytes);
        if (chunk.isEmpty() && file.error() != QFileDevice::NoError)
            return snapshot;
        if (chunk.isEmpty())
            break;
        hash.addData(chunk);
        byteCount += chunk.size();
    }
    if (file.error() != QFileDevice::NoError)
        return snapshot;

    snapshot.insert(QStringLiteral("readable"), true);
    snapshot.insert(QStringLiteral("byteCount"), byteCount);
    snapshot.insert(QStringLiteral("sha256"), QString::fromLatin1(hash.result().toHex()));
    snapshot.insert(QStringLiteral("fileIdentityAvailable"), fileIdentityAvailable);
    if (fileIdentityAvailable)
        snapshot.insert(QStringLiteral("fileIdentity"), fileIdentity);
    return snapshot;
}

QString projectInputSideEffect(const QString& configuredPath, const QJsonObject& snapshot) {
    QString effect = QStringLiteral("project_input:%1").arg(configuredPath);
    const QString resolvedPath = snapshot.value(QStringLiteral("resolvedPath")).toString();
    if (!resolvedPath.isEmpty() && QDir::cleanPath(QFileInfo(configuredPath).absoluteFilePath()) != resolvedPath)
        effect += QStringLiteral(" resolved_target=%1").arg(resolvedPath);
    if (snapshot.value(QStringLiteral("readable")).toBool()) {
        effect += QStringLiteral(" bytes=%1 sha256=%2")
                      .arg(snapshot.value(QStringLiteral("byteCount")).toVariant().toLongLong())
                      .arg(snapshot.value(QStringLiteral("sha256")).toString().left(12));
    } else {
        effect += QStringLiteral(" snapshot=unavailable");
    }
    return effect;
}

QJsonObject pluginLifecycleSnapshot(const PluginManager& manager, const QString& name) {
    const PluginInfo info = manager.pluginInfo(name);
    const bool found = !info.name.isEmpty();
    QJsonObject snapshot{{QStringLiteral("found"), found},
                         {QStringLiteral("name"), info.name},
                         {QStringLiteral("id"), info.id},
                         {QStringLiteral("category"), info.category},
                         {QStringLiteral("loaded"), manager.isPluginLoaded(name)}};
    if (!found)
        return snapshot;

    const QFileInfo metadataInfo(info.path);
    const QString metadataPath = metadataInfo.absoluteFilePath();
    snapshot.insert(QStringLiteral("metadataPath"), metadataPath);
    snapshot.insert(QStringLiteral("metadata"), fileHashSnapshot(metadataPath));

    const QDir pluginDir(metadataInfo.absolutePath());
    QStringList filters;
#ifdef Q_OS_WIN
    filters << QStringLiteral("*.dll");
#else
    filters << QStringLiteral("*.so");
#endif
    QJsonArray binaries;
    const QStringList libraryNames = pluginDir.entryList(filters, QDir::Files, QDir::Name);
    for (const QString& libraryName : libraryNames) {
        const QString libraryPath = pluginDir.filePath(libraryName);
        QJsonObject binary = fileHashSnapshot(libraryPath);
        binary.insert(QStringLiteral("name"), libraryName);
        binaries.append(binary);
    }
    snapshot.insert(QStringLiteral("binaries"), binaries);
    return snapshot;
}

bool pluginLifecycleSnapshotIsHashable(const QJsonObject& snapshot) {
    if (!snapshot.value(QStringLiteral("found")).toBool())
        return true;
    const auto hasSha256 = [](const QJsonObject& file) {
        return file.value(QStringLiteral("readable")).toBool() &&
               file.value(QStringLiteral("sha256")).toString().size() == 64;
    };
    if (!hasSha256(snapshot.value(QStringLiteral("metadata")).toObject()))
        return false;
    for (const QJsonValue& value : snapshot.value(QStringLiteral("binaries")).toArray()) {
        if (!hasSha256(value.toObject()))
            return false;
    }
    return true;
}

bool pluginLifecycleTargetsAreHashable(const QJsonObject& targets) {
    for (auto it = targets.constBegin(); it != targets.constEnd(); ++it) {
        if (it.key().startsWith(QLatin1String("plugin:")) && !pluginLifecycleSnapshotIsHashable(it.value().toObject()))
            return false;
    }
    return true;
}

bool containsInvalidatedExecutionImageSnapshot(const QJsonObject& targets) {
    for (auto it = targets.constBegin(); it != targets.constEnd(); ++it) {
        if (it.key().startsWith(QLatin1String("module-input-image:")) &&
            it.value().toObject().value(QStringLiteral("source")) == QLatin1String("execution_context_invalidated"))
            return true;
    }
    return false;
}

QString pluginLifecycleSideEffect(const QString& toolName, const QString& name, const QJsonObject& snapshot) {
    QString effect =
        QStringLiteral("%1:%2").arg(toolName == QLatin1String("load_module_plugin") ? QStringLiteral("plugin_load")
                                                                                    : QStringLiteral("plugin_unload"),
                                    name);
    if (!snapshot.value(QStringLiteral("found")).toBool())
        return effect;

    effect +=
        QStringLiteral(" target=%1 metadataSha256=%2 loaded=%3")
            .arg(snapshot.value(QStringLiteral("metadataPath")).toString(),
                 snapshot.value(QStringLiteral("metadata"))
                         .toObject()
                         .value(QStringLiteral("sha256"))
                         .toString()
                         .isEmpty()
                     ? QStringLiteral("unavailable")
                     : snapshot.value(QStringLiteral("metadata"))
                           .toObject()
                           .value(QStringLiteral("sha256"))
                           .toString()
                           .left(12),
                 snapshot.value(QStringLiteral("loaded")).toBool() ? QStringLiteral("true") : QStringLiteral("false"));
    const QJsonArray binaries = snapshot.value(QStringLiteral("binaries")).toArray();
    for (const QJsonValue& value : binaries) {
        const QJsonObject binary = value.toObject();
        const QString digest = binary.value(QStringLiteral("sha256")).toString();
        effect += QStringLiteral(" binary=%1 sha256=%2")
                      .arg(binary.value(QStringLiteral("path")).toString(),
                           digest.isEmpty() ? QStringLiteral("unavailable") : digest.left(12));
    }
    return effect;
}

QJsonObject samImageSnapshotForPath(const QString& configuredPath) {
    QJsonObject snapshot{{QStringLiteral("configuredPath"), configuredPath}, {QStringLiteral("readable"), false}};
    if (configuredPath.isEmpty())
        return snapshot;

    const QString targetPath = resolvedFileTargetPath(configuredPath);
    snapshot.insert(QStringLiteral("targetPath"), targetPath);
    QFile file(configuredPath);
    if (targetPath.isEmpty() || !file.open(QIODevice::ReadOnly))
        return snapshot;

    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 byteCount = 0;
    constexpr qint64 kChunkBytes = 1024 * 1024;
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(kChunkBytes);
        if (chunk.isEmpty() && file.error() != QFileDevice::NoError)
            return snapshot;
        if (chunk.isEmpty())
            break;
        hash.addData(chunk);
        byteCount += chunk.size();
    }
    if (file.error() != QFileDevice::NoError || resolvedFileTargetPath(configuredPath) != targetPath)
        return snapshot;

    snapshot.insert(QStringLiteral("readable"), true);
    snapshot.insert(QStringLiteral("byteCount"), byteCount);
    snapshot.insert(QStringLiteral("sha256"), QString::fromLatin1(hash.result().toHex()));
    return snapshot;
}

QJsonObject samImageSnapshotForCachedInput(const QString& configuredPath, const QString& targetModuleId,
                                           const ImageData& image) {
    QJsonObject snapshot{{QStringLiteral("configuredPath"), configuredPath},
                         {QStringLiteral("source"), QStringLiteral("cached_input")},
                         {QStringLiteral("targetModuleId"), targetModuleId},
                         {QStringLiteral("readable"), false}};
    QImage pixels = image.toQImage().convertToFormat(QImage::Format_RGBA8888);
    if (pixels.isNull())
        return snapshot;

    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArray::number(pixels.width()));
    hash.addData("x", 1);
    hash.addData(QByteArray::number(pixels.height()));
    for (int row = 0; row < pixels.height(); ++row)
        hash.addData(reinterpret_cast<const char*>(pixels.constScanLine(row)), pixels.bytesPerLine());
    snapshot.insert(QStringLiteral("readable"), true);
    snapshot.insert(QStringLiteral("width"), pixels.width());
    snapshot.insert(QStringLiteral("height"), pixels.height());
    snapshot.insert(QStringLiteral("byteCount"), pixels.sizeInBytes());
    snapshot.insert(QStringLiteral("sha256"), QString::fromLatin1(hash.result().toHex()));
    return snapshot;
}

QJsonObject samImageSnapshotForPendingPipelineInput(const QString& configuredPath, const QString& targetModuleId) {
    return {{QStringLiteral("configuredPath"), configuredPath},
            {QStringLiteral("source"), QStringLiteral("pipeline_input_not_materialized")},
            {QStringLiteral("targetModuleId"), targetModuleId},
            {QStringLiteral("readable"), false}};
}

QJsonObject samImageSnapshotForInvalidatedContext(const QString& configuredPath, const QString& targetModuleId) {
    return {{QStringLiteral("configuredPath"), configuredPath},
            {QStringLiteral("source"), QStringLiteral("execution_context_invalidated")},
            {QStringLiteral("targetModuleId"), targetModuleId},
            {QStringLiteral("readable"), false}};
}

QSet<QString> grabImageFileSourcesFeedingSamPredict(const Project* project,
                                                    const QString& targetSamPredictId = QString()) {
    QSet<QString> sourceIds;
    if (!project)
        return sourceIds;

    PluginManager& plugins = PluginManager::instance();
    const QList<ModuleInstance> projectModules = project->modules();
    QHash<QString, QString> pluginIds;
    QHash<QString, bool> enabled;
    QList<QString> samPredictIds;
    QHash<QString, ModuleInstance> instanceById;
    QHash<QString, PluginInfo> pluginInfoByInstance;
    for (const ModuleInstance& instance : projectModules) {
        const PluginInfo info = plugins.pluginInfo(instance.moduleId);
        const QString pluginId = info.id;
        instanceById.insert(instance.id, instance);
        pluginInfoByInstance.insert(instance.id, info);
        pluginIds.insert(instance.id, pluginId);
        enabled.insert(instance.id, instance.enabled);
        if (instance.enabled && pluginId == QLatin1String("com.deeplux.plugin.sampredict") &&
            (targetSamPredictId.isEmpty() || targetSamPredictId == instance.id))
            samPredictIds.append(instance.id);
    }

    QHash<QString, QStringList> parentsByChild;
    const auto imagePortMatches = [](const QList<PortSpec>& ports, const QString& configuredPort, int legacyIndex) {
        int imageIndex = -1;
        for (int i = 0; i < ports.size(); ++i) {
            if (ports[i].id == QLatin1String("image")) {
                imageIndex = i;
                break;
            }
        }
        if (!configuredPort.isEmpty())
            return configuredPort == QLatin1String("image") && imageIndex >= 0;
        return imageIndex >= 0 && legacyIndex == imageIndex;
    };
    for (const ModuleConnection& connection : project->connections()) {
        if (connection.edgeType != QLatin1String("data"))
            continue;
        if (!instanceById.contains(connection.fromModuleId) || !instanceById.contains(connection.toModuleId))
            continue;
        const ModuleInstance sourceInstance = instanceById.value(connection.fromModuleId);
        const ModuleInstance targetInstance = instanceById.value(connection.toModuleId);
        const PluginInfo sourceInfo = pluginInfoByInstance.value(sourceInstance.id);
        const PluginInfo targetInfo = pluginInfoByInstance.value(targetInstance.id);
        const bool disabledSourcePassesImage = !sourceInstance.enabled && connection.fromPort == QLatin1String("image");
        const bool disabledTargetPassesImage = !targetInstance.enabled && connection.toPort == QLatin1String("image");
        const bool imageOutput = imagePortMatches(sourceInfo.outputPorts, connection.fromPort, connection.fromOutput) ||
                                 disabledSourcePassesImage;
        const bool imageInput =
            imagePortMatches(targetInfo.inputPorts, connection.toPort, connection.toInput) || disabledTargetPassesImage;
        if (!imageOutput || !imageInput)
            continue;
        parentsByChild[connection.toModuleId].append(connection.fromModuleId);
    }

    QSet<QString> visited;
    while (!samPredictIds.isEmpty()) {
        const QString currentId = samPredictIds.takeFirst();
        if (visited.contains(currentId))
            continue;
        visited.insert(currentId);
        for (const QString& parentId : parentsByChild.value(currentId)) {
            if (enabled.value(parentId) && pluginIds.value(parentId) == QLatin1String("com.deeplux.plugin.grabimage"))
                sourceIds.insert(parentId);
            if (!visited.contains(parentId))
                samPredictIds.append(parentId);
        }
    }
    return sourceIds;
}

QHash<QString, QStringList> samPredictConsumersByGrabImageSource(const Project* project) {
    QHash<QString, QStringList> consumers;
    if (!project)
        return consumers;

    PluginManager& plugins = PluginManager::instance();
    const QList<ModuleInstance> modules = project->modules();
    for (const ModuleInstance& instance : modules) {
        if (!instance.enabled ||
            plugins.pluginInfo(instance.moduleId).id != QLatin1String("com.deeplux.plugin.sampredict"))
            continue;
        for (const QString& sourceId : grabImageFileSourcesFeedingSamPredict(project, instance.id))
            consumers[sourceId].append(instance.id);
    }
    return consumers;
}

QString samImageSideEffect(const QString& configuredPath, const QJsonObject& snapshot) {
    QString effect = QStringLiteral("sam_input_image:%1")
                         .arg(configuredPath.isEmpty() ? QStringLiteral("<未配置>") : configuredPath);
    const QString source = snapshot.value(QStringLiteral("source")).toString();
    if (source == QLatin1String("execution_context_invalidated")) {
        effect += QStringLiteral(" source=execution_context_invalidated:%1 image_snapshot=unavailable")
                      .arg(snapshot.value(QStringLiteral("targetModuleId")).toString());
        return effect;
    }
    if (source == QLatin1String("pipeline_input_not_materialized")) {
        effect += QStringLiteral(" source=pipeline_input_pending:%1 image_snapshot=not_materialized")
                      .arg(snapshot.value(QStringLiteral("targetModuleId")).toString());
        return effect;
    }
    if (source == QLatin1String("cached_input")) {
        effect += QStringLiteral(" source=cached_input_for:%1")
                      .arg(snapshot.value(QStringLiteral("targetModuleId")).toString());
        if (snapshot.value(QStringLiteral("readable")).toBool()) {
            effect += QStringLiteral(" dimensions=%1x%2 pixel_bytes=%3 image_sha256=%4")
                          .arg(snapshot.value(QStringLiteral("width")).toInt())
                          .arg(snapshot.value(QStringLiteral("height")).toInt())
                          .arg(snapshot.value(QStringLiteral("byteCount")).toVariant().toLongLong())
                          .arg(snapshot.value(QStringLiteral("sha256")).toString().left(12));
        } else {
            effect += QStringLiteral(" image_snapshot=unavailable");
        }
        return effect;
    }
    const QString targetPath = snapshot.value(QStringLiteral("targetPath")).toString();
    if (!targetPath.isEmpty() && QDir::cleanPath(QFileInfo(configuredPath).absoluteFilePath()) != targetPath)
        effect += QStringLiteral(" resolved_image_target=%1").arg(targetPath);
    if (snapshot.value(QStringLiteral("readable")).toBool()) {
        effect += QStringLiteral(" bytes=%1 image_sha256=%2")
                      .arg(snapshot.value(QStringLiteral("byteCount")).toVariant().toLongLong())
                      .arg(snapshot.value(QStringLiteral("sha256")).toString().left(12));
    } else {
        effect += QStringLiteral(" image_snapshot=unavailable");
    }
    return effect;
}

QJsonObject cameraCycleCapabilitySnapshot(const Project* project) {
    QJsonObject snapshots;
    if (!project)
        return snapshots;

    CameraManager& cameras = CameraManager::instance();
    const bool queryAvailable = QThread::currentThread() == cameras.thread();
    const int pendingDiscoveries = queryAvailable ? cameras.pendingDiscoveryCount() : -1;
    PluginManager& plugins = PluginManager::instance();
    for (const ModuleInstance& instance : project->modules()) {
        if (!instance.enabled ||
            plugins.pluginInfo(instance.moduleId).id != QLatin1String("com.deeplux.plugin.grabimage"))
            continue;

        PluginManager::ModulePtr module = plugins.createManagedModule(instance.moduleId);
        QJsonObject effective = module ? module->defaultParams() : QJsonObject();
        for (auto it = instance.params.begin(); it != instance.params.end(); ++it)
            effective.insert(it.key(), it.value());
        const bool sourceResolved = effective.contains(QStringLiteral("grabSource"));
        const QString source = effective.value(QStringLiteral("grabSource")).toString();
        if (sourceResolved && source != QLatin1String("Camera"))
            continue;

        const QString configuredDeviceId = effective.value(QStringLiteral("cameraId")).toString().trimmed();
        QString resolvedDeviceId = configuredDeviceId;
        bool asyncCapable = false;
        QJsonObject targetSnapshot;
        if (queryAvailable && sourceResolved) {
            if (!configuredDeviceId.isEmpty()) {
                asyncCapable = cameras.supportsAsyncOperations(configuredDeviceId);
                targetSnapshot = cameras.cameraLifecycleSnapshot(configuredDeviceId);
            } else {
                for (const CameraStatus& status : cameras.knownCameras()) {
                    if ((status.state == CameraState::Connected || status.state == CameraState::Grabbing) &&
                        cameras.hasAsyncCameraSession(status.deviceId)) {
                        resolvedDeviceId = status.deviceId;
                        asyncCapable = true;
                        targetSnapshot = cameras.cameraLifecycleSnapshot(status.deviceId);
                        break;
                    }
                }
            }
        }
        snapshots.insert(QStringLiteral("camera-cycle:") + instance.id,
                         QJsonObject{{QStringLiteral("instanceId"), instance.id},
                                     {QStringLiteral("source"), source},
                                     {QStringLiteral("sourceResolved"), sourceResolved},
                                     {QStringLiteral("configuredDeviceId"), configuredDeviceId},
                                     {QStringLiteral("resolvedDeviceId"), resolvedDeviceId},
                                     {QStringLiteral("queryAvailable"), queryAvailable},
                                     {QStringLiteral("asyncCapable"), asyncCapable},
                                     {QStringLiteral("targetSnapshot"), targetSnapshot},
                                     {QStringLiteral("pendingDiscoveries"), pendingDiscoveries}});
    }
    return snapshots;
}

QJsonObject cameraExecutionSnapshot(const QString& toolName, const Project* project) {
    QJsonObject result{{QStringLiteral("complete"), false},
                       {QStringLiteral("mayRepeat"), false},
                       {QStringLiteral("candidates"), QJsonArray{}}};
    if (!project)
        return result;

    RunExecutionCandidates execution;
    if (toolName == QLatin1String("run_flow"))
        execution = RunEngine::instance().runExecutionCandidates();
    else if (toolName == QLatin1String("step_once"))
        execution = RunEngine::instance().stepExecutionCandidates();
    else if (toolName == QLatin1String("resume_flow"))
        execution = RunEngine::instance().resumeExecutionCandidates();
    else
        return result;

    bool loadedPlanMatches =
        execution.project == project && execution.projectFingerprint == project->executionFingerprint();
    if (!loadedPlanMatches && toolName == QLatin1String("resume_flow") && execution.project == project) {
        loadedPlanMatches = RunEngine::instance().isPaused();
    }
    if (!loadedPlanMatches) {
        execution.moduleIds.clear();
        execution.complete = false;
        execution.mayRepeat = false;
    }

    // A fresh, unloaded project can be analyzed exactly only when it has no
    // graph edges and every enabled module is sequential. Never reuse a stale
    // runtime plan or guess a connected graph's next node.
    if (!execution.complete && !loadedPlanMatches && toolName != QLatin1String("resume_flow") &&
        project->connections().isEmpty()) {
        const QList<ModuleInstance> modules = project->modules();
        bool sequentialPlan = true;
        for (const ModuleInstance& instance : modules) {
            if (!instance.enabled)
                continue;
            PluginManager::ModulePtr module = PluginManager::instance().createManagedModule(instance.moduleId);
            if (!module || module->flowControlType() != ControlFlowType::Sequential) {
                sequentialPlan = false;
                break;
            }
            execution.moduleIds.append(instance.id);
        }
        if (sequentialPlan) {
            execution.complete = true;
        } else {
            execution.moduleIds.clear();
        }
        if (toolName == QLatin1String("step_once") && sequentialPlan) {
            const auto firstEnabled = std::find_if(modules.cbegin(), modules.cend(),
                                                   [](const ModuleInstance& instance) { return instance.enabled; });
            execution.moduleIds.clear();
            if (firstEnabled != modules.cend())
                execution.moduleIds.append(firstEnabled->id);
        }
    }

    result.insert(QStringLiteral("complete"), execution.complete);
    result.insert(QStringLiteral("mayRepeat"), execution.mayRepeat);
    QJsonArray moduleIds;
    for (const QString& moduleId : execution.moduleIds)
        moduleIds.append(moduleId);
    result.insert(QStringLiteral("moduleIds"), moduleIds);
    PluginManager& plugins = PluginManager::instance();
    CameraManager& cameras = CameraManager::instance();
    const bool queryAvailable = QThread::currentThread() == cameras.thread();
    const QList<ModuleInstance> projectModules = project->modules();
    QJsonArray candidates;
    for (const QString& moduleId : execution.moduleIds) {
        const auto instanceIt =
            std::find_if(projectModules.cbegin(), projectModules.cend(), [&moduleId](const ModuleInstance& instance) {
                return instance.id == moduleId && instance.enabled;
            });
        if (instanceIt == projectModules.cend() ||
            plugins.pluginInfo(instanceIt->moduleId).id != QLatin1String("com.deeplux.plugin.grabimage"))
            continue;

        PluginManager::ModulePtr module = plugins.createManagedModule(instanceIt->moduleId);
        QJsonObject effective = module ? module->defaultParams() : QJsonObject();
        for (auto it = instanceIt->params.begin(); it != instanceIt->params.end(); ++it)
            effective.insert(it.key(), it.value());
        const QString source = effective.value(QStringLiteral("grabSource")).toString();
        if (effective.contains(QStringLiteral("grabSource")) && source != QLatin1String("Camera"))
            continue;

        const QString deviceId = effective.value(QStringLiteral("cameraId")).toString().trimmed();
        QJsonObject lifecycle;
        bool asyncCapable = false;
        bool hasAsyncSession = false;
        if (queryAvailable && !deviceId.isEmpty()) {
            asyncCapable = cameras.supportsAsyncOperations(deviceId);
            lifecycle = cameras.cameraLifecycleSnapshot(deviceId);
            hasAsyncSession = cameras.hasAsyncCameraSession(deviceId);
        } else if (queryAvailable && deviceId.isEmpty()) {
            for (const CameraStatus& status : cameras.knownCameras()) {
                if ((status.state == CameraState::Connected || status.state == CameraState::Grabbing) &&
                    cameras.hasAsyncCameraSession(status.deviceId)) {
                    asyncCapable = true;
                    hasAsyncSession = true;
                    lifecycle = cameras.cameraLifecycleSnapshot(status.deviceId);
                    break;
                }
            }
        }
        candidates.append(
            QJsonObject{{QStringLiteral("instanceId"), instanceIt->id},
                        {QStringLiteral("deviceId"), deviceId},
                        {QStringLiteral("resolvedDeviceId"), lifecycle.value(QStringLiteral("deviceId"))},
                        {QStringLiteral("sourceResolved"), effective.contains(QStringLiteral("grabSource"))},
                        {QStringLiteral("queryAvailable"), queryAvailable},
                        {QStringLiteral("asyncCapable"), asyncCapable},
                        {QStringLiteral("hasAsyncSession"), hasAsyncSession},
                        {QStringLiteral("lifecycle"), lifecycle}});
    }
    result.insert(QStringLiteral("candidates"), candidates);
    return result;
}

QJsonObject fileTargetPathsForCalls(const QJsonArray& calls, const Project* project) {
    QJsonObject targets;
    if (project) {
        PluginManager& plugins = PluginManager::instance();
        int executionCallIndex = 0;
        for (const QJsonValue& value : calls) {
            const QJsonObject call = value.toObject();
            const QString toolName = toolCallName(call);
            if (hasImplicitProjectSaveTarget(toolName, toolCallParams(call), project))
                targets.insert(QStringLiteral("project-save-current"), currentProjectSaveTargetSnapshot(project));
            if (toolName != QLatin1String("run_flow") && toolName != QLatin1String("step_once") &&
                toolName != QLatin1String("resume_flow"))
                continue;
            const QJsonObject executionSnapshot = cameraExecutionSnapshot(toolName, project);
            targets.insert(QStringLiteral("camera-execution:%1").arg(executionCallIndex++), executionSnapshot);
            QSet<QString> executionModuleIds;
            for (const QJsonValue& value : executionSnapshot.value(QStringLiteral("moduleIds")).toArray())
                executionModuleIds.insert(value.toString());
            const bool executionScopeKnown = executionSnapshot.value(QStringLiteral("complete")).toBool();
            const bool isRunFlowOnce =
                toolName == QLatin1String("run_flow") &&
                toolCallParams(call).value(QStringLiteral("mode")).toString(QStringLiteral("once")) ==
                    QLatin1String("once");
            const QJsonObject runFlowParams = toolCallParams(call);
            const bool isBoundedRunFlowCycle =
                toolName == QLatin1String("run_flow") &&
                runFlowParams.value(QStringLiteral("mode")).toString() == QLatin1String("cycle") &&
                runFlowParams.value(QStringLiteral("maxCycles")).toInt() > 0;
            const bool isMultiCycleRunFlow =
                isBoundedRunFlowCycle && runFlowParams.value(QStringLiteral("maxCycles")).toInt() > 1;
            if (isMultiCycleRunFlow) {
                const QJsonObject cameraSnapshots = cameraCycleCapabilitySnapshot(project);
                for (auto it = cameraSnapshots.begin(); it != cameraSnapshots.end(); ++it)
                    targets.insert(it.key(), it.value());
            }
            const bool capturesSamInput = isRunFlowOnce || isBoundedRunFlowCycle ||
                                          toolName == QLatin1String("step_once") ||
                                          toolName == QLatin1String("resume_flow");
            const QHash<QString, QStringList> samImageConsumers =
                capturesSamInput ? samPredictConsumersByGrabImageSource(project) : QHash<QString, QStringList>();
            for (const ModuleInstance& instance : project->modules()) {
                const QString pluginId = plugins.pluginInfo(instance.moduleId).id;
                if (pluginId == QLatin1String("com.deeplux.plugin.folder")) {
                    PluginManager::ModulePtr module = plugins.createManagedModule(instance.moduleId);
                    QJsonObject effective = module ? module->defaultParams() : QJsonObject();
                    for (auto it = instance.params.begin(); it != instance.params.end(); ++it)
                        effective.insert(it.key(), it.value());
                    const QString folderOperation = effective.value(QStringLiteral("operation")).toString();
                    const QString configuredPath = effective.value(QStringLiteral("folderPath")).toString();
                    if (folderOperation == QLatin1String("Delete") || folderOperation == QLatin1String("Create")) {
                        targets.insert(
                            QStringLiteral("folder-config:") + instance.id,
                            QJsonObject{{QStringLiteral("operation"), folderOperation},
                                        {QStringLiteral("configuredPath"), configuredPath},
                                        {QStringLiteral("targetExistsAtApproval"), QFileInfo(configuredPath).isDir()},
                                        {QStringLiteral("resolvedTarget"),
                                         configuredPath.trimmed().isEmpty() ? QString()
                                                                            : resolvedFileTargetPath(configuredPath)}});
                        if (!configuredPath.trimmed().isEmpty())
                            targets.insert(QStringLiteral("module:") + instance.id,
                                           resolvedFileTargetPath(configuredPath));
                    }
                } else if (pluginId == QLatin1String("com.deeplux.plugin.writetext") ||
                           pluginId == QLatin1String("com.deeplux.plugin.savedata") ||
                           pluginId == QLatin1String("com.deeplux.plugin.saveimage")) {
                    PluginManager::ModulePtr module = plugins.createManagedModule(instance.moduleId);
                    QJsonObject effective = module ? module->defaultParams() : QJsonObject();
                    for (auto it = instance.params.begin(); it != instance.params.end(); ++it)
                        effective.insert(it.key(), it.value());
                    const QString configuredPath = effective.value(QStringLiteral("filePath")).toString();
                    if (!configuredPath.trimmed().isEmpty()) {
                        const QString resolvedTarget = resolvedFileTargetPath(configuredPath);
                        targets.insert(QStringLiteral("module:") + instance.id, resolvedTarget);
                        targets.insert(QStringLiteral("file-output-config:") + instance.id,
                                       QJsonObject{{QStringLiteral("instanceId"), instance.id},
                                                   {QStringLiteral("pluginId"), pluginId},
                                                   {QStringLiteral("params"), effective},
                                                   {QStringLiteral("configuredPath"), configuredPath},
                                                   {QStringLiteral("resolvedTarget"), resolvedTarget}});
                    }
                }

                if (samImageConsumers.contains(instance.id) &&
                    pluginId == QLatin1String("com.deeplux.plugin.grabimage")) {
                    PluginManager::ModulePtr module = plugins.createManagedModule(instance.moduleId);
                    QJsonObject effective = module ? module->defaultParams() : QJsonObject();
                    for (auto it = instance.params.begin(); it != instance.params.end(); ++it)
                        effective.insert(it.key(), it.value());
                    if (effective.value(QStringLiteral("grabSource")).toString() == QLatin1String("Path")) {
                        const QString configuredPath = effective.value(QStringLiteral("filePath")).toString();
                        const bool mayUseCurrentOutput =
                            toolName == QLatin1String("step_once") || toolName == QLatin1String("resume_flow");
                        for (const QString& targetModuleId : samImageConsumers.value(instance.id)) {
                            QJsonObject snapshot;
                            ImageData cachedInput;
                            const RunEngine::CurrentImageInputSnapshot inputSnapshot =
                                mayUseCurrentOutput ? RunEngine::instance().currentExecutionModuleImageInput(
                                                          targetModuleId, instance.id, cachedInput)
                                                    : RunEngine::CurrentImageInputSnapshot::NoContext;
                            if (inputSnapshot == RunEngine::CurrentImageInputSnapshot::ContextChanged) {
                                snapshot = samImageSnapshotForInvalidatedContext(configuredPath, targetModuleId);
                            } else if (inputSnapshot == RunEngine::CurrentImageInputSnapshot::NoContext ||
                                       inputSnapshot == RunEngine::CurrentImageInputSnapshot::UpstreamNotExecuted) {
                                snapshot = samImageSnapshotForPath(configuredPath);
                            } else if (inputSnapshot == RunEngine::CurrentImageInputSnapshot::Available) {
                                snapshot = samImageSnapshotForCachedInput(configuredPath, targetModuleId, cachedInput);
                            } else {
                                snapshot = samImageSnapshotForPendingPipelineInput(configuredPath, targetModuleId);
                            }
                            const bool inputStillPending = snapshot.value(QStringLiteral("source")) ==
                                                           QLatin1String("pipeline_input_not_materialized");
                            if (executionScopeKnown && !executionModuleIds.contains(instance.id) &&
                                !executionModuleIds.contains(targetModuleId) && !inputStillPending)
                                continue;
                            targets.insert(QStringLiteral("module-input-image:") + instance.id + QLatin1Char(':') +
                                               targetModuleId,
                                           snapshot);
                        }
                    }
                }
            }
        }
    }
    for (int callIndex = 0; callIndex < calls.size(); ++callIndex) {
        const QJsonObject call = calls.at(callIndex).toObject();
        const QString toolName = toolCallName(call);
        if (toolName == QLatin1String("import_data_source")) {
            const QString callId = call.value(QStringLiteral("id")).toString();
            QJsonObject snapshot = fileHashSnapshot(toolCallParams(call).value(QStringLiteral("path")).toString());
            snapshot.insert(QStringLiteral("callId"), callId);
            snapshot.insert(QStringLiteral("projectRuntimeIdentity"),
                            project ? static_cast<qint64>(project->runtimeIdentity()) : 0);
            QJsonObject projectBaseline = project ? project->toJson() : QJsonObject();
            QJsonObject fingerprintInput = projectBaseline;
            fingerprintInput.remove(QStringLiteral("modified"));
            const QByteArray projectHash =
                project ? QCryptographicHash::hash(QJsonDocument(fingerprintInput).toJson(QJsonDocument::Compact),
                                                   QCryptographicHash::Sha1)
                        : QByteArray();
            snapshot.insert(QStringLiteral("projectFingerprint"), QString::fromLatin1(projectHash.toHex()));
            snapshot.insert(QStringLiteral("projectBaseline"), projectBaseline);
            snapshot.insert(QStringLiteral("projectDirty"), project ? project->isModified() : false);
            snapshot.insert(QStringLiteral("dataSourceGeneration"),
                            project ? static_cast<qint64>(project->dataSourceCollectionGeneration()) : 0);
            targets.insert(QStringLiteral("data-source-import:") + QString::number(callIndex), snapshot);
        }
        if (toolName == QLatin1String("open_project")) {
            const QString path = toolCallParams(call).value(QStringLiteral("path")).toString();
            if (!path.isEmpty())
                targets.insert(QStringLiteral("project-input:") + QString::number(callIndex), fileHashSnapshot(path));
        }
        const QString callId = call.value(QStringLiteral("id")).toString();
        const QJsonObject params = toolCallParams(call);
        if (toolName == QLatin1String("export_annotation_session") && !callId.isEmpty())
            targets.insert(QStringLiteral("annotation-export:") + callId,
                           AnnotationSessionExport::confirmationSnapshot(params));
        if (toolName == QLatin1String("transform_annotation_session") && !callId.isEmpty())
            targets.insert(QStringLiteral("annotation-transform:") + callId,
                           AnnotationSessionTransform::confirmationSnapshot(params));
        if (toolName == QLatin1String("add_knowledge_document") && !callId.isEmpty()) {
            const QString sourcePath = params.value(QStringLiteral("sourcePath")).toString();
            QJsonObject snapshot = fileHashSnapshot(sourcePath);
            snapshot.insert(QStringLiteral("isSymlink"), QFileInfo(sourcePath).isSymLink());
            snapshot.insert(QStringLiteral("targetName"), QFileInfo(sourcePath).fileName());
            snapshot.insert(QStringLiteral("targetPath"),
                            QDir(AgentActor::userKnowledgeDir()).filePath(QFileInfo(sourcePath).fileName()));
            targets.insert(QStringLiteral("knowledge-call:") + callId, snapshot);
        } else if (toolName == QLatin1String("remove_knowledge_document") && !callId.isEmpty()) {
            const QString documentId = params.value(QStringLiteral("documentId")).toString();
            const QString name = documentId.startsWith(QStringLiteral("user:")) ? documentId.mid(5) : QString();
            const bool safeName = !name.isEmpty() && name != QStringLiteral(".") && name != QStringLiteral("..") &&
                                  !name.contains(QLatin1Char('/')) && !name.contains(QLatin1Char('\\')) &&
                                  QFileInfo(name).fileName() == name;
            const QString path = safeName ? QDir(AgentActor::userKnowledgeDir()).filePath(name) : QString();
            QJsonObject snapshot = safeName ? fileHashSnapshot(path) : QJsonObject();
            snapshot.insert(QStringLiteral("documentId"), documentId);
            snapshot.insert(QStringLiteral("isSymlink"), !path.isEmpty() && QFileInfo(path).isSymLink());
            targets.insert(QStringLiteral("knowledge-call:") + callId, snapshot);
        }
        if (toolName == QLatin1String("connect_camera") || toolName == QLatin1String("disconnect_camera")) {
            if (!callId.isEmpty()) {
                const QString deviceId = toolCallParams(call).value(QStringLiteral("deviceId")).toString();
                targets.insert(QStringLiteral("camera-call:") + callId,
                               CameraManager::instance().cameraLifecycleSnapshot(deviceId));
            }
            continue;
        }
        if (toolName == QLatin1String("load_module_plugin") || toolName == QLatin1String("unload_module_plugin")) {
            const QString name = toolCallParams(call).value(QStringLiteral("plugin")).toString();
            targets.insert(QStringLiteral("plugin:") + name, pluginLifecycleSnapshot(PluginManager::instance(), name));
            continue;
        }
        if (toolName != QLatin1String("save_project") && toolName != QLatin1String("sam_annotate") &&
            toolName != QLatin1String("sam_predict"))
            continue;
        const QString target = directFileTargetPath(toolName, toolCallParams(call), project);
        if (!target.isEmpty() && !callId.isEmpty())
            targets.insert(QStringLiteral("call:") + callId, target);
        if ((toolName == QLatin1String("sam_predict") || toolName == QLatin1String("sam_annotate")) &&
            !callId.isEmpty()) {
            const QString imagePath = toolCallParams(call).value(QStringLiteral("imagePath")).toString();
            targets.insert(QStringLiteral("sam-image:") + callId, samImageSnapshotForPath(imagePath));
        }
    }
    return targets;
}

QJsonObject executionSideEffectAuthorization(const QJsonObject& call, const QString& confirmationId,
                                             const QJsonObject& frozenTargets) {
    const QString toolName = toolCallName(call);
    if (toolName != QLatin1String("run_flow") && toolName != QLatin1String("step_once") &&
        toolName != QLatin1String("resume_flow"))
        return {};

    QString callId = call.value(QStringLiteral("id")).toString();
    if (callId.isEmpty())
        callId = QStringLiteral("confirmed-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QJsonObject folders;
    QJsonObject fileOutputs;
    if (const Project* project = ProjectManager::instance().currentProject()) {
        PluginManager& plugins = PluginManager::instance();
        for (const ModuleInstance& instance : project->modules()) {
            if (plugins.pluginInfo(instance.moduleId).id != QLatin1String("com.deeplux.plugin.folder"))
                continue;
            const QJsonObject approved = frozenTargets.value(QStringLiteral("folder-config:") + instance.id).toObject();
            if (approved.isEmpty())
                continue;
            const QString operation = approved.value(QStringLiteral("operation")).toString();
            const QString configuredPath = approved.value(QStringLiteral("configuredPath")).toString();
            QString executionTarget;
            if (operation == QLatin1String("Delete") && QFileInfo(configuredPath).isDir())
                executionTarget = frozenTargets.value(QStringLiteral("module:") + instance.id).toString();
            else if (operation == QLatin1String("Create"))
                executionTarget = frozenTargets.value(QStringLiteral("module:") + instance.id).toString();
            folders.insert(instance.id, QJsonObject{{QStringLiteral("operation"), operation},
                                                    {QStringLiteral("configuredPath"), configuredPath},
                                                    {QStringLiteral("targetExistsAtApproval"),
                                                     approved.value(QStringLiteral("targetExistsAtApproval")).toBool()},
                                                    {QStringLiteral("resolvedTarget"), executionTarget}});
        }
        for (const ModuleInstance& instance : project->modules()) {
            const QJsonObject approved =
                frozenTargets.value(QStringLiteral("file-output-config:") + instance.id).toObject();
            if (approved.isEmpty())
                continue;
            fileOutputs.insert(instance.id, approved);
        }
    }
    return QJsonObject{{QStringLiteral("executionAuthorizationId"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
                       {QStringLiteral("confirmationId"), confirmationId},
                       {QStringLiteral("callId"), callId},
                       {QStringLiteral("folders"), folders},
                       {QStringLiteral("fileOutputs"), fileOutputs}};
}

QStringList sideEffectsForToolCall(const QString& toolName, const QJsonObject& params,
                                   const QJsonObject& frozenFileTargets, const QString& directFileTarget,
                                   const QJsonObject& samImageSnapshot, const QJsonObject& cameraSnapshot,
                                   const QJsonObject& projectInputSnapshot, const QJsonObject& knowledgeSnapshot,
                                   const QJsonObject& dataSourceImportSnapshot) {
    QStringList effects;
    if (toolName == QLatin1String("load_module_plugin") || toolName == QLatin1String("unload_module_plugin")) {
        const QString name = params.value(QStringLiteral("plugin")).toString();
        effects << pluginLifecycleSideEffect(toolName, name,
                                             frozenFileTargets.value(QStringLiteral("plugin:") + name).toObject());
    } else if (toolName == QLatin1String("connect_camera") || toolName == QLatin1String("disconnect_camera")) {
        const QString action = toolName == QLatin1String("connect_camera") ? QStringLiteral("camera_connect")
                                                                           : QStringLiteral("camera_disconnect");
        QString effect = QStringLiteral("%1:%2").arg(action, params.value(QStringLiteral("deviceId")).toString());
        if (cameraSnapshot.value(QStringLiteral("found")).toBool()) {
            effect += QStringLiteral(" owner=%1 name=%2 serial=%3 ip=%4 state=%5 generation=%6 sessionGeneration=%7")
                          .arg(cameraSnapshot.value(QStringLiteral("ownerPluginId")).toString(),
                               cameraSnapshot.value(QStringLiteral("name")).toString(),
                               cameraSnapshot.value(QStringLiteral("serialNumber")).toString(),
                               cameraSnapshot.value(QStringLiteral("ipAddress")).toString(),
                               cameraSnapshot.value(QStringLiteral("state")).toString(),
                               cameraSnapshot.value(QStringLiteral("deviceGeneration")).toString(),
                               cameraSnapshot.value(QStringLiteral("sessionGeneration")).toString());
        } else {
            effect += QStringLiteral(" target=unavailable");
        }
        effects << effect;
    } else if (toolName == QLatin1String("set_camera_parameter")) {
        const QByteArray compactValue =
            QJsonDocument(QJsonArray{params.value(QStringLiteral("value"))}).toJson(QJsonDocument::Compact);
        effects << QStringLiteral("camera_parameter:%1:%2=%3")
                       .arg(params.value(QStringLiteral("deviceId")).toString(),
                            params.value(QStringLiteral("parameter")).toString(),
                            QString::fromUtf8(compactValue.mid(1, compactValue.size() - 2)));
    } else if (toolName == QLatin1String("discover_cameras")) {
        for (const QJsonValue& value : params.value(QStringLiteral("pluginIds")).toArray()) {
            if (value.isString())
                effects << QStringLiteral("camera_discovery:%1").arg(value.toString());
        }
    } else if (toolName == QLatin1String("save_project")) {
        QString path = params.value(QStringLiteral("path")).toString();
        if (path.isEmpty()) {
            const Project* project = ProjectManager::instance().currentProject();
            if (project)
                path = project->filePath();
        }
        if (path.isEmpty())
            path = QStringLiteral("<当前路径>");
        QString effect = QStringLiteral("file_write:%1").arg(path);
        if (!directFileTarget.isEmpty() && QDir::cleanPath(QFileInfo(path).absoluteFilePath()) != directFileTarget)
            effect += QStringLiteral(" resolved_target=%1").arg(directFileTarget);
        effects << effect;
    } else if (toolName == QLatin1String("add_knowledge_document")) {
        effects << QStringLiteral("knowledge_import:%1 -> %2")
                       .arg(knowledgeSnapshot.value(QStringLiteral("path")).toString(),
                            knowledgeSnapshot.value(QStringLiteral("targetPath")).toString());
    } else if (toolName == QLatin1String("remove_knowledge_document")) {
        effects
            << QStringLiteral("knowledge_remove:%1").arg(knowledgeSnapshot.value(QStringLiteral("path")).toString());
    } else if (toolName == QLatin1String("create_global_variable")) {
        effects << QStringLiteral("global_variable_create:%1 (%2)")
                       .arg(params.value(QStringLiteral("name")).toString(),
                            params.value(QStringLiteral("type")).toString());
    } else if (toolName == QLatin1String("set_global_variable")) {
        effects << QStringLiteral("global_variable_set:%1").arg(params.value(QStringLiteral("name")).toString());
    } else if (toolName == QLatin1String("remove_global_variable")) {
        effects << QStringLiteral("global_variable_remove:%1").arg(params.value(QStringLiteral("name")).toString());
    } else if (toolName == QLatin1String("remove_data_source_reference")) {
        effects << QStringLiteral("project_change:data_source_reference:%1; source_file=preserved")
                       .arg(params.value(QStringLiteral("dataSourceId")).toString());
    } else if (toolName == QLatin1String("import_data_source")) {
        effects << QStringLiteral("project_add_data_source:%1 (register reference only; source file unchanged)")
                       .arg(dataSourceImportSnapshot.value(QStringLiteral("resolvedPath"))
                                .toString(params.value(QStringLiteral("path")).toString()));
    } else if (toolName == QLatin1String("display_data_source")) {
        effects << QStringLiteral("gui_display_data_source:%1")
                       .arg(params.value(QStringLiteral("dataSourceId")).toString());
    } else if (toolName == QLatin1String("display_data_source_in_dedicated_viewport")) {
        effects << QStringLiteral("gui_display_data_source_in_dedicated_viewport:%1 (read-only source)")
                       .arg(params.value(QStringLiteral("dataSourceId")).toString());
    } else if (toolName == QLatin1String("open_data_source_folder_for_user")) {
        effects << QStringLiteral("desktop_file_manager_request_for_data_source:%1 (parent path hidden)")
                       .arg(params.value(QStringLiteral("dataSourceId")).toString());
    } else if (toolName == QLatin1String("open_user_knowledge_folder_for_user")) {
        effects << QStringLiteral("desktop_file_manager_request_for_user_knowledge_folder (path hidden)");
    } else if (toolName == QLatin1String("copy_data_source_path_to_clipboard")) {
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
        effects << QStringLiteral("clipboard_replace:%1 (replaces the current system clipboard)").arg(path);
    } else if (toolName == QLatin1String("set_data_source_visibility")) {
        effects << QStringLiteral("gui_set_data_source_visibility:%1:%2")
                       .arg(params.value(QStringLiteral("dataSourceId")).toString(),
                            params.value(QStringLiteral("visible")).toBool() ? QStringLiteral("true")
                                                                             : QStringLiteral("false"));
    } else if (toolName == QLatin1String("begin_quick_measurement")) {
        effects << QStringLiteral("gui_human_measurement:%1:%2:%3 (user picks only; project and files unchanged)")
                       .arg(params.value(QStringLiteral("viewportId")).toString(),
                            params.value(QStringLiteral("dimension")).toString(),
                            params.value(QStringLiteral("measurementType")).toString());
    } else if (toolName == QLatin1String("edit_active_annotation_masks")) {
        effects << QStringLiteral("gui_sam_mask_edit:%1 objects=%2 strokePointCount=%3; in-memory active session only; "
                                  "GUI undoable; project and files unchanged")
                       .arg(params.value(QStringLiteral("operation")).toString())
                       .arg(params.value(QStringLiteral("objectIds")).toArray().size())
                       .arg(params.value(QStringLiteral("strokePoints")).toArray().size());
    } else if (toolName == QLatin1String("edit_active_annotation_categories")) {
        const QString operation = params.value(QStringLiteral("operation")).toString();
        effects
            << (operation == QLatin1String("set_object_label")
                    ? QStringLiteral("gui_sam_object_labels:%1 objects=%2; in-memory session only; GUI undoable; "
                                     "project and files unchanged")
                          .arg(operation)
                          .arg(params.value(QStringLiteral("objectIds")).toArray().size())
                    : QStringLiteral("gui_sam_category_list:%1; active dialog only; not saved to disk").arg(operation));
    } else if (toolName == QLatin1String("cancel_active_annotation_prompt")) {
        effects << QStringLiteral("gui_sam_cancel_transient_prompt_prediction_and_candidates; preserves confirmed "
                                  "annotations, object masks, selection, undo/redo, image binding, project, and files");
    } else if (toolName == QLatin1String("save_active_annotation_session")) {
        const QString pathKey = QStringLiteral("sam-session-save-path:") +
                                QDir::cleanPath(params.value(QStringLiteral("outputPath")).toString());
        const QJsonObject snapshot = frozenFileTargets.value(pathKey).toObject();
        const QJsonObject target = snapshot.value(QStringLiteral("outputTarget")).toObject();
        const QString resolvedPath = QDir(target.value(QStringLiteral("outputCanonicalParent")).toString())
                                         .filePath(target.value(QStringLiteral("outputFileName")).toString());
        effects << QStringLiteral("file_create:%1 native SAM session objectCount=%2 geometry+masks+image-path-metadata "
                                  "(atomic no-replace)")
                       .arg(QDir::cleanPath(resolvedPath))
                       .arg(snapshot.value(QStringLiteral("objectCount")).toInt());
    } else if (toolName == QLatin1String("open_active_annotation_session")) {
        const QString pathKey = QStringLiteral("sam-session-open-path:") +
                                QDir::cleanPath(params.value(QStringLiteral("sessionPath")).toString());
        const QJsonObject snapshot = frozenFileTargets.value(pathKey).toObject();
        effects << QStringLiteral("gui_sam_session_replace:%1 objectCount=%2; clears prompts/candidates and SAM "
                                  "undo/redo; may create application-managed temporary backend image; source files "
                                  "unchanged")
                       .arg(snapshot.value(QStringLiteral("sessionPath")).toString())
                       .arg(snapshot.value(QStringLiteral("objectCount")).toInt());
    } else if (toolName == QLatin1String("run_flow") || toolName == QLatin1String("step_once") ||
               toolName == QLatin1String("resume_flow")) {
        if (toolName == QLatin1String("run_flow") &&
            params.value(QStringLiteral("mode")).toString(QStringLiteral("once")) == QLatin1String("cycle")) {
            effects << QStringLiteral("cycle_session:maxCycles=%1 interval=100ms")
                           .arg(params.value(QStringLiteral("maxCycles")).toInt());
        }
        effects << (toolName == QLatin1String("resume_flow")
                        ? QStringLiteral("execution:resume_paused_session_may_touch_files_devices_network")
                        : QStringLiteral("execution:may_touch_files_devices_network(流程内模块)"));
        const Project* project = ProjectManager::instance().currentProject();
        const bool isBoundedRunFlowCycle = toolName == QLatin1String("run_flow") &&
                                           params.value(QStringLiteral("mode")).toString() == QLatin1String("cycle") &&
                                           params.value(QStringLiteral("maxCycles")).toInt() > 0;
        const bool capturesSamInput =
            (toolName == QLatin1String("run_flow") &&
             params.value(QStringLiteral("mode")).toString(QStringLiteral("once")) == QLatin1String("once")) ||
            isBoundedRunFlowCycle || toolName == QLatin1String("step_once") || toolName == QLatin1String("resume_flow");
        const QHash<QString, QStringList> samImageConsumers =
            capturesSamInput ? samPredictConsumersByGrabImageSource(project) : QHash<QString, QStringList>();
        if (project) {
            PluginManager& plugins = PluginManager::instance();
            const QJsonObject executionSnapshot = cameraExecutionSnapshot(toolName, project);
            QSet<QString> executionModuleIds;
            for (const QJsonValue& value : executionSnapshot.value(QStringLiteral("moduleIds")).toArray())
                executionModuleIds.insert(value.toString());
            const bool executionScopeKnown = executionSnapshot.value(QStringLiteral("complete")).toBool();
            for (const ModuleInstance& instance : project->modules()) {
                const QString pluginId = plugins.pluginInfo(instance.moduleId).id;
                const QStringList samConsumers = samImageConsumers.value(instance.id);
                bool hasBoundSamInput = false;
                for (const QString& consumerId : samConsumers) {
                    const QString targetKey =
                        QStringLiteral("module-input-image:") + instance.id + QLatin1Char(':') + consumerId;
                    hasBoundSamInput = hasBoundSamInput || frozenFileTargets.contains(targetKey);
                }
                const bool isSamInputSourceForExecution =
                    pluginId == QLatin1String("com.deeplux.plugin.grabimage") && hasBoundSamInput;
                if (executionScopeKnown && !executionModuleIds.contains(instance.id) && !isSamInputSourceForExecution)
                    continue;
                if (pluginId != QLatin1String("com.deeplux.plugin.plcwrite") &&
                    pluginId != QLatin1String("com.deeplux.plugin.folder") &&
                    pluginId != QLatin1String("com.deeplux.plugin.grabimage") &&
                    pluginId != QLatin1String("com.deeplux.plugin.writetext") &&
                    pluginId != QLatin1String("com.deeplux.plugin.savedata") &&
                    pluginId != QLatin1String("com.deeplux.plugin.saveimage") &&
                    pluginId != QLatin1String("com.deeplux.plugin.plcread") &&
                    pluginId != QLatin1String("com.deeplux.plugin.tcpclient") &&
                    pluginId != QLatin1String("com.deeplux.plugin.tcpserver") &&
                    pluginId != QLatin1String("com.deeplux.plugin.serialport") &&
                    pluginId != QLatin1String("com.deeplux.plugin.plccommunicate") &&
                    pluginId != QLatin1String("com.deeplux.plugin.sampredict"))
                    continue;
                PluginManager::ModulePtr module = plugins.createManagedModule(instance.moduleId);
                QJsonObject effective = module ? module->defaultParams() : QJsonObject();
                for (auto it = instance.params.begin(); it != instance.params.end(); ++it)
                    effective.insert(it.key(), it.value());
                if (pluginId == QLatin1String("com.deeplux.plugin.plcwrite")) {
                    const QString host =
                        effective.value(QStringLiteral("ipAddress")).toString(QStringLiteral("<未知>"));
                    const QJsonValue port = effective.value(QStringLiteral("port"));
                    const QString portText = port.isDouble() ? QString::number(port.toInt()) : QStringLiteral("<未知>");
                    const QJsonValue configuredStart = effective.value(QStringLiteral("startAddress"));
                    const int startAddress = configuredStart.toInt(-1);
                    const QString startText = startAddress >= 0 && startAddress <= 65535 ? QString::number(startAddress)
                                                                                         : QStringLiteral("<invalid>");
                    const QString valueSource = effective.value(QStringLiteral("valueSource")).toString();
                    QString rangeDetails;
                    if (valueSource != QLatin1String("immediate")) {
                        const QString sourceLabel =
                            valueSource == QLatin1String("variable")
                                ? QStringLiteral("variable:%1")
                                      .arg(effective.value(QStringLiteral("values")).toString())
                                : QStringLiteral("unknown:%1")
                                      .arg(valueSource.isEmpty() ? QStringLiteral("<unset>") : valueSource);
                        rangeDetails = QStringLiteral("quantity=<runtime> end=<runtime> "
                                                      "range=unresolved-at-confirmation valueSource=%1")
                                           .arg(sourceLabel);
                    } else {
                        const int quantity = effective.value(QStringLiteral("values")).toArray().size();
                        const qint64 endAddress = static_cast<qint64>(startAddress) + quantity - 1;
                        const bool rangeValid = startAddress >= 0 && startAddress <= 65535 && quantity > 0 &&
                                                quantity <= 123 && endAddress <= 65535;
                        const QString endText =
                            quantity > 0 ? QString::number(endAddress) : QStringLiteral("<invalid>");
                        rangeDetails = QStringLiteral("quantity=%1 end=%2").arg(quantity).arg(endText);
                        if (!rangeValid)
                            rangeDetails += QStringLiteral(" range=invalid");
                        rangeDetails += QStringLiteral(" valueSource=immediate");
                    }
                    QString effect = QStringLiteral("plc_write:%1@%2:%3 slave=%4 address=%5 %6")
                                         .arg(instance.id, host, portText,
                                              QString::number(effective.value(QStringLiteral("slaveId")).toInt()),
                                              startText, rangeDetails);
                    effects << effect;
                } else if (pluginId == QLatin1String("com.deeplux.plugin.folder")) {
                    const QString operation = effective.value(QStringLiteral("operation")).toString();
                    const QString folderPath = effective.value(QStringLiteral("folderPath")).toString();
                    if (operation == QLatin1String("Delete")) {
                        QString effect = QStringLiteral("folder_delete:%1@%2").arg(instance.id, folderPath);
                        const QString targetKey = QStringLiteral("module:") + instance.id;
                        if (frozenFileTargets.contains(targetKey)) {
                            const QString resolvedTarget = frozenFileTargets.value(targetKey).toString();
                            if (resolvedTarget.isEmpty()) {
                                effect += QStringLiteral(" resolved_target=<unavailable>");
                            } else if (QDir::cleanPath(QFileInfo(folderPath).absoluteFilePath()) != resolvedTarget) {
                                effect += QStringLiteral(" resolved_target=%1").arg(resolvedTarget);
                            }
                        }
                        effects << effect;
                    } else if (operation == QLatin1String("Create")) {
                        QString effect = QStringLiteral("folder_create:%1@%2").arg(instance.id, folderPath);
                        const QString targetKey = QStringLiteral("module:") + instance.id;
                        if (frozenFileTargets.contains(targetKey)) {
                            const QString resolvedTarget = frozenFileTargets.value(targetKey).toString();
                            if (resolvedTarget.isEmpty()) {
                                effect += QStringLiteral(" resolved_target=<unavailable>");
                            } else if (QDir::cleanPath(QFileInfo(folderPath).absoluteFilePath()) != resolvedTarget) {
                                effect += QStringLiteral(" resolved_target=%1").arg(resolvedTarget);
                            }
                        }
                        effects << effect;
                    }
                } else if (pluginId == QLatin1String("com.deeplux.plugin.grabimage")) {
                    const QString grabSource = effective.value(QStringLiteral("grabSource")).toString();
                    if (grabSource == QLatin1String("Camera")) {
                        const QString cameraId = effective.value(QStringLiteral("cameraId")).toString();
                        const QString target =
                            cameraId.trimmed().isEmpty() ? QStringLiteral("<explicit-camera-id-required>") : cameraId;
                        const double exposure = effective.value(QStringLiteral("exposureTime")).toDouble(10000.0);
                        const double gain = effective.value(QStringLiteral("gain")).toDouble(1.0);
                        const int timeout = effective.value(QStringLiteral("grabTimeout")).toInt(5000);
                        effects << QStringLiteral("camera_capture:%1@%2 exposure=%3 gain=%4 timeout=%5ms")
                                       .arg(instance.id, target, QString::number(exposure), QString::number(gain),
                                            QString::number(timeout));
                    } else if (grabSource == QLatin1String("Path") && samImageConsumers.contains(instance.id)) {
                        const QString configuredPath = effective.value(QStringLiteral("filePath")).toString();
                        for (const QString& targetModuleId : samImageConsumers.value(instance.id)) {
                            const QString targetKey =
                                QStringLiteral("module-input-image:") + instance.id + QLatin1Char(':') + targetModuleId;
                            if (!frozenFileTargets.contains(targetKey))
                                continue;
                            effects << samImageSideEffect(configuredPath,
                                                          frozenFileTargets.value(targetKey).toObject());
                        }
                    }
                } else if (pluginId == QLatin1String("com.deeplux.plugin.writetext") ||
                           pluginId == QLatin1String("com.deeplux.plugin.savedata") ||
                           pluginId == QLatin1String("com.deeplux.plugin.saveimage")) {
                    const QString configuredPath = effective.value(QStringLiteral("filePath")).toString();
                    const QString outputPath =
                        configuredPath.isEmpty() && pluginId != QLatin1String("com.deeplux.plugin.saveimage")
                            ? QStringLiteral("<运行时输入路径或未配置>")
                        : configuredPath.isEmpty() ? QStringLiteral("<未配置>")
                                                   : configuredPath;
                    QString effect = QStringLiteral("file_write:%1").arg(outputPath);
                    const QString resolvedTarget =
                        frozenFileTargets.value(QStringLiteral("module:") + instance.id).toString();
                    if (!resolvedTarget.isEmpty() && !configuredPath.isEmpty() &&
                        QDir::cleanPath(QFileInfo(configuredPath).absoluteFilePath()) != resolvedTarget)
                        effect += QStringLiteral(" resolved_target=%1").arg(resolvedTarget);
                    if (pluginId == QLatin1String("com.deeplux.plugin.writetext")) {
                        effect += QStringLiteral(" format=text mode=%1")
                                      .arg(effective.value(QStringLiteral("appendMode")).toBool()
                                               ? QStringLiteral("append")
                                               : QStringLiteral("overwrite"));
                    } else if (pluginId == QLatin1String("com.deeplux.plugin.savedata")) {
                        const QString format =
                            effective.value(QStringLiteral("fileFormat")).toString(QStringLiteral("json"));
                        const bool appendMode = effective.value(QStringLiteral("appendMode")).toBool();
                        const QString mode = !appendMode ? QStringLiteral("overwrite")
                                             : format == QLatin1String("json")
                                                 ? QStringLiteral("merge_json_keys_if_existing_object_else_overwrite")
                                                 : QStringLiteral("append");
                        effect += QStringLiteral(" format=%1 mode=%2").arg(format, mode);
                    }
                    effects << effect;
                } else if (pluginId == QLatin1String("com.deeplux.plugin.tcpclient")) {
                    const QString host = effective.value(QStringLiteral("host")).toString(QStringLiteral("<未配置>"));
                    const QJsonValue configuredPort = effective.value(QStringLiteral("port"));
                    const QString port = configuredPort.isDouble() ? QString::number(configuredPort.toInt())
                                                                   : QStringLiteral("<未配置>");
                    const QString operation =
                        effective.value(QStringLiteral("operation")).toString(QStringLiteral("<未配置>"));
                    const int timeout = effective.value(QStringLiteral("timeout")).toInt(3000);
                    effects << QStringLiteral("tcp_client:%1@%2:%3 operation=%4 timeout=%5ms")
                                   .arg(instance.id, host, port, operation, QString::number(timeout));
                } else if (pluginId == QLatin1String("com.deeplux.plugin.tcpserver")) {
                    const QString configuredAddress =
                        effective.value(QStringLiteral("bindAddress")).toString(QStringLiteral("Any"));
                    const QString address =
                        configuredAddress == QLatin1String("LocalHost") ? QStringLiteral("127.0.0.1/loopback")
                        : configuredAddress == QLatin1String("Any")     ? QStringLiteral("0.0.0.0/all_interfaces")
                                                                        : QStringLiteral("<invalid>");
                    const QJsonValue configuredPort = effective.value(QStringLiteral("port"));
                    const QString port = configuredPort.isDouble() ? QString::number(configuredPort.toInt())
                                                                   : QStringLiteral("<invalid>");
                    const int timeout = effective.value(QStringLiteral("timeout")).toInt(5000);
                    const QString operation =
                        effective.value(QStringLiteral("operation")).toString(QStringLiteral("WriteRead"));
                    effects << QStringLiteral("tcp_server:%1@%2:%3 timeout=%4ms operation=%5")
                                   .arg(instance.id, address, port, QString::number(timeout), operation);
                } else if (pluginId == QLatin1String("com.deeplux.plugin.plcread")) {
                    const QString host =
                        effective.value(QStringLiteral("ipAddress")).toString(QStringLiteral("<未知>"));
                    const QJsonValue configuredPort = effective.value(QStringLiteral("port"));
                    const QString port =
                        configuredPort.isDouble() ? QString::number(configuredPort.toInt()) : QStringLiteral("<未知>");
                    const QString slave = QString::number(effective.value(QStringLiteral("slaveId")).toInt(1));
                    const QString startAddress =
                        QString::number(effective.value(QStringLiteral("startAddress")).toInt());
                    const QString readCount = QString::number(effective.value(QStringLiteral("readCount")).toInt(10));
                    const QString timeout = QString::number(effective.value(QStringLiteral("timeout")).toInt(3000));
                    effects << QStringLiteral("plc_read:%1@%2:%3 slave=%4 start=%5 count=%6 timeout=%7ms")
                                   .arg(instance.id, host, port, slave, startAddress, readCount, timeout);
                } else if (pluginId == QLatin1String("com.deeplux.plugin.serialport")) {
                    const QString portName =
                        effective.value(QStringLiteral("portName")).toString(QStringLiteral("<未配置>"));
                    const QString baudRate = QString::number(effective.value(QStringLiteral("baudRate")).toInt(9600));
                    const QString dataBits = QString::number(effective.value(QStringLiteral("dataBits")).toInt(8));
                    const QString parity = effective.value(QStringLiteral("parity")).toString(QStringLiteral("None"));
                    const QString stopBits =
                        effective.value(QStringLiteral("stopBits")).toString(QStringLiteral("One"));
                    const QString flowControl =
                        effective.value(QStringLiteral("flowControl")).toString(QStringLiteral("None"));
                    const QString operation =
                        effective.value(QStringLiteral("operation")).toString(QStringLiteral("WriteRead"));
                    const QString timeout = QString::number(effective.value(QStringLiteral("timeout")).toInt(100));
                    effects
                        << QStringLiteral(
                               "serial_port:%1@%2 baud=%3 data=%4 parity=%5 stop=%6 flow=%7 operation=%8 timeout=%9ms")
                               .arg(instance.id, portName, baudRate, dataBits, parity, stopBits, flowControl, operation,
                                    timeout);
                } else if (pluginId == QLatin1String("com.deeplux.plugin.plccommunicate")) {
                    const QString host =
                        effective.value(QStringLiteral("ipAddress")).toString(QStringLiteral("<未配置>"));
                    const QJsonValue configuredPort = effective.value(QStringLiteral("port"));
                    const QString port = configuredPort.isDouble() ? QString::number(configuredPort.toInt())
                                                                   : QStringLiteral("<未配置>");
                    const QString timeout = QString::number(effective.value(QStringLiteral("timeout")).toInt(3000));
                    effects << QStringLiteral("plc_communicate:%1@%2:%3 function=03 address=0 count=1 timeout=%4ms")
                                   .arg(instance.id, host, port, timeout);
                } else if (pluginId == QLatin1String("com.deeplux.plugin.sampredict")) {
                    const QString serverUrl =
                        effective.value(QStringLiteral("serverUrl")).toString(QStringLiteral("http://127.0.0.1:8990"));
                    effects << QStringLiteral("sam_predict_plugin:%1@%2 upstream_image=sent")
                                   .arg(instance.id, safeSamServerOrigin(serverUrl));
                }
            }
        }
    } else if (toolName == QLatin1String("export_annotation_session")) {
        effects << QStringLiteral("file_create:%1 format=%2 (atomic no-replace)")
                       .arg(params.value(QStringLiteral("outputPath")).toString(),
                            params.value(QStringLiteral("format")).toString());
    } else if (toolName == QLatin1String("transform_annotation_session")) {
        effects << QStringLiteral("file_create:%1 operation=%2 objects=%3 (atomic no-replace; source preserved)")
                       .arg(params.value(QStringLiteral("outputPath")).toString(),
                            params.value(QStringLiteral("operation")).toString())
                       .arg(params.value(QStringLiteral("objectIds")).toArray().size());
    } else if (toolName == QLatin1String("sam_annotate")) {
        const QString path = params.value(QStringLiteral("sessionPath")).toString();
        QString effect = QStringLiteral("file_write:%1").arg(path);
        if (!directFileTarget.isEmpty() && QDir::cleanPath(QFileInfo(path).absoluteFilePath()) != directFileTarget)
            effect += QStringLiteral(" resolved_target=%1").arg(directFileTarget);
        effects << effect << samImageSideEffect(params.value(QStringLiteral("imagePath")).toString(), samImageSnapshot)
                << QStringLiteral("inference:sam_server");
    } else if (toolName == QLatin1String("sam_predict")) {
        const QString imagePath = params.value(QStringLiteral("imagePath")).toString(QStringLiteral("<未配置>"));
        const QString serverUrl =
            params.value(QStringLiteral("serverUrl")).toString(QStringLiteral("http://127.0.0.1:8990"));
        effects << QStringLiteral("sam_predict:image=%1 server=%2").arg(imagePath, safeSamServerOrigin(serverUrl))
                << samImageSideEffect(params.value(QStringLiteral("imagePath")).toString(), samImageSnapshot);
    } else if (toolName == QLatin1String("open_project")) {
        if (hasImplicitProjectSaveTarget(toolName, params, ProjectManager::instance().currentProject())) {
            const QJsonObject snapshot = frozenFileTargets.value(QStringLiteral("project-save-current")).toObject();
            const QString configuredPath = snapshot.value(QStringLiteral("configuredPath")).toString();
            const QString targetPath = snapshot.value(QStringLiteral("resolvedTarget")).toString();
            QString effect =
                QStringLiteral("file_write:%1 (implicit current project save before switch)").arg(configuredPath);
            if (!targetPath.isEmpty() && QDir::cleanPath(QFileInfo(configuredPath).absoluteFilePath()) != targetPath)
                effect += QStringLiteral(" resolved_target=%1").arg(targetPath);
            effects << effect;
        }
        const QString path = params.value(QStringLiteral("path")).toString();
        if (!path.isEmpty())
            effects << projectInputSideEffect(path, projectInputSnapshot);
        effects << QStringLiteral("project_switch:%1").arg(params.value("path").toString());
    } else if (toolName == QLatin1String("create_project")) {
        if (hasImplicitProjectSaveTarget(toolName, params, ProjectManager::instance().currentProject())) {
            const QJsonObject snapshot = frozenFileTargets.value(QStringLiteral("project-save-current")).toObject();
            const QString configuredPath = snapshot.value(QStringLiteral("configuredPath")).toString();
            const QString targetPath = snapshot.value(QStringLiteral("resolvedTarget")).toString();
            QString effect =
                QStringLiteral("file_write:%1 (implicit current project save before switch)").arg(configuredPath);
            if (!targetPath.isEmpty() && QDir::cleanPath(QFileInfo(configuredPath).absoluteFilePath()) != targetPath)
                effect += QStringLiteral(" resolved_target=%1").arg(targetPath);
            effects << effect;
        }
        effects << QStringLiteral("project_switch:new");
    }
    return effects;
}

// 阶段1 §2：被拒绝调用的结构化结果（进入对话与审计，保证每个 call 恰有一个结果）
QJsonObject deniedToolResult(const QString& toolName, const QString& levelName, const AgentActor* actor,
                             const QJsonObject& params) {
    if (toolName.isEmpty())
        return QJsonObject{{"error", QStringLiteral("Tool name missing in tool call")},
                           {"errorCode", QStringLiteral("UNKNOWN_TOOL")},
                           {"retryable", false}};
    const QJsonObject userPermissionError = actor ? actor->userPermissionPreflight(toolName, params) : QJsonObject();
    if (!userPermissionError.isEmpty())
        return userPermissionError;
    return QJsonObject{
        {"error", QStringLiteral("Permission denied: %1 mode does not allow '%2'").arg(levelName, toolName)},
        {"errorCode", QStringLiteral("PERMISSION_DENIED")},
        {"retryable", false}};
}

QJsonObject makeToolCall(const QString& toolName, const QJsonObject& params) {
    return QJsonObject{
        {"id", QString("manual_%1").arg(toolName)},
        {"type", "function"},
        {"name", toolName},
        {"arguments", params},
    };
}

// 阶段1 §4：工程内容指纹——序列化 sha1，可检出任何来源（Agent/GUI/迁移）的窗口期修改
QByteArray projectFingerprint(const Project* proj) {
    if (!proj)
        return {};
    return QCryptographicHash::hash(QJsonDocument(proj->toJson()).toJson(QJsonDocument::Compact),
                                    QCryptographicHash::Sha1)
        .toHex();
}

} // namespace DeepLux::AgentControllerDetail

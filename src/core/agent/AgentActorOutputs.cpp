#include "AgentActor.h"
#include "AgentController.h"
#include "AgentRunWaiter.h"
#include "AgentToolImage.h"
#include "AnnotationSessionExport.h"
#include "AnnotationSessionTransform.h"
#include "SamPredictor.h"
#include "ToolSchema.h"
#include "VisualTuningHelpers.h"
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

QJsonObject AgentActor::getModuleParamsSchema(const QJsonObject& params) {
    const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
    const QString plugin = params.value(QStringLiteral("plugin")).toString();
    if (instanceId.isEmpty() == plugin.isEmpty())
        return makeToolError("Specify exactly one of 'instanceId' or 'plugin'",
                             instanceId.isEmpty() ? QStringLiteral("MISSING_PARAM") : QStringLiteral("INVALID_PARAM"));
    PluginManager& pm = PluginManager::instance();
    std::optional<ModuleInstance> instance;
    QString moduleId = plugin;
    if (!instanceId.isEmpty()) {
        Project* project = ProjectManager::instance().currentProject();
        if (!project)
            return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));
        instance = project->moduleById(instanceId);
        if (!instance)
            return makeToolError(QString("Module not found: %1").arg(instanceId), QStringLiteral("INSTANCE_NOT_FOUND"));
        moduleId = instance->moduleId;
    }
    const PluginInfo info = pm.pluginInfo(moduleId);
    if (info.name.isEmpty())
        return makeToolError(QString("Plugin not found: %1").arg(moduleId), QStringLiteral("PLUGIN_NOT_FOUND"));
    const QString cacheKey = info.id.isEmpty() ? info.name : info.id;
    QJsonObject schema = m_schemaCache.value(cacheKey);
    if (schema.isEmpty()) {
        PluginManager::ModulePtr mod = pm.createManagedModule(info.name);
        if (!mod)
            return QJsonObject{
                {"moduleId", info.name},
                {"pluginId", info.id},
                {"version", info.version},
                {"category", info.category},
                {"name", info.name},
                {"description", info.description},
                {"loaded", info.loaded},
                {"available", false},
                {"availabilityReason", info.error.isEmpty() ? QStringLiteral("Plugin is not loaded") : info.error},
                {"parameters", info.ui.value(QStringLiteral("parameters")).toObject()},
                {"ports", QJsonObject{{"inputs", portSpecsToJson(info.inputPorts)},
                                      {"outputs", portSpecsToJson(info.outputPorts)}}},
                {"results", info.ui.value(QStringLiteral("results")).toObject()},
                {"tuningHints", VisualTuningHelpers::tuningHintsForPlugin(info.name, info.category)}};
        const QJsonObject defaults = mod->defaultParams();
        const QJsonObject uiParams = info.ui.value(QStringLiteral("parameters")).toObject();
        QJsonObject descriptors;
        QStringList keys = defaults.keys();
        for (const QString& key : uiParams.keys()) {
            if (!keys.contains(key))
                keys.append(key);
        }
        for (const QString& key : keys) {
            QJsonObject descriptor = uiParams.value(key).toObject();
            const QJsonValue value = defaults.value(key);
            const char* kind = value.isBool()     ? "boolean"
                               : value.isDouble() ? "number"
                               : value.isString() ? "string"
                               : value.isArray()  ? "array"
                               : value.isObject() ? "object"
                               : value.isNull()   ? "null"
                                                  : "unknown";
            if (descriptor.value(QStringLiteral("type")).toString().isEmpty())
                descriptor["type"] = kind;
            if (!value.isUndefined())
                descriptor["default"] = value;
            descriptor["editable"] = !descriptor.value(QStringLiteral("readOnly")).toBool();
            descriptor["nullable"] = value.isNull() || descriptor.value(QStringLiteral("nullable")).toBool();
            if (value.isArray() && !descriptor.contains(QStringLiteral("items"))) {
                const QJsonArray items = value.toArray();
                descriptor["items"] = items.isEmpty()
                                          ? QJsonObject{{"type", "unknown"}, {"note", "item type not declared"}}
                                          : QJsonObject{{"type", items.first().isDouble() ? "number" : "unknown"}};
            }
            QJsonArray options = descriptor.value(QStringLiteral("options")).toArray();
            if (options.isEmpty())
                options = descriptor.value(QStringLiteral("_options")).toArray();
            if (!options.isEmpty()) {
                QJsonArray enums;
                for (const QJsonValue& option : options)
                    enums.append(option.toObject().value(QStringLiteral("value")));
                descriptor["enum"] = enums;
                descriptor["options"] = options;
            }
            descriptors[key] = descriptor;
        }
        schema["moduleId"] = info.name;
        schema["pluginId"] = info.id;
        schema["version"] = info.version;
        schema["category"] = info.category;
        schema["loaded"] = info.loaded;
        schema["available"] = true;
        schema["name"] = mod->name();
        schema["description"] = mod->description();
        schema["defaultParams"] = defaults;
        schema["parameters"] = descriptors;
        schema["ports"] =
            QJsonObject{{"inputs", portSpecsToJson(info.inputPorts)}, {"outputs", portSpecsToJson(info.outputPorts)}};
        schema["results"] = info.ui.value(QStringLiteral("results")).toObject();
        schema["tuningHints"] = VisualTuningHelpers::tuningHintsForPlugin(info.name, info.category);
        m_schemaCache[cacheKey] = schema;
    }
    const QJsonObject current = instance ? instance->params : QJsonObject();
    QJsonObject effective = schema.value(QStringLiteral("defaultParams")).toObject();
    for (auto it = current.begin(); it != current.end(); ++it)
        effective.insert(it.key(), it.value());
    const QJsonObject staticDescriptors = schema.value(QStringLiteral("parameters")).toObject();
    QJsonObject descriptors = staticDescriptors;
    for (auto it = staticDescriptors.begin(); it != staticDescriptors.end(); ++it) {
        QJsonObject descriptor = it.value().toObject();
        const QString key = it.key();
        descriptor["hasOverride"] = current.contains(key);
        if (current.contains(key))
            descriptor["current"] = current.value(key);
        descriptor["effective"] = effective.value(key);
        const QString editor = descriptor.value(QStringLiteral("editor")).toString();
        if (editor == QStringLiteral("camera")) {
            QJsonArray cameras;
            bool selectedAvailable = false;
            const QString selected = effective.value(key).toString();
            for (const CameraStatus& camera : CameraManager::instance().knownCameras()) {
                cameras.append(QJsonObject{{"value", camera.deviceId}, {"label", camera.name}});
                selectedAvailable |= camera.deviceId == selected;
            }
            descriptor["dynamicOptions"] = cameras;
            descriptor["optionsSource"] = QStringLiteral("CameraManager.knownCameras");
            descriptor["resourceStatus"] = cameras.isEmpty()    ? QStringLiteral("unavailable")
                                           : selected.isEmpty() ? QStringLiteral("unconfigured")
                                           : selectedAvailable  ? QStringLiteral("available")
                                                                : QStringLiteral("missing");
        } else if (editor == QStringLiteral("file") || editor == QStringLiteral("folder") ||
                   editor == QStringLiteral("fileOrFolder")) {
            const QString path = effective.value(key).toString();
            descriptor["resourceStatus"] = path.isEmpty()            ? QStringLiteral("unconfigured")
                                           : QFileInfo::exists(path) ? QStringLiteral("available")
                                                                     : QStringLiteral("missing");
        }
        descriptors[key] = descriptor;
    }
    schema["parameters"] = descriptors;
    schema["currentParams"] = current;
    schema["effectiveParams"] = effective;
    const QJsonObject resultDescriptors = schema.value(QStringLiteral("results")).toObject();
    QJsonObject results;
    for (auto it = resultDescriptors.begin(); it != resultDescriptors.end(); ++it) {
        const QJsonObject result = it.value().toObject();
        const QString keyParameter = result.value(QStringLiteral("keyFromParameter")).toString();
        if (keyParameter.isEmpty()) {
            results.insert(it.key(), result);
            continue;
        }
        const QString resultKey = effective.value(keyParameter).toString();
        if (!resultKey.isEmpty())
            results.insert(resultKey, result);
    }
    schema["results"] = results;
    if (instance)
        schema["instanceId"] = instanceId;
    return schema;
}

QJsonObject AgentActor::getRunResults(const QJsonObject& params) {
    RunEngine& engine = RunEngine::instance();
    const QString requestedRunId = params.value(QStringLiteral("runId")).toString();
    if (requestedRunId.size() > 256)
        return makeToolError(QStringLiteral("runId exceeds 256 characters"), QStringLiteral("INVALID_PARAM"));
    const RunObservation run = engine.runObservation(requestedRunId);
    if (!requestedRunId.isEmpty() && run.runId.isEmpty())
        return makeToolError(QStringLiteral("Run not found: %1").arg(requestedRunId), QStringLiteral("RUN_NOT_FOUND"));
    QJsonObject result;
    result["totalRuns"] = engine.totalRuns();
    result["successRuns"] = engine.successRuns();
    result["failedRuns"] = engine.failedRuns();
    result["lastElapsedMs"] = engine.lastElapsedMs();
    result["isRunning"] = engine.isRunning();
    // 阶段 3（G3）：运行身份与状态——不再仅返回累计统计
    result["lastRunId"] = engine.lastRunId();
    const bool stale = !run.runId.isEmpty() && (run.project != ProjectManager::instance().currentProject() ||
                                                run.projectFingerprint != projectFingerprint(run.project));
    result["stale"] = stale;
    QString status = QStringLiteral("idle");
    if (!run.runId.isEmpty()) {
        result["runId"] = run.runId;
        if (!run.sessionId.isEmpty())
            result["sessionId"] = run.sessionId;
        if (run.runId == run.sessionId) {
            result["maxCycles"] = run.maxCycles;
            result["completedCycles"] = run.completedCycles;
            if (!run.lastSuccessfulRunId.isEmpty())
                result["lastSuccessfulRunId"] = run.lastSuccessfulRunId;
        }
        if (!run.lastIterationRunId.isEmpty())
            result["lastIterationRunId"] = run.lastIterationRunId;
        if (!run.lastCompletedRunId.isEmpty())
            result["lastCompletedRunId"] = run.lastCompletedRunId;
        result["isBusy"] = !run.finished;
        result["startedTime"] = run.startedTime.toString(Qt::ISODateWithMs);
        if (!run.currentModule.isEmpty())
            result["currentModule"] = run.currentModule;
        if (run.finished) {
            const bool sideEffectUncertain = run.result.errorCode == ExecError::SideEffectUncertain;
            status = sideEffectUncertain
                         ? QStringLiteral("uncertain")
                         : (run.state == RunState::Stopped
                                ? QStringLiteral("cancelled")
                                : (run.result.success ? QStringLiteral("completed") : QStringLiteral("failed")));
            if (sideEffectUncertain) {
                result["sideEffectStatus"] = QStringLiteral("uncertain");
                result["retryable"] = false;
            }
            result["finishedTime"] = run.result.finishedTime.toString(Qt::ISODateWithMs);
            result["elapsedMs"] = run.result.elapsedMs;
        } else {
            status = run.state == RunState::Paused
                         ? QStringLiteral("paused")
                         : (run.state == RunState::Stopped ? QStringLiteral("stopping") : QStringLiteral("running"));
        }
    }
    FlowExecutionService& service = FlowExecutionService::instance();
    const FlowExecutionService::JobRequest activeRequest = service.activeJobRequestSnapshot();
    if (service.isActive() && service.currentJob() == FlowExecutionService::JobType::Cycle &&
        !requestedRunId.isEmpty() && activeRequest.sessionId == requestedRunId) {
        // A service-managed cycle is a sequence of single engine runs. The last iteration's
        // RunObservation can be finished while the overall cycle is still running or paused,
        // so expose the owning service job state for its session id.
        // Preserve a terminal failed iteration observed during runFinished, before the
        // service has emitted jobFailed and cleared its active request.
        if (!(run.finished && !run.result.success)) {
            result["isBusy"] = true;
            switch (service.state()) {
            case FlowExecutionService::State::Running:
                status = QStringLiteral("running");
                break;
            case FlowExecutionService::State::Paused:
                status = QStringLiteral("paused");
                break;
            case FlowExecutionService::State::Stopping:
                status = QStringLiteral("stopping");
                break;
            case FlowExecutionService::State::Idle:
                break;
            }
        }
    } else if (!requestedRunId.isEmpty() && requestedRunId == service.lastSessionId() && !service.isActive()) {
        // The engine records GUI cycles as successful one-round runs. The service owns
        // the cycle session's terminal classification once the worker has finished.
        result["isBusy"] = false;
        if (run.finished && run.result.errorCode == ExecError::SideEffectUncertain) {
            // Preserve the stronger failure classification when the failed cycle
            // iteration may already have affected an external system.
            status = QStringLiteral("uncertain");
            result["sideEffectStatus"] = QStringLiteral("uncertain");
            result["retryable"] = false;
        } else if (service.lastFailedJobSerial() != 0 &&
                   service.lastFailedJobSerial() == service.lastFinishedJobSerial()) {
            status = QStringLiteral("failed");
        } else if (service.lastJobStopped()) {
            status = QStringLiteral("cancelled");
        }
    }
    result["status"] = status;
    if (run.finished && !run.result.errorMessage.isEmpty()) {
        QJsonObject err;
        err["message"] = run.result.errorMessage.left(8192);
        err["code"] = run.result.errorCode;
        if (run.result.errorCode == ExecError::ConfirmedTargetChanged)
            err["codeName"] = QStringLiteral("CONFIRMED_TARGET_CHANGED");
        if (run.result.errorCode == ExecError::SideEffectUncertain) {
            err["sideEffectStatus"] = QStringLiteral("uncertain");
            err["retryable"] = false;
        }
        if (!run.result.failedModule.isEmpty())
            err["moduleId"] = run.result.failedModule;
        if (!run.result.failedPort.isEmpty())
            err["port"] = run.result.failedPort;
        if (!run.result.diagnostics.isEmpty())
            err["diagnostics"] = run.result.diagnostics.left(8192);
        if (run.result.errorMessage.size() > 8192 || run.result.diagnostics.size() > 8192)
            err["truncated"] = true;
        result["lastError"] = err;
    }
    return result;
}

// 阶段 3（G3）：按实例查询模块业务输出——测量值、检测列表、表格等。
// 运行中返回 running；工程已编辑返回 stale；图像/掩膜/点云仅返回摘要防上下文爆炸。
QJsonObject AgentActor::getModuleOutput(const QJsonObject& params) {
    const QString runId = params.value(QStringLiteral("runId")).toString();
    if (runId.isEmpty())
        return makeToolError("Missing 'runId' parameter", QStringLiteral("MISSING_PARAM"));
    QString instanceId = params.value("instanceId").toString();
    if (instanceId.isEmpty())
        return makeToolError("Missing 'instanceId' parameter", QStringLiteral("MISSING_PARAM"));
    const QString key = params.value("key").toString();
    const QString port = params.value("port").toString();
    if (runId.size() > 256 || instanceId.size() > 256 || key.size() > 256 || port.size() > 256)
        return makeToolError(QStringLiteral("runId, instanceId, key and port are limited to 256 characters"),
                             QStringLiteral("INVALID_PARAM"));

    RunEngine& engine = RunEngine::instance();
    const RunObservation run = engine.runObservation(runId);
    if (run.runId.isEmpty())
        return makeToolError(QStringLiteral("Run not found: %1").arg(runId), QStringLiteral("RUN_NOT_FOUND"));
    if (!run.finished)
        return QJsonObject{{"status", QStringLiteral("pending")}, {"runId", runId}};
    if (!run.result.success) {
        if (run.result.errorCode == ExecError::SideEffectUncertain) {
            return QJsonObject{{"status", QStringLiteral("uncertain")},
                               {"runId", runId},
                               {"reason", QStringLiteral("side_effect_outcome_unknown")},
                               {"sideEffectStatus", QStringLiteral("uncertain")},
                               {"retryable", false},
                               {"lastError", getRunResults(QJsonObject{{"runId", runId}}).value("lastError")}};
        }
        QJsonObject unavailable{
            {"status", QStringLiteral("unavailable")}, {"runId", runId}, {"reason", QStringLiteral("run_failed")}};
        if (run.result.failedModule == instanceId)
            unavailable["lastError"] = getRunResults(QJsonObject{{"runId", runId}}).value("lastError");
        return unavailable;
    }
    if (run.project != ProjectManager::instance().currentProject() ||
        run.projectFingerprint != projectFingerprint(run.project))
        return makeToolError(QStringLiteral("Outputs are stale — project has been modified since the last run"),
                             QStringLiteral("STALE_OUTPUT"));

    Project* proj = ProjectManager::instance().currentProject();
    if (!proj)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));
    if (!proj->moduleById(instanceId).has_value())
        return makeToolError(QString("Module not found: %1").arg(instanceId), QStringLiteral("INSTANCE_NOT_FOUND"));

    if (!key.isEmpty() && !port.isEmpty())
        return makeToolError("Specify either 'port' or 'key'", QStringLiteral("INVALID_PARAM"));
    const QString selected = port.isEmpty() ? key : port;
    ImageData output;
    QMap<QString, QVariant> namedValues;
    PortValueMap ports;
    if (!engine.runOutputSnapshot(runId, instanceId, output, namedValues, ports))
        return QJsonObject{{"status", QStringLiteral("unavailable")}, {"runId", runId}};
    if (output.width() == 0 && namedValues.isEmpty() && ports.isEmpty())
        return QJsonObject{{"status", QStringLiteral("unavailable")}, {"runId", runId}};
    const ImageCoordinateProvenance outputProvenance = output.coordinateProvenance();

    // 无 key：返回摘要——图像元数据 + 全部命名数据键及类型
    if (selected.isEmpty()) {
        if (params.contains(QStringLiteral("maskOffset")))
            return makeToolError(QStringLiteral("maskOffset requires a region key or port"),
                                 QStringLiteral("INVALID_PARAM"));
        if (params.contains(QStringLiteral("polygonOffset")) || params.contains(QStringLiteral("polygonLimit")))
            return makeToolError(QStringLiteral("polygon pagination requires a Region2D key or port"),
                                 QStringLiteral("INVALID_PARAM"));
        QJsonObject summary;
        summary["instanceId"] = instanceId;
        if (output.width() > 0)
            summary["image"] = imageOutputSummary(output);
        if (params.value(QStringLiteral("preview")).toBool() && output.width() > 0) {
            const QImage source = output.toQImage();
            if (!source.isNull()) {
                const QImage preview = source.scaled(64, 64, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                QByteArray encoded;
                QBuffer buffer(&encoded);
                if (buffer.open(QIODevice::WriteOnly) && preview.save(&buffer, "PNG")) {
                    summary["preview"] =
                        QJsonObject{{"mimeType", QStringLiteral("image/png")},
                                    {"base64", QString::fromLatin1(encoded.toBase64())},
                                    {"width", preview.width()},
                                    {"height", preview.height()},
                                    {"sourceRect", QJsonArray{0, 0, output.width(), output.height()}},
                                    {"scaleX", static_cast<double>(output.width()) / preview.width()},
                                    {"scaleY", static_cast<double>(output.height()) / preview.height()}};
                }
            }
        }
        const QMap<QString, QVariant> allData = output.allData();
        QJsonArray keys;
        for (auto it = allData.constBegin(); it != allData.constEnd(); ++it) {
            QJsonObject entry;
            entry["key"] = it.key();
            entry["type"] = QString::fromLatin1(it.value().typeName());
            keys.append(entry);
        }
        for (auto it = namedValues.cbegin(); it != namedValues.cend(); ++it) {
            if (allData.contains(it.key()))
                continue;
            keys.append(QJsonObject{{"key", it.key()}, {"type", QString::fromLatin1(it.value().typeName())}});
        }
        QJsonArray portEntries;
        for (auto it = ports.cbegin(); it != ports.cend(); ++it)
            portEntries.append(QJsonObject{{"port", it.key()}, {"type", QString::fromLatin1(it.value().typeName())}});
        summary["dataKeys"] = keys;
        summary["ports"] = portEntries;
        summary["hasOutput"] = (output.width() > 0) || !allData.isEmpty() || !namedValues.isEmpty() || !ports.isEmpty();
        if (!summary.value("hasOutput").toBool())
            return QJsonObject{{"status", QStringLiteral("unavailable")}, {"runId", runId}};
        QJsonObject response{{"status", QStringLiteral("available")}, {"runId", runId}, {"summary", summary}};
        if (QJsonDocument(response).toJson(QJsonDocument::Compact).size() > kOutputResponseLimit &&
            summary.contains(QStringLiteral("preview"))) {
            summary.remove(QStringLiteral("preview"));
            summary["previewTruncated"] = true;
            response["summary"] = summary;
        }
        if (QJsonDocument(response).toJson(QJsonDocument::Compact).size() > kOutputResponseLimit)
            return QJsonObject{{"status", QStringLiteral("truncated")},
                               {"runId", runId},
                               {"summary", QJsonObject{{"instanceId", instanceId},
                                                       {"image", summary.value(QStringLiteral("image"))},
                                                       {"dataKeyCount", keys.size()},
                                                       {"portCount", portEntries.size()}}}};
        return response;
    }

    // 有 key/port：显式支持的业务类型才可返回，表格/列表分页。
    const bool fromPort = !port.isEmpty();
    if ((fromPort && ports.contains(port)) || (!fromPort && namedValues.contains(key))) {
        const QVariant value = fromPort ? ports.value(selected) : namedValues.value(selected);
        QJsonObject result;
        result["status"] = QStringLiteral("available");
        result["runId"] = runId;
        result[fromPort ? "port" : "key"] = selected;
        result["source"] = fromPort ? QStringLiteral("port") : QStringLiteral("metadata");
        result["type"] = QString::fromLatin1(value.typeName());
        const PluginInfo info = PluginManager::instance().pluginInfo(proj->moduleById(instanceId)->moduleId);
        const bool distancePLUnknownFootPoint =
            info.id == QLatin1String("com.deeplux.plugin.distancepl") && selected == QLatin1String("foot_point") &&
            output.data(QStringLiteral("coordinate_frame")).toString() == QLatin1String("Unspecified");
        if (distancePLUnknownFootPoint) {
            if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")) ||
                params.contains(QStringLiteral("maskOffset")) || params.contains(QStringLiteral("polygonOffset")) ||
                params.contains(QStringLiteral("polygonLimit")))
                return makeToolError(QStringLiteral("DistancePL raw foot_point output does not accept pagination"),
                                     QStringLiteral("INVALID_PARAM"));
            if (value.userType() != qMetaTypeId<QPointF>())
                return makeToolError(QStringLiteral("DistancePL foot_point must contain a QPointF value"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            const QPointF point = value.toPointF();
            if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
                return makeToolError(QStringLiteral("DistancePL foot_point contains a non-finite coordinate"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            result[QStringLiteral("type")] = QStringLiteral("QVariantList");
            result[QStringLiteral("value")] = QJsonArray{point.x(), point.y()};
            return result;
        }
        const auto linePort =
            std::find_if(info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected](const PortSpec& spec) {
                return spec.id == selected && spec.type == DataType::Line2D;
            });
        const bool measurementInputLine = info.id == QStringLiteral("com.deeplux.plugin.measurementinput") &&
                                          linePort != info.outputPorts.cend() &&
                                          (selected == QStringLiteral("line") || selected == QStringLiteral("line1") ||
                                           selected == QStringLiteral("line2"));
        const bool measurementInputImageLine =
            measurementInputLine &&
            output.data(QStringLiteral("coordinate_frame")).toString() == QStringLiteral("ImageLocalPixel");
        const bool linesDistanceNearestSegment =
            fromPort && info.id == QStringLiteral("com.deeplux.plugin.linesdistance") &&
            selected == QStringLiteral("nearest_segment") && linePort != info.outputPorts.cend();
        if (measurementInputLine &&
            (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")) ||
             params.contains(QStringLiteral("maskOffset")) || params.contains(QStringLiteral("polygonOffset")) ||
             params.contains(QStringLiteral("polygonLimit"))))
            return makeToolError(QStringLiteral("MeasurementInput Line2D output does not accept pagination"),
                                 QStringLiteral("INVALID_PARAM"));
        const auto measurementInputGeometryPort = std::find_if(
            info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected, fromPort, &info](const PortSpec& spec) {
                return fromPort && info.id == QStringLiteral("com.deeplux.plugin.measurementinput") &&
                       spec.id == selected &&
                       ((selected == QStringLiteral("point") && spec.type == DataType::Any) ||
                        (selected == QStringLiteral("plane") && spec.type == DataType::Plane3D));
            });
        const bool measurementInputWorld3D =
            measurementInputGeometryPort != info.outputPorts.cend() &&
            output.data(QStringLiteral("measurement_input_mode")).toString() == QStringLiteral("point_plane") &&
            output.data(QStringLiteral("coordinate_frame")).toString() == QStringLiteral("World3D");
        if (measurementInputWorld3D) {
            if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")) ||
                params.contains(QStringLiteral("maskOffset")) || params.contains(QStringLiteral("polygonOffset")) ||
                params.contains(QStringLiteral("polygonLimit")))
                return makeToolError(QStringLiteral("MeasurementInput 3D geometry output does not accept pagination"),
                                     QStringLiteral("INVALID_PARAM"));
            const int expectedSize = selected == QStringLiteral("point") ? 3 : 9;
            if (value.type() != QVariant::List || value.toList().size() != expectedSize)
                return makeToolError(QStringLiteral("MeasurementInput 3D geometry output has an invalid shape"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            for (const QVariant& coordinate : value.toList()) {
                switch (coordinate.type()) {
                case QVariant::Int:
                case QVariant::UInt:
                case QVariant::LongLong:
                case QVariant::ULongLong:
                case QVariant::Double:
                    break;
                default:
                    return makeToolError(
                        QStringLiteral("MeasurementInput 3D geometry output contains a non-numeric value"),
                        QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                }
                bool ok = false;
                const double number = coordinate.toDouble(&ok);
                if (!ok || !std::isfinite(number))
                    return makeToolError(
                        QStringLiteral("MeasurementInput 3D geometry output contains a non-finite value"),
                        QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            }
            bool supported = false;
            const QJsonValue jsonValue = outputValueToJson(value, &supported);
            if (!supported || !jsonValue.isArray())
                return makeToolError(QStringLiteral("MeasurementInput 3D geometry output cannot be serialized"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            result[QStringLiteral("type")] =
                selected == QStringLiteral("point") ? QStringLiteral("Point3D") : QStringLiteral("Plane3D");
            result[QStringLiteral("coordinateFrame")] = QStringLiteral("World3D");
            result[QStringLiteral("value")] = jsonValue;
            return result;
        }
        const auto ellipsePort = std::find_if(
            info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected, fromPort](const PortSpec& spec) {
                return fromPort && spec.id == selected && spec.type == DataType::Ellipse2D;
            });
        const auto colorCenterPort = std::find_if(
            info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected, fromPort, &info](const PortSpec& spec) {
                return fromPort && info.id == QStringLiteral("com.deeplux.plugin.colorrecognition") &&
                       spec.id == selected && spec.id == QStringLiteral("color_center") &&
                       spec.type == DataType::Point2D;
            });
        const auto blobCenterPort = std::find_if(
            info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected, fromPort, &info](const PortSpec& spec) {
                return fromPort && info.id == QStringLiteral("com.deeplux.plugin.blob") && spec.id == selected &&
                       spec.id == QStringLiteral("largest_blob_center") && spec.type == DataType::Point2D;
            });
        const auto measurementInputPointPort = std::find_if(
            info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected, fromPort, &info](const PortSpec& spec) {
                return fromPort && info.id == QStringLiteral("com.deeplux.plugin.measurementinput") &&
                       (spec.id == QStringLiteral("point1") || spec.id == QStringLiteral("point2")) &&
                       spec.id == selected && spec.type == DataType::Any;
            });
        const auto distancePLFootPointPort = std::find_if(
            info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected, fromPort, &info](const PortSpec& spec) {
                return fromPort && info.id == QStringLiteral("com.deeplux.plugin.distancepl") && spec.id == selected &&
                       spec.id == QStringLiteral("foot_point") && spec.type == DataType::Point2D;
            });
        const auto pointSurfaceFootPointPort = std::find_if(
            info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected, fromPort, &info](const PortSpec& spec) {
                return fromPort && info.id == QStringLiteral("com.deeplux.plugin.pointsurfacedistance") &&
                       spec.id == selected && spec.id == QStringLiteral("foot_point") && spec.type == DataType::Point3D;
            });
        bool pointSurfaceFootScalarWorld3D = false;
        if (!fromPort && info.id == QLatin1String("com.deeplux.plugin.pointsurfacedistance") &&
            output.data(QStringLiteral("coordinate_frame")).toString() == QLatin1String("World3D")) {
            const int coordinateIndex = selected == QLatin1String("foot_x")   ? 0
                                        : selected == QLatin1String("foot_y") ? 1
                                        : selected == QLatin1String("foot_z") ? 2
                                                                              : -1;
            const QVariantList footPoint = output.data(QStringLiteral("foot_point")).toList();
            if (coordinateIndex >= 0 && footPoint.size() == 3) {
                const auto finiteNumeric = [](const QVariant& candidate, double& number) {
                    switch (candidate.type()) {
                    case QVariant::Int:
                    case QVariant::UInt:
                    case QVariant::LongLong:
                    case QVariant::ULongLong:
                    case QVariant::Double:
                        break;
                    default:
                        return false;
                    }
                    bool ok = false;
                    number = candidate.toDouble(&ok);
                    return ok && std::isfinite(number);
                };
                double scalar = 0.0;
                double components[3]{};
                pointSurfaceFootScalarWorld3D = finiteNumeric(value, scalar);
                for (int i = 0; pointSurfaceFootScalarWorld3D && i < 3; ++i)
                    pointSurfaceFootScalarWorld3D = finiteNumeric(footPoint.at(i), components[i]);
                pointSurfaceFootScalarWorld3D = pointSurfaceFootScalarWorld3D && scalar == components[coordinateIndex];
            }
        }
        const auto regionStatsCentroidPort = std::find_if(
            info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected, fromPort, &info](const PortSpec& spec) {
                return fromPort && info.id == QStringLiteral("com.deeplux.plugin.regionstats") && spec.id == selected &&
                       spec.id == QStringLiteral("centroid") && spec.type == DataType::Point2D;
            });
        const auto fitPlanePort = std::find_if(
            info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected, fromPort, &info](const PortSpec& spec) {
                return fromPort && info.id == QStringLiteral("com.deeplux.plugin.fitplane") && spec.id == selected &&
                       spec.type == DataType::Plane3D;
            });
        const auto pointSetPort =
            std::find_if(info.outputPorts.cbegin(), info.outputPorts.cend(), [&selected](const PortSpec& spec) {
                return spec.id == selected && spec.type == DataType::PointSet2D;
            });
        const bool measurementImagePointSet =
            fromPort && proj->moduleById(instanceId)->moduleId == QStringLiteral("MeasurementInput") &&
            pointSetPort != info.outputPorts.cend() && value.userType() == qMetaTypeId<QVector<QPointF>>() &&
            output.data(QStringLiteral("coordinate_frame")).toString() == QStringLiteral("ImageLocalPixel");
        bool edgeDefectImageLocalPointSetSource = false;
        if (info.id == QLatin1String("com.deeplux.plugin.edgedefectdetection") &&
            output.data(QStringLiteral("measurement_input_mode")).toString() == QLatin1String("point_set") &&
            output.data(QStringLiteral("coordinate_frame")).toString() == QLatin1String("ImageLocalPixel")) {
            int imageConnections = 0;
            int referenceConnections = 0;
            QString imageSource;
            QString referenceSource;
            QString imageSourcePort;
            QString referenceSourcePort;
            for (const ModuleConnection& connection : proj->connections()) {
                if (connection.toModuleId != instanceId || connection.edgeType != QLatin1String("data"))
                    continue;
                if (connection.toPort == QLatin1String("image")) {
                    ++imageConnections;
                    imageSource = connection.fromModuleId;
                    imageSourcePort = connection.fromPort;
                } else if (connection.toPort == QLatin1String("reference_edge")) {
                    ++referenceConnections;
                    referenceSource = connection.fromModuleId;
                    referenceSourcePort = connection.fromPort;
                }
            }
            if (imageConnections == 1 && referenceConnections == 1 && imageSource == referenceSource &&
                imageSourcePort == QLatin1String("image") && referenceSourcePort == QLatin1String("fit_points")) {
                const auto sourceInstance = proj->moduleById(imageSource);
                const PluginInfo sourceInfo =
                    sourceInstance ? PluginManager::instance().pluginInfo(sourceInstance->moduleId) : PluginInfo{};
                edgeDefectImageLocalPointSetSource =
                    sourceInfo.id == QLatin1String("com.deeplux.plugin.measurementinput");
            }
        }
        const bool linesDistanceImageLocalLinePairSource = [&] {
            if (info.id != QLatin1String("com.deeplux.plugin.linesdistance") ||
                output.data(QStringLiteral("measurement_input_mode")).toString() != QLatin1String("line_pair") ||
                output.data(QStringLiteral("coordinate_frame")).toString() != QLatin1String("ImageLocalPixel"))
                return false;
            const auto linePort =
                std::find_if(info.outputPorts.cbegin(), info.outputPorts.cend(), [](const PortSpec& spec) {
                    return spec.id == QLatin1String("nearest_segment") && spec.type == DataType::Line2D;
                });
            if (linePort == info.outputPorts.cend())
                return false;
            QHash<QString, int> counts;
            QHash<QString, QString> sources;
            bool exactPorts = true;
            for (const ModuleConnection& connection : proj->connections()) {
                if (connection.toModuleId != instanceId || connection.edgeType != QLatin1String("data") ||
                    (connection.toPort != QLatin1String("image") && connection.toPort != QLatin1String("line1") &&
                     connection.toPort != QLatin1String("line2")))
                    continue;
                ++counts[connection.toPort];
                sources[connection.toPort] = connection.fromModuleId;
                exactPorts = exactPorts && connection.fromPort == connection.toPort;
            }
            const QString source = sources.value(QStringLiteral("image"));
            if (!exactPorts || counts.value(QStringLiteral("image")) != 1 ||
                counts.value(QStringLiteral("line1")) != 1 || counts.value(QStringLiteral("line2")) != 1 ||
                source.isEmpty() || sources.value(QStringLiteral("line1")) != source ||
                sources.value(QStringLiteral("line2")) != source)
                return false;
            const auto sourceInstance = proj->moduleById(source);
            const PluginInfo sourceInfo =
                sourceInstance ? PluginManager::instance().pluginInfo(sourceInstance->moduleId) : PluginInfo{};
            return sourceInfo.id == QLatin1String("com.deeplux.plugin.measurementinput");
        }();
        const auto finiteNumber = [](const QVariant& candidate, double& number) {
            switch (candidate.type()) {
            case QVariant::Int:
            case QVariant::UInt:
            case QVariant::LongLong:
            case QVariant::ULongLong:
            case QVariant::Double:
                break;
            default:
                return false;
            }
            bool ok = false;
            number = candidate.toDouble(&ok);
            return ok && std::isfinite(number);
        };
        QVariantList measureGapPoint1;
        QVariantList measureGapPoint2;
        const bool measureGapImageLocalPointPair = [&] {
            if (info.id != QLatin1String("com.deeplux.plugin.measuregap") ||
                output.data(QStringLiteral("measurement_dimension")).toString() != QLatin1String("2d"))
                return false;
            for (const QString& outputId : {QStringLiteral("gap"), QStringLiteral("gap_distance"),
                                            QStringLiteral("gap_delta_x"), QStringLiteral("gap_delta_y")}) {
                const auto outputPort =
                    std::find_if(info.outputPorts.cbegin(), info.outputPorts.cend(), [&outputId](const PortSpec& spec) {
                        return spec.id == outputId && spec.type == DataType::Number;
                    });
                if (outputPort == info.outputPorts.cend())
                    return false;
            }
            QHash<QString, int> counts;
            QHash<QString, QString> sources;
            bool exactPorts = true;
            for (const ModuleConnection& connection : proj->connections()) {
                if (connection.toModuleId != instanceId || connection.edgeType != QLatin1String("data") ||
                    (connection.toPort != QLatin1String("point1") && connection.toPort != QLatin1String("point2")))
                    continue;
                ++counts[connection.toPort];
                sources[connection.toPort] = connection.fromModuleId;
                exactPorts = exactPorts && connection.fromPort == connection.toPort;
            }
            const QString source = sources.value(QStringLiteral("point1"));
            if (!exactPorts || counts.value(QStringLiteral("point1")) != 1 ||
                counts.value(QStringLiteral("point2")) != 1 || source.isEmpty() ||
                sources.value(QStringLiteral("point2")) != source)
                return false;
            const auto sourceInstance = proj->moduleById(source);
            const PluginInfo sourceInfo =
                sourceInstance ? PluginManager::instance().pluginInfo(sourceInstance->moduleId) : PluginInfo{};
            if (sourceInfo.id != QLatin1String("com.deeplux.plugin.measurementinput"))
                return false;
            ImageData sourceOutput;
            QMap<QString, QVariant> sourceValues;
            PortValueMap sourcePorts;
            if (!RunEngine::instance().runOutputSnapshot(runId, source, sourceOutput, sourceValues, sourcePorts) ||
                sourceOutput.data(QStringLiteral("measurement_input_mode")).toString() != QLatin1String("point_pair") ||
                sourceOutput.data(QStringLiteral("coordinate_frame")).toString() != QLatin1String("ImageLocalPixel"))
                return false;
            measureGapPoint1 = sourceOutput.data(QStringLiteral("point1")).toList();
            measureGapPoint2 = sourceOutput.data(QStringLiteral("point2")).toList();
            if (measureGapPoint1.size() != 2 || measureGapPoint2.size() != 2)
                return false;
            double p1[2]{};
            double p2[2]{};
            for (int i = 0; i < 2; ++i) {
                if (!finiteNumber(measureGapPoint1.at(i), p1[i]) || !finiteNumber(measureGapPoint2.at(i), p2[i]))
                    return false;
            }
            const double dx = p2[0] - p1[0];
            const double dy = p2[1] - p1[1];
            const double expectedDistance = std::sqrt(dx * dx + dy * dy + 0.0 * 0.0);
            return std::isfinite(dx) && std::isfinite(dy) && std::isfinite(expectedDistance);
        }();
        QString unit = info.ui.value(QStringLiteral("results"))
                           .toObject()
                           .value(selected)
                           .toObject()
                           .value(QStringLiteral("unit"))
                           .toString();
        if (info.id == QLatin1String("com.deeplux.plugin.distancepl") && selected == QLatin1String("distance"))
            unit = output.data(QStringLiteral("coordinate_frame")).toString() == QLatin1String("ImageLocalPixel")
                       ? QStringLiteral("px")
                       : QString();
        else if (info.id == QLatin1String("com.deeplux.plugin.distancepp") &&
                 (selected == QLatin1String("distance") || selected == QLatin1String("delta_x") ||
                  selected == QLatin1String("delta_y")))
            unit = output.data(QStringLiteral("coordinate_frame")).toString() == QLatin1String("ImageLocalPixel")
                       ? QStringLiteral("px")
                       : QString();
        else if (info.id == QLatin1String("com.deeplux.plugin.measuregap") &&
                 (selected == QLatin1String("gap") || selected == QLatin1String("gap_distance") ||
                  selected == QLatin1String("gap_delta_x") || selected == QLatin1String("gap_delta_y")) &&
                 measureGapImageLocalPointPair) {
            double x1 = 0.0;
            double y1 = 0.0;
            double x2 = 0.0;
            double y2 = 0.0;
            double actual = 0.0;
            double reported = 0.0;
            if (measureGapPoint1.size() == 2 && measureGapPoint2.size() == 2 && finiteNumber(measureGapPoint1[0], x1) &&
                finiteNumber(measureGapPoint1[1], y1) && finiteNumber(measureGapPoint2[0], x2) &&
                finiteNumber(measureGapPoint2[1], y2) && finiteNumber(value, actual) &&
                finiteNumber(output.data(selected), reported) && actual == reported) {
                const double dx = x2 - x1;
                const double dy = y2 - y1;
                const double expected = selected == QLatin1String("gap") || selected == QLatin1String("gap_distance")
                                            ? std::sqrt(dx * dx + dy * dy + 0.0 * 0.0)
                                        : selected == QLatin1String("gap_delta_x") ? dx
                                                                                   : dy;
                if (std::isfinite(expected) && actual == expected)
                    unit = QStringLiteral("px");
            }
        } else if (info.id == QLatin1String("com.deeplux.plugin.fitline") && selected == QLatin1String("line_error"))
            unit = output.data(QStringLiteral("coordinate_frame")).toString() == QLatin1String("ImageLocalPixel")
                       ? QStringLiteral("px")
                       : QString();
        else if (info.id == QLatin1String("com.deeplux.plugin.fitline") &&
                 (selected == QLatin1String("line_row1") || selected == QLatin1String("line_col1") ||
                  selected == QLatin1String("line_row2") || selected == QLatin1String("line_col2")) &&
                 output.data(QStringLiteral("coordinate_frame")).toString() == QLatin1String("ImageLocalPixel")) {
            const auto linePort =
                std::find_if(info.outputPorts.cbegin(), info.outputPorts.cend(), [](const PortSpec& spec) {
                    return spec.id == QLatin1String("line") && spec.type == DataType::Line2D;
                });
            const QVariant lineValue = output.data(QStringLiteral("line"));
            const QVariantList line = lineValue.toList();
            const int component = selected == QLatin1String("line_col1")   ? 0
                                  : selected == QLatin1String("line_row1") ? 1
                                  : selected == QLatin1String("line_col2") ? 2
                                                                           : 3;
            bool validLine =
                linePort != info.outputPorts.cend() && lineValue.type() == QVariant::List && line.size() == 4;
            double lineCoordinates[4]{};
            for (int i = 0; validLine && i < line.size(); ++i) {
                switch (line.at(i).type()) {
                case QVariant::Int:
                case QVariant::UInt:
                case QVariant::LongLong:
                case QVariant::ULongLong:
                case QVariant::Double:
                    break;
                default:
                    validLine = false;
                    break;
                }
                bool ok = false;
                lineCoordinates[i] = line.at(i).toDouble(&ok);
                validLine = validLine && ok && std::isfinite(lineCoordinates[i]);
            }
            bool scalarIsNumeric = false;
            switch (value.type()) {
            case QVariant::Int:
            case QVariant::UInt:
            case QVariant::LongLong:
            case QVariant::ULongLong:
            case QVariant::Double:
                scalarIsNumeric = true;
                break;
            default:
                break;
            }
            bool scalarOk = false;
            const double scalar = value.toDouble(&scalarOk);
            if (validLine && scalarIsNumeric && scalarOk && std::isfinite(scalar) &&
                scalar == lineCoordinates[component])
                unit = QStringLiteral("px");
        } else if (info.id == QLatin1String("com.deeplux.plugin.linesdistance") &&
                   (selected == QLatin1String("nearest_x1") || selected == QLatin1String("nearest_y1") ||
                    selected == QLatin1String("nearest_x2") || selected == QLatin1String("nearest_y2")) &&
                   linesDistanceImageLocalLinePairSource) {
            const QVariant segmentValue = output.data(QStringLiteral("nearest_segment"));
            const QVariantList segment = segmentValue.toList();
            const int component = selected == QLatin1String("nearest_x1")   ? 0
                                  : selected == QLatin1String("nearest_y1") ? 1
                                  : selected == QLatin1String("nearest_x2") ? 2
                                                                            : 3;
            bool validSegment = segmentValue.type() == QVariant::List && segment.size() == 4;
            double coordinates[4]{};
            for (int i = 0; validSegment && i < segment.size(); ++i) {
                switch (segment.at(i).type()) {
                case QVariant::Int:
                case QVariant::UInt:
                case QVariant::LongLong:
                case QVariant::ULongLong:
                case QVariant::Double:
                    break;
                default:
                    validSegment = false;
                    break;
                }
                bool ok = false;
                coordinates[i] = segment.at(i).toDouble(&ok);
                validSegment = validSegment && ok && std::isfinite(coordinates[i]);
            }
            bool scalarIsNumeric = false;
            switch (value.type()) {
            case QVariant::Int:
            case QVariant::UInt:
            case QVariant::LongLong:
            case QVariant::ULongLong:
            case QVariant::Double:
                scalarIsNumeric = true;
                break;
            default:
                break;
            }
            bool scalarOk = false;
            const double scalar = value.toDouble(&scalarOk);
            if (validSegment && scalarIsNumeric && scalarOk && std::isfinite(scalar) &&
                scalar == coordinates[component])
                unit = QStringLiteral("px");
        } else if (info.id == QLatin1String("com.deeplux.plugin.fitellipse") &&
                   (selected == QLatin1String("ellipse_center_x") || selected == QLatin1String("ellipse_center_y") ||
                    selected == QLatin1String("ellipse_major_r") || selected == QLatin1String("ellipse_minor_r") ||
                    selected == QLatin1String("ellipse_phi")) &&
                   output.data(QStringLiteral("coordinate_frame")).toString() == QLatin1String("ImageLocalPixel")) {
            const QVariant ellipseValue = output.data(QStringLiteral("ellipse"));
            if (ellipseValue.userType() == qMetaTypeId<Ellipse2D>() && ellipseValue.value<Ellipse2D>().isValid())
                unit = selected == QLatin1String("ellipse_phi") ? QStringLiteral("deg") : QStringLiteral("px");
        } else if (info.id == QLatin1String("com.deeplux.plugin.fitcircle") &&
                   (selected == QLatin1String("circle_center_x") || selected == QLatin1String("circle_center_y") ||
                    selected == QLatin1String("circle_radius") || selected == QLatin1String("circle_error")) &&
                   output.data(QStringLiteral("coordinate_frame")).toString() == QLatin1String("ImageLocalPixel")) {
            const QVariant circleValue = output.data(QStringLiteral("circle"));
            if (circleValue.userType() == qMetaTypeId<Circle2D>() && circleValue.value<Circle2D>().isValid())
                unit = QStringLiteral("px");
        } else if (info.id == QLatin1String("com.deeplux.plugin.edgedefectdetection") &&
                   (selected == QLatin1String("max_deviation") || selected == QLatin1String("mean_deviation") ||
                    selected == QLatin1String("deviation_stddev")) &&
                   edgeDefectImageLocalPointSetSource) {
            unit = QStringLiteral("px");
        } else if (info.id == QLatin1String("com.deeplux.plugin.regionstats") &&
                   (selected == QLatin1String("region_area") || selected == QLatin1String("bbox_x") ||
                    selected == QLatin1String("bbox_y") || selected == QLatin1String("bbox_w") ||
                    selected == QLatin1String("bbox_h") || selected == QLatin1String("centroid_x") ||
                    selected == QLatin1String("centroid_y"))) {
            int regionConnections = 0;
            int imageConnections = 0;
            QString regionSource;
            QString imageSource;
            QString regionSourcePort;
            QString imageSourcePort;
            for (const ModuleConnection& connection : proj->connections()) {
                if (connection.toModuleId != instanceId || connection.edgeType != QLatin1String("data"))
                    continue;
                if (connection.toPort == QLatin1String("region")) {
                    ++regionConnections;
                    regionSource = connection.fromModuleId;
                    regionSourcePort = connection.fromPort;
                } else if (connection.toPort == QLatin1String("image")) {
                    ++imageConnections;
                    imageSource = connection.fromModuleId;
                    imageSourcePort = connection.fromPort;
                }
            }
            const auto sourceModule = proj->moduleById(regionSource);
            const PluginInfo sourceInfo =
                sourceModule ? PluginManager::instance().pluginInfo(sourceModule->moduleId) : PluginInfo{};
            if (regionConnections == 1 && imageConnections == 1 && regionSource == imageSource &&
                regionSourcePort == QLatin1String("region") && imageSourcePort == QLatin1String("image") &&
                sourceInfo.id == QLatin1String("com.deeplux.plugin.sampredict"))
                unit = selected == QLatin1String("region_area") ? QStringLiteral("px^2") : QStringLiteral("px");
        } else if (!fromPort && info.id == QLatin1String("com.deeplux.plugin.blob") &&
                   (selected == QLatin1String("blob_center_x") || selected == QLatin1String("blob_center_y") ||
                    selected == QLatin1String("blob_area") || selected == QLatin1String("blob_perimeter"))) {
            unit = selected == QLatin1String("blob_area") ? QStringLiteral("px^2") : QStringLiteral("px");
        }
        if (!unit.isEmpty())
            result["unit"] = unit;
        if (info.id == QLatin1String("com.deeplux.plugin.edgedefectdetection") &&
            selected == QLatin1String("defect_regions") && edgeDefectImageLocalPointSetSource)
            result[QStringLiteral("columnUnits")] =
                QJsonObject{{QStringLiteral("max_deviation"), QStringLiteral("px")},
                            {QStringLiteral("mean_deviation"), QStringLiteral("px")}};
        if (linesDistanceNearestSegment) {
            if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")) ||
                params.contains(QStringLiteral("maskOffset")) || params.contains(QStringLiteral("polygonOffset")) ||
                params.contains(QStringLiteral("polygonLimit")))
                return makeToolError(QStringLiteral("LinesDistance nearest_segment does not accept pagination"),
                                     QStringLiteral("INVALID_PARAM"));
            if (value.type() != QVariant::List || value.toList().size() != 4) {
                QJsonObject error =
                    makeToolError(QStringLiteral("LinesDistance nearest_segment must contain four coordinates"),
                                  QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                error[QStringLiteral("status")] = QStringLiteral("error");
                return error;
            }
            const QVariantList coordinates = value.toList();
            double xy[4]{};
            for (int i = 0; i < 4; ++i) {
                switch (coordinates.at(i).type()) {
                case QVariant::Int:
                case QVariant::UInt:
                case QVariant::LongLong:
                case QVariant::ULongLong:
                case QVariant::Double:
                    break;
                default: {
                    QJsonObject error = makeToolError(QStringLiteral("LinesDistance nearest_segment contains a "
                                                                     "non-numeric coordinate"),
                                                      QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                    error[QStringLiteral("status")] = QStringLiteral("error");
                    return error;
                }
                }
                bool ok = false;
                xy[i] = coordinates.at(i).toDouble(&ok);
                if (!ok || !std::isfinite(xy[i])) {
                    QJsonObject error = makeToolError(QStringLiteral("LinesDistance nearest_segment contains a "
                                                                     "non-finite coordinate"),
                                                      QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                    error[QStringLiteral("status")] = QStringLiteral("error");
                    return error;
                }
            }

            const bool imageLocalMeasurementInput = linesDistanceImageLocalLinePairSource;

            if (!imageLocalMeasurementInput) {
                result[QStringLiteral("type")] = QStringLiteral("QVariantList");
                result[QStringLiteral("value")] = QJsonArray{xy[0], xy[1], xy[2], xy[3]};
                return result;
            }

            result[QStringLiteral("type")] = QStringLiteral("Line2D");
            QJsonObject line{{QStringLiteral("start"), QJsonArray{xy[0], xy[1]}},
                             {QStringLiteral("end"), QJsonArray{xy[2], xy[3]}},
                             {QStringLiteral("coordinateSystem"), QStringLiteral("image_pixels")}};
            if (hasSafeSourceImageId(outputProvenance)) {
                const auto& matrix = outputProvenance.localToSourceMatrix();
                const double startDenominator = matrix[6] * xy[0] + matrix[7] * xy[1] + matrix[8];
                const double endDenominator = matrix[6] * xy[2] + matrix[7] * xy[3] + matrix[8];
                const auto start = outputProvenance.mapLocalToSource(QPointF(xy[0], xy[1]));
                const auto end = outputProvenance.mapLocalToSource(QPointF(xy[2], xy[3]));
                if (start && end && std::signbit(startDenominator) == std::signbit(endDenominator)) {
                    line[QStringLiteral("sourceImageCoordinates")] =
                        QJsonObject{{QStringLiteral("sourceImageId"), outputProvenance.sourceImageId},
                                    {QStringLiteral("coordinateSystem"), QStringLiteral("source_image_pixels")},
                                    {QStringLiteral("start"), QJsonArray{start->x(), start->y()}},
                                    {QStringLiteral("end"), QJsonArray{end->x(), end->y()}}};
                }
            }
            result[QStringLiteral("value")] = line;
            return result;
        }
        if (regionStatsCentroidPort != info.outputPorts.cend()) {
            if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")) ||
                params.contains(QStringLiteral("maskOffset")) || params.contains(QStringLiteral("polygonOffset")) ||
                params.contains(QStringLiteral("polygonLimit")))
                return makeToolError(QStringLiteral("RegionStats centroid output does not accept pagination"),
                                     QStringLiteral("INVALID_PARAM"));
            if (value.userType() != QMetaType::QPointF)
                return makeToolError(QStringLiteral("RegionStats centroid must contain a QPointF value"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            const QPointF point = value.toPointF();
            if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
                return makeToolError(QStringLiteral("RegionStats centroid contains a non-finite coordinate"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));

            result[QStringLiteral("type")] = QStringLiteral("Point2D");
            result[QStringLiteral("coordinateSystem")] = QStringLiteral("image_pixels");
            result[QStringLiteral("value")] = QJsonArray{point.x(), point.y()};
            if (hasSafeSourceImageId(outputProvenance)) {
                QString regionSource;
                QString imageSource;
                int regionConnections = 0;
                int imageConnections = 0;
                for (const ModuleConnection& connection : proj->connections()) {
                    if (connection.toModuleId != instanceId || connection.edgeType == QLatin1String("control"))
                        continue;
                    if (connection.toPort == QLatin1String("region")) {
                        regionSource = connection.fromModuleId;
                        ++regionConnections;
                    } else if (connection.toPort == QLatin1String("image")) {
                        imageSource = connection.fromModuleId;
                        ++imageConnections;
                    }
                }
                const auto sourceModule = proj->moduleById(regionSource);
                const PluginInfo sourceInfo =
                    sourceModule ? PluginManager::instance().pluginInfo(sourceModule->moduleId) : PluginInfo{};
                if (regionConnections == 1 && imageConnections == 1 && regionSource == imageSource &&
                    sourceInfo.id == QStringLiteral("com.deeplux.plugin.sampredict")) {
                    if (const auto sourcePoint = outputProvenance.mapLocalToSource(point)) {
                        result[QStringLiteral("sourceImageCoordinates")] =
                            QJsonObject{{QStringLiteral("sourceImageId"), outputProvenance.sourceImageId},
                                        {QStringLiteral("coordinateSystem"), QStringLiteral("source_image_pixels")},
                                        {QStringLiteral("value"), QJsonArray{sourcePoint->x(), sourcePoint->y()}}};
                    }
                }
            }
            return result;
        }
        if (colorCenterPort != info.outputPorts.cend() || blobCenterPort != info.outputPorts.cend()) {
            const QString source =
                blobCenterPort != info.outputPorts.cend() ? QStringLiteral("Blob") : QStringLiteral("ColorRecognition");
            if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")))
                return makeToolError(QStringLiteral("%1 Point2D output does not accept pagination").arg(source),
                                     QStringLiteral("INVALID_PARAM"));
            if (value.userType() != QMetaType::QPointF)
                return makeToolError(QStringLiteral("%1 center must contain a QPointF value").arg(source),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            const QPointF point = value.toPointF();
            if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
                return makeToolError(QStringLiteral("%1 center contains a non-finite coordinate").arg(source),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));

            result["type"] = QStringLiteral("Point2D");
            result["coordinateSystem"] = QStringLiteral("image_pixels");
            result["value"] = QJsonArray{point.x(), point.y()};
            if (hasSafeSourceImageId(outputProvenance)) {
                if (const auto sourcePoint = outputProvenance.mapLocalToSource(point)) {
                    result["sourceImageCoordinates"] =
                        QJsonObject{{"sourceImageId", outputProvenance.sourceImageId},
                                    {"coordinateSystem", QStringLiteral("source_image_pixels")},
                                    {"value", QJsonArray{sourcePoint->x(), sourcePoint->y()}}};
                }
            }
            return result;
        }
        if (measurementInputPointPort != info.outputPorts.cend() &&
            output.data(QStringLiteral("measurement_input_mode")).toString() == QStringLiteral("point_pair")) {
            if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")) ||
                params.contains(QStringLiteral("maskOffset")) || params.contains(QStringLiteral("polygonOffset")) ||
                params.contains(QStringLiteral("polygonLimit")))
                return makeToolError(QStringLiteral("MeasurementInput point-pair output does not accept pagination"),
                                     QStringLiteral("INVALID_PARAM"));
            if (value.type() != QVariant::List)
                return makeToolError(QStringLiteral("MeasurementInput point-pair output must be a numeric list"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            const QVariantList coordinates = value.toList();
            if (coordinates.size() != 2 && coordinates.size() != 3)
                return makeToolError(
                    QStringLiteral("MeasurementInput point_pair output must contain two or three coordinates"),
                    QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            double xy[3]{};
            for (int i = 0; i < coordinates.size(); ++i) {
                switch (coordinates.at(i).type()) {
                case QVariant::Int:
                case QVariant::UInt:
                case QVariant::LongLong:
                case QVariant::ULongLong:
                case QVariant::Double:
                    break;
                default:
                    return makeToolError(
                        QStringLiteral("MeasurementInput point_pair output contains a non-numeric coordinate"),
                        QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                }
                bool ok = false;
                xy[i] = coordinates.at(i).toDouble(&ok);
                if (!ok || !std::isfinite(xy[i]))
                    return makeToolError(
                        QStringLiteral("MeasurementInput point_pair output contains a non-finite coordinate"),
                        QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            }
            const QString coordinateFrame = output.data(QStringLiteral("coordinate_frame")).toString();
            if (coordinates.size() == 2 && coordinateFrame == QLatin1String("ImageLocalPixel")) {
                result[QStringLiteral("type")] = QStringLiteral("Point2D");
                result[QStringLiteral("coordinateSystem")] = QStringLiteral("image_pixels");
                result[QStringLiteral("value")] = QJsonArray{xy[0], xy[1]};
                if (hasSafeSourceImageId(outputProvenance)) {
                    if (const auto sourcePoint = outputProvenance.mapLocalToSource(QPointF(xy[0], xy[1]))) {
                        result[QStringLiteral("sourceImageCoordinates")] =
                            QJsonObject{{QStringLiteral("sourceImageId"), outputProvenance.sourceImageId},
                                        {QStringLiteral("coordinateSystem"), QStringLiteral("source_image_pixels")},
                                        {QStringLiteral("value"), QJsonArray{sourcePoint->x(), sourcePoint->y()}}};
                    }
                }
                return result;
            }
            if (coordinates.size() == 3 && coordinateFrame == QLatin1String("World3D")) {
                result[QStringLiteral("type")] = QStringLiteral("Point3D");
                result[QStringLiteral("coordinateFrame")] = QStringLiteral("World3D");
                result[QStringLiteral("value")] = QJsonArray{xy[0], xy[1], xy[2]};
                return result;
            }
        }
        if (distancePLFootPointPort != info.outputPorts.cend() &&
            output.data(QStringLiteral("coordinate_frame")).toString() == QStringLiteral("ImageLocalPixel")) {
            if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")) ||
                params.contains(QStringLiteral("maskOffset")) || params.contains(QStringLiteral("polygonOffset")) ||
                params.contains(QStringLiteral("polygonLimit")))
                return makeToolError(QStringLiteral("DistancePL Point2D output does not accept pagination"),
                                     QStringLiteral("INVALID_PARAM"));
            if (value.userType() != qMetaTypeId<QPointF>())
                return makeToolError(QStringLiteral("DistancePL foot_point must contain a QPointF value"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            const QPointF point = value.toPointF();
            if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
                return makeToolError(QStringLiteral("DistancePL foot_point contains a non-finite coordinate"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            result[QStringLiteral("type")] = QStringLiteral("Point2D");
            result[QStringLiteral("coordinateSystem")] = QStringLiteral("image_pixels");
            result[QStringLiteral("value")] = QJsonArray{point.x(), point.y()};
            if (hasSafeSourceImageId(outputProvenance)) {
                if (const auto sourcePoint = outputProvenance.mapLocalToSource(point)) {
                    result[QStringLiteral("sourceImageCoordinates")] =
                        QJsonObject{{QStringLiteral("sourceImageId"), outputProvenance.sourceImageId},
                                    {QStringLiteral("coordinateSystem"), QStringLiteral("source_image_pixels")},
                                    {QStringLiteral("value"), QJsonArray{sourcePoint->x(), sourcePoint->y()}}};
                }
            }
            return result;
        }
        if (pointSurfaceFootPointPort != info.outputPorts.cend() &&
            output.data(QStringLiteral("coordinate_frame")).toString() == QStringLiteral("World3D")) {
            if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")) ||
                params.contains(QStringLiteral("maskOffset")) || params.contains(QStringLiteral("polygonOffset")) ||
                params.contains(QStringLiteral("polygonLimit")))
                return makeToolError(QStringLiteral("PointSurfaceDistance Point3D output does not accept pagination"),
                                     QStringLiteral("INVALID_PARAM"));
            if (value.type() != QVariant::List || value.toList().size() != 3)
                return makeToolError(QStringLiteral("PointSurfaceDistance foot_point must contain three coordinates"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            for (const QVariant& coordinate : value.toList()) {
                switch (coordinate.type()) {
                case QVariant::Int:
                case QVariant::UInt:
                case QVariant::LongLong:
                case QVariant::ULongLong:
                case QVariant::Double:
                    break;
                default:
                    return makeToolError(QStringLiteral("PointSurfaceDistance foot_point contains a non-numeric value"),
                                         QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                }
                bool ok = false;
                const double number = coordinate.toDouble(&ok);
                if (!ok || !std::isfinite(number))
                    return makeToolError(QStringLiteral("PointSurfaceDistance foot_point contains a non-finite value"),
                                         QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            }
            bool supported = false;
            const QJsonValue jsonValue = outputValueToJson(value, &supported);
            if (!supported || !jsonValue.isArray())
                return makeToolError(QStringLiteral("PointSurfaceDistance foot_point cannot be serialized"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            result[QStringLiteral("type")] = QStringLiteral("Point3D");
            result[QStringLiteral("coordinateFrame")] = QStringLiteral("World3D");
            result[QStringLiteral("value")] = jsonValue;
            return result;
        }
        if (ellipsePort != info.outputPorts.cend()) {
            if (value.userType() != qMetaTypeId<Ellipse2D>() || !value.value<Ellipse2D>().isValid())
                return makeToolError(QStringLiteral("Ellipse2D output must contain a valid Ellipse2D value"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            result["type"] = QStringLiteral("Ellipse2D");
        }
        if (fitPlanePort != info.outputPorts.cend()) {
            if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")))
                return makeToolError(QStringLiteral("FitPlane Plane3D output does not accept array pagination"),
                                     QStringLiteral("INVALID_PARAM"));
            if (value.type() != QVariant::List || value.toList().size() != 9)
                return makeToolError(QStringLiteral("FitPlane Plane3D output must contain exactly nine finite numbers"),
                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
            QJsonArray plane;
            for (const QVariant& coordinate : value.toList()) {
                switch (coordinate.type()) {
                case QVariant::Int:
                case QVariant::UInt:
                case QVariant::LongLong:
                case QVariant::ULongLong:
                case QVariant::Double:
                    break;
                default:
                    return makeToolError(QStringLiteral("FitPlane Plane3D output contains a non-numeric coordinate"),
                                         QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                }
                bool ok = false;
                const double number = coordinate.toDouble(&ok);
                if (!ok || !std::isfinite(number))
                    return makeToolError(QStringLiteral("FitPlane Plane3D output contains a non-finite coordinate"),
                                         QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                plane.append(number);
            }
            result["type"] = QStringLiteral("Plane3D");
            // FitPlane 已把输入的裁剪溯源（localToSource）计入像素映射，输出的 XYZ 落在源图
            // 坐标系；未携带 provenance 时 local 与 source 等价，该标签同样成立。
            result["coordinateSystem"] = QStringLiteral("height_map_source_scaled_xyz");
            result["unitBasis"] = QJsonArray{"pixelSizeX", "pixelSizeY", "zScale"};
            result["value"] = plane;
            return result;
        }
        const bool isJsonArray = value.userType() == qMetaTypeId<QJsonArray>();
        const bool isList = value.type() == QVariant::List || value.type() == QVariant::StringList || isJsonArray ||
                            value.userType() == qMetaTypeId<DetectionList>() ||
                            value.userType() == qMetaTypeId<QVector<QPointF>>();
        const bool linesDistanceNearestSegmentKey =
            !fromPort && info.id == QStringLiteral("com.deeplux.plugin.linesdistance") &&
            selected == QStringLiteral("nearest_segment") && linePort != info.outputPorts.cend();
        if (linePort != info.outputPorts.cend() && (!measurementInputLine || measurementInputImageLine) &&
            !linesDistanceNearestSegmentKey) {
            if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")) ||
                params.contains(QStringLiteral("maskOffset")) || params.contains(QStringLiteral("polygonOffset")) ||
                params.contains(QStringLiteral("polygonLimit")))
                return makeToolError(QStringLiteral("Line2D output does not accept pagination or mask parameters"),
                                     QStringLiteral("INVALID_PARAM"));
            if (value.type() != QVariant::List || value.toList().size() != 4) {
                QJsonObject error =
                    makeToolError(QStringLiteral("Line2D output must contain exactly four numeric coordinates"),
                                  QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                error[QStringLiteral("status")] = QStringLiteral("error");
                return error;
            }
            const QVariantList coordinates = value.toList();
            double xy[4]{};
            for (int i = 0; i < 4; ++i) {
                switch (coordinates.at(i).type()) {
                case QVariant::Int:
                case QVariant::UInt:
                case QVariant::LongLong:
                case QVariant::ULongLong:
                case QVariant::Double:
                    break;
                default: {
                    QJsonObject error = makeToolError(QStringLiteral("Line2D output contains a non-numeric coordinate"),
                                                      QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                    error[QStringLiteral("status")] = QStringLiteral("error");
                    return error;
                }
                }
                bool ok = false;
                xy[i] = coordinates.at(i).toDouble(&ok);
                if (!ok || !std::isfinite(xy[i])) {
                    QJsonObject error = makeToolError(QStringLiteral("Line2D output contains a non-finite coordinate"),
                                                      QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                    error[QStringLiteral("status")] = QStringLiteral("error");
                    return error;
                }
            }
            result["type"] = QStringLiteral("Line2D");
            QJsonObject line{{QStringLiteral("start"), QJsonArray{xy[0], xy[1]}},
                             {QStringLiteral("end"), QJsonArray{xy[2], xy[3]}},
                             {QStringLiteral("coordinateSystem"), QStringLiteral("image_pixels")}};
            if (hasSafeSourceImageId(outputProvenance)) {
                const auto& matrix = outputProvenance.localToSourceMatrix();
                const double startDenominator = matrix[6] * xy[0] + matrix[7] * xy[1] + matrix[8];
                const double endDenominator = matrix[6] * xy[2] + matrix[7] * xy[3] + matrix[8];
                const auto start = outputProvenance.mapLocalToSource(QPointF(xy[0], xy[1]));
                const auto end = outputProvenance.mapLocalToSource(QPointF(xy[2], xy[3]));
                if (start && end && std::signbit(startDenominator) == std::signbit(endDenominator)) {
                    line[QStringLiteral("sourceImageCoordinates")] =
                        QJsonObject{{QStringLiteral("sourceImageId"), outputProvenance.sourceImageId},
                                    {QStringLiteral("coordinateSystem"), QStringLiteral("source_image_pixels")},
                                    {QStringLiteral("start"), QJsonArray{start->x(), start->y()}},
                                    {QStringLiteral("end"), QJsonArray{end->x(), end->y()}}};
                }
            }
            result["value"] = line;
        } else {
            if (isList) {
                if (params.contains(QStringLiteral("maskOffset")))
                    return makeToolError(QStringLiteral("maskOffset is only available for region outputs"),
                                         QStringLiteral("INVALID_PARAM"));
                if (params.contains(QStringLiteral("polygonOffset")) || params.contains(QStringLiteral("polygonLimit")))
                    return makeToolError(QStringLiteral("polygon pagination is only available for Region2D outputs"),
                                         QStringLiteral("INVALID_PARAM"));
                const QJsonValue offsetParam = params.value(QStringLiteral("offset"));
                const QJsonValue limitParam = params.value(QStringLiteral("limit"));
                const int offset = offsetParam.isUndefined() ? 0 : offsetParam.toInt(-1);
                const int limit = limitParam.isUndefined() ? kDefaultOutputPageSize : limitParam.toInt(-1);
                if (offset < 0 || limit < 1 || limit > kMaxOutputPageSize ||
                    (!offsetParam.isUndefined() && !offsetParam.isDouble()) ||
                    (!limitParam.isUndefined() && !limitParam.isDouble()))
                    return makeToolError(QStringLiteral("offset must be >= 0 and limit must be 1..1000"),
                                         QStringLiteral("INVALID_PARAM"));
                QVariantList rows;
                if (isJsonArray)
                    rows = value.value<QJsonArray>().toVariantList();
                else if (value.userType() != qMetaTypeId<DetectionList>())
                    rows = value.toList();
                const DetectionList detections =
                    value.userType() == qMetaTypeId<DetectionList>() ? value.value<DetectionList>() : DetectionList{};
                const QVector<QPointF> pointSet = value.userType() == qMetaTypeId<QVector<QPointF>>()
                                                      ? value.value<QVector<QPointF>>()
                                                      : QVector<QPointF>{};
                if (value.userType() == qMetaTypeId<QVector<QPointF>>()) {
                    for (const QPointF& point : pointSet) {
                        if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
                            return makeToolError(QStringLiteral("Point set contains a non-finite coordinate"),
                                                 QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                    }
                }
                const int totalRows =
                    value.userType() == qMetaTypeId<DetectionList>()
                        ? detections.size()
                        : (value.userType() == qMetaTypeId<QVector<QPointF>>() ? pointSet.size() : rows.size());
                const bool includePointSetSource = measurementImagePointSet && hasSafeSourceImageId(outputProvenance);
                if (measurementImagePointSet) {
                    result["type"] = QStringLiteral("PointSet2D");
                    result["coordinateSystem"] = QStringLiteral("image_pixels");
                }
                QJsonArray page;
                QJsonArray sourcePointPage;
                for (int i = offset; i < totalRows && page.size() < limit; ++i) {
                    if (value.userType() == qMetaTypeId<DetectionList>()) {
                        const Detection& item = detections.items.at(i);
                        page.append(detectionToJson(item, outputProvenance));
                    } else if (value.userType() == qMetaTypeId<QVector<QPointF>>()) {
                        bool supported = false;
                        const QJsonValue json = outputValueToJson(QVariant::fromValue(pointSet.at(i)), &supported);
                        if (!supported)
                            return makeToolError(QStringLiteral("Array row %1 cannot be serialized").arg(i),
                                                 QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                        page.append(json);
                        if (includePointSetSource) {
                            const auto sourcePoint = outputProvenance.mapLocalToSource(pointSet.at(i));
                            sourcePointPage.append(sourcePoint
                                                       ? QJsonValue(QJsonArray{sourcePoint->x(), sourcePoint->y()})
                                                       : QJsonValue(QJsonValue::Null));
                        }
                    } else {
                        bool supported = false;
                        const QJsonValue json = outputValueToJson(rows.at(i), &supported, outputProvenance);
                        if (!supported)
                            return makeToolError(QStringLiteral("Array row %1 cannot be serialized").arg(i),
                                                 QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                        page.append(json);
                    }
                }
                result["totalRows"] = totalRows;
                result["offset"] = offset;
                result["limit"] = limit;
                result["value"] = page;
                result["truncated"] = offset + page.size() < totalRows;
                if (includePointSetSource) {
                    result["sourceImageCoordinates"] =
                        QJsonObject{{"sourceImageId", outputProvenance.sourceImageId},
                                    {"coordinateSystem", QStringLiteral("source_image_pixels")},
                                    {"points", sourcePointPage}};
                }
                while (!page.isEmpty() &&
                       QJsonDocument(result).toJson(QJsonDocument::Compact).size() > kOutputResponseLimit) {
                    page.removeLast();
                    result["value"] = page;
                    if (includePointSetSource) {
                        sourcePointPage.removeLast();
                        QJsonObject sourceCoordinates = result["sourceImageCoordinates"].toObject();
                        sourceCoordinates["points"] = sourcePointPage;
                        result["sourceImageCoordinates"] = sourceCoordinates;
                    }
                    result["truncated"] = true;
                }
                if (page.isEmpty() && offset < totalRows)
                    return makeToolError(QStringLiteral("Array row %1 exceeds the 64 KiB response limit").arg(offset),
                                         QStringLiteral("ROW_TOO_LARGE"), false,
                                         QJsonObject{{"runId", runId}, {"instanceId", instanceId}, {"row", offset}});
            } else {
                if (params.contains(QStringLiteral("offset")) || params.contains(QStringLiteral("limit")))
                    return makeToolError(QStringLiteral("Pagination is only available for array outputs"),
                                         QStringLiteral("INVALID_PARAM"));
                const bool isRegion = value.userType() == qMetaTypeId<Region2D>();
                if ((params.contains(QStringLiteral("polygonOffset")) ||
                     params.contains(QStringLiteral("polygonLimit"))) &&
                    !isRegion)
                    return makeToolError(QStringLiteral("polygon pagination is only available for Region2D outputs"),
                                         QStringLiteral("INVALID_PARAM"));
                if (params.contains(QStringLiteral("maskOffset")) && value.userType() != qMetaTypeId<Region2D>())
                    return makeToolError(QStringLiteral("maskOffset is only available for region outputs"),
                                         QStringLiteral("INVALID_PARAM"));
                bool supported = false;
                const QJsonValue jsonValue = outputValueToJson(value, &supported, outputProvenance);
                if (!supported)
                    return makeToolError(QStringLiteral("Output type cannot be serialized: %1")
                                             .arg(QString::fromLatin1(value.typeName())),
                                         QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                result["value"] = jsonValue;
                if (params.value(QStringLiteral("preview")).toBool() &&
                    value.userType() == qMetaTypeId<PointCloudData>()) {
                    const PointCloudData& cloud = *static_cast<const PointCloudData*>(value.constData());
                    QJsonArray sample;
                    for (size_t i = 0; i < qMin<size_t>(64, cloud.points.size()); ++i) {
                        const auto& point = cloud.points[i];
                        if (!point.allFinite()) {
                            sample = QJsonArray();
                            result["previewUnavailable"] = QStringLiteral("non-finite point coordinate");
                            break;
                        }
                        sample.append(QJsonArray{point.x(), point.y(), point.z()});
                    }
                    if (!result.contains("previewUnavailable"))
                        result["preview"] = QJsonObject{{"kind", "point_sample"},
                                                        {"coordinateSystem", "unspecified"},
                                                        {"points", sample},
                                                        {"sampleCount", sample.size()},
                                                        {"totalPoints", static_cast<qint64>(cloud.size())}};
                } else if (params.value(QStringLiteral("preview")).toBool() &&
                           value.userType() == qMetaTypeId<Region2D>()) {
                    const Region2D& region = *static_cast<const Region2D*>(value.constData());
                    QJsonArray polygon;
                    for (int i = 0; i < qMin(64, region.polygon.size()); ++i)
                        polygon.append(QJsonArray{region.polygon.at(i).x(), region.polygon.at(i).y()});
                    QJsonObject preview{{"kind", "region"},
                                        {"polygon", polygon},
                                        {"totalPolygonPoints", region.polygon.size()},
                                        {"coordinateSystem", "image_pixels"}};
                    // shortcut: pixel preview is capped at 1 MP/1 MiB RLE; larger masks need a streamed export tool.
                    if (!region.maskRle.isEmpty() && output.width() > 0 && output.height() > 0 &&
                        static_cast<qint64>(output.width()) * output.height() <= 1024 * 1024 &&
                        region.maskRle.size() <= 1024 * 1024 && region.maskRle.toUtf8().size() <= 1024 * 1024) {
                        bool ok = false;
                        const QImage mask =
                            MaskOps::decodeRle(region.maskRle, QSize(output.width(), output.height()), &ok);
                        if (ok) {
                            const QImage thumbnail = mask.scaled(64, 64, Qt::KeepAspectRatio, Qt::FastTransformation);
                            QByteArray encoded;
                            QBuffer buffer(&encoded);
                            if (buffer.open(QIODevice::WriteOnly) && thumbnail.save(&buffer, "PNG")) {
                                preview["mask"] =
                                    QJsonObject{{"mimeType", "image/png"},
                                                {"base64", QString::fromLatin1(encoded.toBase64())},
                                                {"width", thumbnail.width()},
                                                {"height", thumbnail.height()},
                                                {"sourceRect", QJsonArray{0, 0, output.width(), output.height()}}};
                            }
                        }
                    }
                    if (!region.maskRle.isEmpty() && !preview.contains("mask"))
                        preview["maskUnavailable"] = QStringLiteral("mask preview unavailable or exceeds safe limits");
                    result["preview"] = preview;
                }
                if (value.userType() == qMetaTypeId<Region2D>()) {
                    const Region2D& region = *static_cast<const Region2D*>(value.constData());
                    const bool requestPolygonPage = params.contains(QStringLiteral("polygonOffset")) ||
                                                    params.contains(QStringLiteral("polygonLimit"));
                    int polygonOffset = 0;
                    int polygonLimit = kDefaultOutputPageSize;
                    if (requestPolygonPage) {
                        const auto parsePageInteger = [](const QJsonValue& value, int fallback) -> int {
                            if (value.isUndefined())
                                return fallback;
                            if (!value.isDouble())
                                return -1;
                            const double number = value.toDouble();
                            if (!std::isfinite(number) || std::floor(number) != number ||
                                number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max())
                                return -1;
                            return static_cast<int>(number);
                        };
                        polygonOffset = parsePageInteger(params.value(QStringLiteral("polygonOffset")), 0);
                        polygonLimit =
                            parsePageInteger(params.value(QStringLiteral("polygonLimit")), kDefaultOutputPageSize);
                        if (polygonOffset < 0 || polygonLimit < 1 || polygonLimit > kMaxOutputPageSize)
                            return makeToolError(
                                QStringLiteral("polygonOffset must be >= 0 and polygonLimit must be 1..1000"),
                                QStringLiteral("INVALID_PARAM"));

                        QJsonArray localPoints;
                        QJsonArray sourcePoints;
                        bool sourcePageAvailable = hasSafeSourceImageId(outputProvenance);
                        const int polygonEnd = static_cast<int>(
                            qMin<qint64>(region.polygon.size(), static_cast<qint64>(polygonOffset) + polygonLimit));
                        for (int i = polygonOffset; i < polygonEnd; ++i) {
                            const QPointF point = region.polygon.at(i);
                            if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
                                return makeToolError(QStringLiteral("Region polygon contains a non-finite coordinate"),
                                                     QStringLiteral("UNSUPPORTED_OUTPUT_TYPE"));
                            localPoints.append(QJsonArray{point.x(), point.y()});
                            if (sourcePageAvailable) {
                                if (const auto mapped = outputProvenance.mapLocalToSource(point))
                                    sourcePoints.append(QJsonArray{mapped->x(), mapped->y()});
                                else
                                    sourcePageAvailable = false;
                            }
                        }

                        QJsonObject polygonPage{{"totalPoints", region.polygon.size()},
                                                {"offset", polygonOffset},
                                                {"limit", polygonLimit},
                                                {"truncated", static_cast<qint64>(polygonOffset) + localPoints.size() <
                                                                  region.polygon.size()},
                                                {"coordinateSystem", QStringLiteral("image_pixels")},
                                                {"points", localPoints}};
                        if (sourcePageAvailable && !localPoints.isEmpty())
                            polygonPage[QStringLiteral("sourceImageCoordinates")] =
                                QJsonObject{{"sourceImageId", outputProvenance.sourceImageId},
                                            {"coordinateSystem", QStringLiteral("source_image_pixels")},
                                            {"points", sourcePoints}};
                        result[QStringLiteral("polygonPage")] = polygonPage;
                    }
                    if (!region.maskRle.isEmpty()) {
                        result["maskExport"] = QJsonObject{{"tool", "get_module_output"},
                                                           {"runId", runId},
                                                           {"instanceId", instanceId},
                                                           {fromPort ? "port" : "key", selected},
                                                           {"totalChars", region.maskRle.size()},
                                                           {"chunkChars", 8192},
                                                           {"encoding", "json-rle-column-major"},
                                                           {"coordinateSystem", "image_pixels"},
                                                           {"width", output.width()},
                                                           {"height", output.height()}};
                    }
                    if (params.contains(QStringLiteral("maskOffset"))) {
                        const QJsonValue offsetValue = params.value(QStringLiteral("maskOffset"));
                        const int offset = offsetValue.toInt(-1);
                        if (!offsetValue.isDouble() || offset < 0 || offset > region.maskRle.size())
                            return makeToolError(QStringLiteral("maskOffset is outside the mask RLE range"),
                                                 QStringLiteral("INVALID_PARAM"));
                        const QString chunk = region.maskRle.mid(offset, 8192);
                        result["maskRleChunk"] = chunk;
                        result["nextMaskOffset"] = offset + chunk.size();
                    }
                }
                if (QJsonDocument(result).toJson(QJsonDocument::Compact).size() > kOutputResponseLimit &&
                    result.contains("preview")) {
                    result.remove("preview");
                    result["previewTruncated"] = true;
                }
                if (result.contains(QStringLiteral("polygonPage"))) {
                    QJsonObject polygonPage = result.value(QStringLiteral("polygonPage")).toObject();
                    QJsonArray localPoints = polygonPage.value(QStringLiteral("points")).toArray();
                    QJsonObject sourceCoordinates =
                        polygonPage.value(QStringLiteral("sourceImageCoordinates")).toObject();
                    QJsonArray sourcePoints = sourceCoordinates.value(QStringLiteral("points")).toArray();
                    while (!localPoints.isEmpty() &&
                           QJsonDocument(result).toJson(QJsonDocument::Compact).size() > kOutputResponseLimit) {
                        localPoints.removeLast();
                        if (!sourcePoints.isEmpty())
                            sourcePoints.removeLast();
                        polygonPage[QStringLiteral("points")] = localPoints;
                        polygonPage[QStringLiteral("truncated")] = true;
                        if (!sourceCoordinates.isEmpty()) {
                            sourceCoordinates[QStringLiteral("points")] = sourcePoints;
                            polygonPage[QStringLiteral("sourceImageCoordinates")] = sourceCoordinates;
                        }
                        result[QStringLiteral("polygonPage")] = polygonPage;
                    }
                    if (localPoints.isEmpty() && polygonPage.contains(QStringLiteral("sourceImageCoordinates"))) {
                        polygonPage.remove(QStringLiteral("sourceImageCoordinates"));
                        result[QStringLiteral("polygonPage")] = polygonPage;
                    }
                }
                if (QJsonDocument(result).toJson(QJsonDocument::Compact).size() > kOutputResponseLimit) {
                    result.remove("value");
                    result["status"] = QStringLiteral("truncated");
                    result["hint"] = QStringLiteral("Output exceeds 64 KiB; no inline value returned");
                }
            }
        }
        if (pointSurfaceFootScalarWorld3D &&
            result.value(QStringLiteral("status")).toString() == QLatin1String("available") &&
            result.contains(QStringLiteral("value")))
            result[QStringLiteral("coordinateFrame")] = QStringLiteral("World3D");
        return result;
    }

    return makeToolError(QStringLiteral("No %1 '%2' for module %3")
                             .arg(fromPort ? QStringLiteral("port") : QStringLiteral("key"), selected, instanceId),
                         QStringLiteral("OUTPUT_NOT_FOUND"));
}

// 阶段 3（G3）：有界、非阻塞等待——超时返回 pending/timeout，不把超时当失败
QJsonObject AgentActor::waitForRun(const QJsonObject& params) {
    QJsonObject result = getRunResults(params);
    if (result.contains(QStringLiteral("error")))
        return result;
    if (!result.contains(QStringLiteral("runId")))
        return makeToolError(QStringLiteral("No run to wait for"), QStringLiteral("RUN_NOT_FOUND"));
    if (result.value(QStringLiteral("isBusy")).toBool()) {
        result["status"] = QStringLiteral("pending");
        result["retryAfterMs"] = 50;
    }
    return result;
}

} // namespace DeepLux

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

static void ensureAgentResourcesGlobal() {
    static const bool initialized = []() {
        Q_INIT_RESOURCE(agent_resources);
        return true;
    }();
    Q_UNUSED(initialized)
}

namespace DeepLux::AgentActorDetail {

void ensureAgentResources() {
    ensureAgentResourcesGlobal();
}

QJsonObject dataSourceFileSnapshot(const QString& path) {
    const QFileInfo info(path);
    QJsonObject snapshot{{QStringLiteral("path"), info.absoluteFilePath()},
                         {QStringLiteral("resolvedPath"), info.canonicalFilePath()},
                         {QStringLiteral("readable"), false}};
    if (!info.exists() || !info.isFile())
        return snapshot;

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return snapshot;

    bool identityAvailable = false;
    QString identity;
#ifdef Q_OS_UNIX
    struct stat status {};
    if (fstat(file.handle(), &status) == 0) {
        identity = QStringLiteral("%1:%2").arg(QString::number(static_cast<qulonglong>(status.st_dev)),
                                               QString::number(static_cast<qulonglong>(status.st_ino)));
        identityAvailable = true;
    }
#elif defined(Q_OS_WIN)
    const intptr_t nativeHandle = _get_osfhandle(file.handle());
    BY_HANDLE_FILE_INFORMATION fileInfo{};
    if (nativeHandle != -1 && GetFileInformationByHandle(reinterpret_cast<HANDLE>(nativeHandle), &fileInfo)) {
        identity = QStringLiteral("%1:%2:%3")
                       .arg(fileInfo.dwVolumeSerialNumber)
                       .arg(fileInfo.nFileIndexHigh, 8, 16, QLatin1Char('0'))
                       .arg(fileInfo.nFileIndexLow, 8, 16, QLatin1Char('0'));
        identityAvailable = true;
    }
#endif

    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 bytes = 0;
    constexpr qint64 chunkBytes = 1024 * 1024;
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(chunkBytes);
        if (chunk.isEmpty() && file.error() != QFileDevice::NoError)
            return snapshot;
        if (chunk.isEmpty())
            break;
        hash.addData(chunk);
        bytes += chunk.size();
    }
    if (file.error() != QFileDevice::NoError)
        return snapshot;

    snapshot.insert(QStringLiteral("readable"), true);
    snapshot.insert(QStringLiteral("byteCount"), bytes);
    snapshot.insert(QStringLiteral("sha256"), QString::fromLatin1(hash.result().toHex()));
    snapshot.insert(QStringLiteral("fileIdentityAvailable"), identityAvailable);
    if (identityAvailable)
        snapshot.insert(QStringLiteral("fileIdentity"), identity);
    return snapshot;
}

bool sameDataSourceFileSnapshot(const QJsonObject& approved, const QJsonObject& current) {
    return approved.value(QStringLiteral("readable")).toBool() &&
           approved.value(QStringLiteral("fileIdentityAvailable")).toBool() &&
           current.value(QStringLiteral("readable")).toBool() &&
           current.value(QStringLiteral("fileIdentityAvailable")).toBool() &&
           approved.value(QStringLiteral("path")) == current.value(QStringLiteral("path")) &&
           approved.value(QStringLiteral("resolvedPath")) == current.value(QStringLiteral("resolvedPath")) &&
           approved.value(QStringLiteral("byteCount")) == current.value(QStringLiteral("byteCount")) &&
           approved.value(QStringLiteral("sha256")) == current.value(QStringLiteral("sha256")) &&
           approved.value(QStringLiteral("fileIdentity")) == current.value(QStringLiteral("fileIdentity"));
}

QByteArray dataSourceImportProjectFingerprint(QJsonObject projectJson) {
    // Project::addDataSource calls touch() and refreshes only this timestamp.
    projectJson.remove(QStringLiteral("modified"));
    return QCryptographicHash::hash(QJsonDocument(projectJson).toJson(QJsonDocument::Compact), QCryptographicHash::Sha1)
        .toHex();
}

bool hasSafeSourceImageId(const ImageCoordinateProvenance& provenance) {
    const QUuid sourceId(provenance.sourceImageId);
    return provenance.isValid() && !sourceId.isNull() &&
           sourceId.toString(QUuid::WithoutBraces).compare(provenance.sourceImageId, Qt::CaseInsensitive) == 0;
}

QJsonObject detectionToJson(const Detection& detection, const ImageCoordinateProvenance& provenance) {
    QJsonObject result{{"x", detection.x},
                       {"y", detection.y},
                       {"width", detection.width},
                       {"height", detection.height},
                       {"score", detection.score},
                       {"label", detection.label},
                       {"coordinateSystem", QStringLiteral("image_pixels")}};
    if (hasSafeSourceImageId(provenance)) {
        if (const auto bounds =
                provenance.mapRectToSourceBounds(QRectF(detection.x, detection.y, detection.width, detection.height))) {
            result[QStringLiteral("sourceImageCoordinates")] =
                QJsonObject{{"sourceImageId", provenance.sourceImageId},
                            {"coordinateSystem", QStringLiteral("source_image_pixels")},
                            {"bbox", QJsonArray{bounds->x(), bounds->y(), bounds->width(), bounds->height()}}};
        }
    }
    return result;
}

QJsonObject imageOutputSummary(const ImageData& image) {
    QJsonObject summary{{"width", image.width()},
                        {"height", image.height()},
                        {"channels", image.channels()},
                        {"format", image.format()},
                        {"coordinateSystem", QStringLiteral("image_pixels")}};
    const ImageCoordinateProvenance provenance = image.coordinateProvenance();
    if (hasSafeSourceImageId(provenance)) {
        QJsonArray matrix;
        for (double coefficient : provenance.localToSourceMatrix())
            matrix.append(coefficient);
        summary[QStringLiteral("sourceCoordinates")] = QJsonObject{{"sourceImageId", provenance.sourceImageId},
                                                                   {"sourceWidth", provenance.sourceSize.width()},
                                                                   {"sourceHeight", provenance.sourceSize.height()},
                                                                   {"localToSource", matrix}};
    }
    if (image.hasData(QStringLiteral("height_invalid_value")))
        summary["noData"] = QJsonValue::fromVariant(image.data(QStringLiteral("height_invalid_value")));
    return summary;
}

QJsonValue outputValueToJson(const QVariant& value, bool* supported, const ImageCoordinateProvenance& imageProvenance) {
    *supported = true;
    if (value.userType() == QMetaType::QPointF) {
        const QPointF point = value.toPointF();
        if (!std::isfinite(point.x()) || !std::isfinite(point.y())) {
            *supported = false;
            return QJsonValue();
        }
        return QJsonArray{point.x(), point.y()};
    }
    if (value.userType() == qMetaTypeId<QVector<QPointF>>()) {
        QJsonArray points;
        for (const QPointF& point : value.value<QVector<QPointF>>()) {
            if (!std::isfinite(point.x()) || !std::isfinite(point.y())) {
                *supported = false;
                return QJsonValue();
            }
            points.append(QJsonArray{point.x(), point.y()});
        }
        return points;
    }
    if (value.userType() == qMetaTypeId<ImageData>())
        return imageOutputSummary(value.value<ImageData>());
    if (value.userType() == qMetaTypeId<PointCloudData>()) {
        const PointCloudData& cloud = *static_cast<const PointCloudData*>(value.constData());
        return QJsonObject{{"pointCount", static_cast<qint64>(cloud.size())},
                           {"hasNormals", cloud.hasNormals()},
                           {"hasColors", cloud.hasColors()},
                           {"coordinateSystem", QStringLiteral("unspecified")}};
    }
    if (value.userType() == qMetaTypeId<Circle2D>()) {
        const Circle2D circle = value.value<Circle2D>();
        QJsonObject result{{"centerX", circle.centerX},
                           {"centerY", circle.centerY},
                           {"radius", circle.radius},
                           {"score", circle.score},
                           {"coordinateSystem", QStringLiteral("image_pixels")}};
        if (hasSafeSourceImageId(imageProvenance)) {
            if (const auto center = imageProvenance.mapLocalToSource(QPointF(circle.centerX, circle.centerY))) {
                result[QStringLiteral("sourceImageCoordinates")] =
                    QJsonObject{{"sourceImageId", imageProvenance.sourceImageId},
                                {"coordinateSystem", QStringLiteral("source_image_pixels")},
                                {"centerX", center->x()},
                                {"centerY", center->y()}};
            }
        }
        return result;
    }
    if (value.userType() == qMetaTypeId<Ellipse2D>()) {
        const Ellipse2D ellipse = value.value<Ellipse2D>();
        if (!ellipse.isValid()) {
            *supported = false;
            return QJsonValue();
        }
        QJsonObject result{
            {"centerX", ellipse.centerX},           {"centerY", ellipse.centerY},
            {"majorRadius", ellipse.majorRadius},   {"minorRadius", ellipse.minorRadius},
            {"angleDegrees", ellipse.angleDegrees}, {"coordinateSystem", QStringLiteral("image_pixels")}};
        if (hasSafeSourceImageId(imageProvenance)) {
            if (const auto center = imageProvenance.mapLocalToSource(QPointF(ellipse.centerX, ellipse.centerY))) {
                result[QStringLiteral("sourceImageCoordinates")] =
                    QJsonObject{{"sourceImageId", imageProvenance.sourceImageId},
                                {"coordinateSystem", QStringLiteral("source_image_pixels")},
                                {"centerX", center->x()},
                                {"centerY", center->y()}};
            }
        }
        return result;
    }
    if (value.userType() == qMetaTypeId<DetectionList>()) {
        QJsonArray items;
        for (const Detection& item : value.value<DetectionList>().items)
            items.append(detectionToJson(item, imageProvenance));
        return items;
    }
    if (value.userType() == qMetaTypeId<Region2D>()) {
        const Region2D& region = *static_cast<const Region2D*>(value.constData());
        QJsonObject result{
            {"label", region.label},
            {"bbox", QJsonArray{region.bbox.x(), region.bbox.y(), region.bbox.width(), region.bbox.height()}},
            {"polygonPointCount", region.polygon.size()},
            {"maskRleChars", region.maskRle.size()},
            {"score", region.score},
            {"coordinateSystem", QStringLiteral("image_pixels")}};
        if (hasSafeSourceImageId(imageProvenance)) {
            if (const auto bounds = imageProvenance.mapRectToSourceBounds(region.bbox)) {
                result[QStringLiteral("sourceImageCoordinates")] =
                    QJsonObject{{"sourceImageId", imageProvenance.sourceImageId},
                                {"coordinateSystem", QStringLiteral("source_image_pixels")},
                                {"bbox", QJsonArray{bounds->x(), bounds->y(), bounds->width(), bounds->height()}}};
            }
        }
        return result;
    }
    if (value.type() == QVariant::List || value.type() == QVariant::StringList) {
        QJsonArray array;
        for (const QVariant& item : value.toList()) {
            const QJsonValue json = outputValueToJson(item, supported, imageProvenance);
            if (!*supported)
                return QJsonValue();
            array.append(json);
        }
        return array;
    }
    if (value.type() == QVariant::Map || value.type() == QVariant::Hash) {
        QJsonObject object;
        const QVariantMap map = value.toMap();
        for (auto it = map.cbegin(); it != map.cend(); ++it) {
            const QJsonValue json = outputValueToJson(it.value(), supported, imageProvenance);
            if (!*supported)
                return QJsonValue();
            object[it.key()] = json;
        }
        return object;
    }
    switch (value.type()) {
    case QVariant::Bool:
    case QVariant::Int:
    case QVariant::UInt:
    case QVariant::LongLong:
    case QVariant::ULongLong:
    case QVariant::Double:
        if (!std::isfinite(value.toDouble())) {
            *supported = false;
            return QJsonValue();
        }
        return QJsonValue::fromVariant(value);
    case QVariant::String:
        return QJsonValue::fromVariant(value);
    default:
        *supported = false;
        return QJsonValue();
    }
}

// 后台执行（t13 观察）：在 GUI 线程用事件循环等待 Service job 真正收尾。
// 不得用 QWaitCondition/waitForIdle 同步阻塞 GUI——worker 可能正在通过
// BlockingQueuedConnection 等 GUI 线程执行 gui 亲和模块，同步等待会与它互等至超时。
bool waitForServiceIdleViaEvents(FlowExecutionService& service, int timeoutMs) {
    if (!service.isActive()) {
        return true;
    }
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    const QMetaObject::Connection finishedConn =
        QObject::connect(&service, &FlowExecutionService::jobFinished, &loop, [&loop]() { loop.quit(); });
    const QMetaObject::Connection failedConn =
        QObject::connect(&service, &FlowExecutionService::jobFailed, &loop, [&loop]() { loop.quit(); });
    timer.start(qMax(1, timeoutMs));
    // 连接建立后重新检查：收尾可能发生在“isActive() 检查”和“连接建立”之间。
    if (service.isActive()) {
        loop.exec();
    }
    QObject::disconnect(finishedConn);
    QObject::disconnect(failedConn);
    return !service.isActive();
}

QString validationError(const QString& toolName, const QJsonObject& params) {
    ToolDefinition def = ToolSchema::instance().findTool(toolName);
    if (def.name.isEmpty())
        return QString("Unknown tool: %1").arg(toolName);

    if (toolName == QLatin1String("save_viewport_snapshot_for_user")) {
        const QJsonValue viewportId = params.value(QStringLiteral("viewportId"));
        if (params.size() != 1 || !viewportId.isString() || viewportId.toString().trimmed().isEmpty())
            return QStringLiteral("Only a non-empty viewportId parameter is accepted");
    }
    if (toolName == QLatin1String("open_data_source_folder_for_user")) {
        const QJsonValue dataSourceId = params.value(QStringLiteral("dataSourceId"));
        if (params.size() != 1 || !dataSourceId.isString() || dataSourceId.toString().trimmed().isEmpty())
            return QStringLiteral("Only a non-empty dataSourceId parameter is accepted");
    }
    if (toolName == QLatin1String("open_user_knowledge_folder_for_user") && !params.isEmpty())
        return QStringLiteral("This knowledge folder action does not accept parameters");
    if (toolName == QLatin1String("open_global_variables_dialog") && !params.isEmpty())
        return QStringLiteral("This global variables action does not accept parameters");

    for (const ToolParam& param : def.params) {
        const QJsonValue value = params.value(param.name);
        if (param.name == QLatin1String("flowId") && !value.isUndefined() &&
            (!value.isString() || value.toString().trimmed().isEmpty()))
            return QStringLiteral("Invalid string parameter: flowId");
        if (toolName == QLatin1String("display_data_source_in_dedicated_viewport") &&
            param.name == QLatin1String("dataSourceId") && !value.isUndefined() &&
            (!value.isString() || value.toString().trimmed().isEmpty()))
            return QStringLiteral("Invalid string parameter: dataSourceId");
        if (param.required && value.isUndefined()) {
            return QString("Missing required parameter: %1").arg(param.name);
        }
        if (toolName == QLatin1String("set_module_position")) {
            if (param.name == QLatin1String("instanceId") &&
                (!value.isString() || value.toString().trimmed().isEmpty()))
                return QString("Invalid string parameter: %1").arg(param.name);
            if (param.name == QLatin1String("x") || param.name == QLatin1String("y")) {
                const double coordinate = value.toDouble(std::numeric_limits<double>::quiet_NaN());
                if (!value.isDouble() || !std::isfinite(coordinate) || std::floor(coordinate) != coordinate ||
                    coordinate < std::numeric_limits<int>::min() || coordinate > std::numeric_limits<int>::max())
                    return QString("Invalid integer parameter: %1").arg(param.name);
            }
        }
        if (param.required && value.isNull() && param.type != QLatin1String("json"))
            return QString("Invalid null parameter: %1").arg(param.name);
        if (param.required && param.type != QLatin1String("json") && value.isString() &&
            value.toString().trimmed().isEmpty() &&
            !(toolName == QLatin1String("set_module_note") && param.name == QLatin1String("note")))
            return QString("Missing required parameter: %1").arg(param.name);
        if (!param.enumValues.isEmpty() && !value.isUndefined() && !value.isNull() &&
            !param.enumValues.contains(value.toString())) {
            return QString("Invalid value for %1: %2").arg(param.name, value.toString());
        }
    }
    if (toolName == QLatin1String("set_camera_parameter")) {
        static const QSet<QString> allowed{QStringLiteral("deviceId"), QStringLiteral("cameraSessionGeneration"),
                                           QStringLiteral("serialNumber"), QStringLiteral("parameter"),
                                           QStringLiteral("value")};
        for (auto it = params.constBegin(); it != params.constEnd(); ++it)
            if (!allowed.contains(it.key()))
                return QStringLiteral("Unexpected parameter field: %1").arg(it.key());
        const QString deviceId = params.value(QStringLiteral("deviceId")).toString();
        const QString generation = params.value(QStringLiteral("cameraSessionGeneration")).toString();
        bool generationOk = false;
        const qulonglong generationValue = generation.toULongLong(&generationOk, 10);
        if (deviceId.isEmpty() || deviceId != deviceId.trimmed() ||
            !QRegularExpression(QStringLiteral("^(0|[1-9][0-9]*)$")).match(generation).hasMatch() || !generationOk ||
            QString::number(generationValue) != generation)
            return QStringLiteral("Invalid camera identity or binding generation");
        const QString parameter = params.value(QStringLiteral("parameter")).toString();
        const QJsonValue value = params.value(QStringLiteral("value"));
        if (parameter == QLatin1String("exposureTime") || parameter == QLatin1String("gain") ||
            parameter == QLatin1String("frameRate")) {
            if (!value.isDouble() || !std::isfinite(value.toDouble()))
                return QStringLiteral("Invalid finite number parameter value");
        } else if (parameter == QLatin1String("triggerMode")) {
            if (!value.isString() ||
                (value.toString() != QLatin1String("software") && value.toString() != QLatin1String("hardware") &&
                 value.toString() != QLatin1String("continuous")))
                return QStringLiteral("Invalid trigger mode parameter value");
        } else if (parameter == QLatin1String("roi")) {
            if (!value.isObject())
                return QStringLiteral("ROI value must be an object");
            const QJsonObject roi = value.toObject();
            if (roi.size() != 4 || !roi.contains(QStringLiteral("x")) || !roi.contains(QStringLiteral("y")) ||
                !roi.contains(QStringLiteral("width")) || !roi.contains(QStringLiteral("height")))
                return QStringLiteral("ROI must contain only x, y, width, and height");
            for (const QString& key :
                 {QStringLiteral("x"), QStringLiteral("y"), QStringLiteral("width"), QStringLiteral("height")}) {
                const QJsonValue coordinate = roi.value(key);
                const double number = coordinate.toDouble(std::numeric_limits<double>::quiet_NaN());
                if (!coordinate.isDouble() || !std::isfinite(number) || std::floor(number) != number ||
                    number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max())
                    return QStringLiteral("ROI coordinates must be finite integers");
            }
            if (roi.value(QStringLiteral("x")).toInt() < 0 || roi.value(QStringLiteral("y")).toInt() < 0 ||
                roi.value(QStringLiteral("width")).toInt() <= 0 || roi.value(QStringLiteral("height")).toInt() <= 0)
                return QStringLiteral("ROI origin must be nonnegative and size must be positive");
        } else {
            return QStringLiteral("Unsupported camera parameter");
        }
    }
    if (toolName == QLatin1String("discover_cameras")) {
        static const QSet<QString> allowed{QStringLiteral("registryGeneration"), QStringLiteral("pluginIds"),
                                           QStringLiteral("unsupportedPluginIds")};
        for (auto it = params.constBegin(); it != params.constEnd(); ++it)
            if (!allowed.contains(it.key()))
                return QStringLiteral("Unexpected parameter field: %1").arg(it.key());
        const QString generation = params.value(QStringLiteral("registryGeneration")).toString();
        bool generationOk = false;
        const qulonglong generationValue = generation.toULongLong(&generationOk, 10);
        if (!QRegularExpression(QStringLiteral("^(0|[1-9][0-9]*)$")).match(generation).hasMatch() || !generationOk ||
            QString::number(generationValue) != generation)
            return QStringLiteral("registryGeneration must be a canonical unsigned decimal string");
        for (const QString& key : {QStringLiteral("pluginIds"), QStringLiteral("unsupportedPluginIds")}) {
            const QJsonValue value = params.value(key);
            if (!value.isArray())
                return QStringLiteral("%1 must be an array of sorted unique strings").arg(key);
            QStringList ids;
            for (const QJsonValue& item : value.toArray()) {
                if (!item.isString() || item.toString().trimmed().isEmpty() ||
                    item.toString() != item.toString().trimmed())
                    return QStringLiteral("%1 must contain non-empty trimmed strings").arg(key);
                ids.append(item.toString());
            }
            QStringList sorted = ids;
            sorted.removeDuplicates();
            std::sort(sorted.begin(), sorted.end());
            if (sorted != ids)
                return QStringLiteral("%1 must be sorted and unique").arg(key);
        }
    }
    if (toolName == QLatin1String("get_camera_discovery_operation")) {
        static const QSet<QString> allowed{QStringLiteral("requestId")};
        for (auto it = params.constBegin(); it != params.constEnd(); ++it)
            if (!allowed.contains(it.key()))
                return QStringLiteral("Unexpected parameter field: %1").arg(it.key());
        const QString requestId = params.value(QStringLiteral("requestId")).toString();
        bool requestIdOk = false;
        const qulonglong parsed = requestId.toULongLong(&requestIdOk, 10);
        if (!QRegularExpression(QStringLiteral("^[1-9][0-9]*$")).match(requestId).hasMatch() || !requestIdOk ||
            QString::number(parsed) != requestId)
            return QStringLiteral("requestId must be a canonical nonzero unsigned decimal string");
    }
    return QString();
}

// 阶段1 §1 统一失败返回(makeToolError,避开 toolError 信号名)：error(人类可读) + errorCode(稳定枚举) +
// retryable(能否原样重试)， details 可选。保留既有 error
// 字段,新增字段一律增量（docs/baseline/agent-phase-1-acceptance.md §1.1）
QJsonObject makeToolError(const QString& message, const QString& errorCode, bool retryable,
                          const QJsonObject& details) {
    QJsonObject obj{{"error", message}, {"errorCode", errorCode}, {"retryable", retryable}};
    if (!details.isEmpty())
        obj.insert(QStringLiteral("details"), details);
    return obj;
}

QJsonObject makeSamUncertainToolResult(const SamPredictOutcome& outcome) {
    return QJsonObject{{"status", QStringLiteral("uncertain")},
                       {"sideEffectStatus", QStringLiteral("uncertain")},
                       {"retryable", false},
                       {"errorCode", QStringLiteral("SIDE_EFFECT_UNCERTAIN")},
                       {"error", outcome.error},
                       {"uncertainStage", outcome.uncertainStage}};
}

// validationError 文案 → 稳定错误码
QString validationErrorCode(const QString& message) {
    if (message.startsWith(QLatin1String("Unknown tool")))
        return QStringLiteral("UNKNOWN_TOOL");
    if (message.startsWith(QLatin1String("Missing required parameter")))
        return QStringLiteral("MISSING_PARAM");
    return QStringLiteral("INVALID_PARAM");
}

QJsonObject makeToolValidationError(const QString& toolName, const QString& message) {
    if (toolName == QLatin1String("disconnect_camera"))
        return makeToolError(message, validationErrorCode(message), true,
                             QJsonObject{{"hardwareDisconnectConfirmed", false}});
    return makeToolError(message, validationErrorCode(message), true);
}

QJsonObject makeSkippedToolError(const QString& toolName, const QString& message, const QString& failedCallId) {
    QJsonObject details{{"failedCallId", failedCallId}};
    if (toolName == QLatin1String("disconnect_camera"))
        details.insert(QStringLiteral("hardwareDisconnectConfirmed"), false);
    return makeToolError(message, QStringLiteral("SKIPPED_DUE_TO_PREVIOUS_ERROR"), false, details);
}

// 显式幂等 no_op（阶段1 §1：非法状态但无害,不得谎称完成动作）
QJsonObject toolNoOp(const QString& reason) {
    return QJsonObject{{"status", QStringLiteral("no_op")}, {"reason", reason}};
}

const PortSpec* findPort(const QList<PortSpec>& ports, const QString& id) {
    for (const PortSpec& port : ports) {
        if (port.id == id)
            return &port;
    }
    return nullptr;
}

bool portTypesCompatible(const PortSpec& output, const PortSpec& input) {
    return output.control == input.control && dataTypesCompatible(output.type, input.type);
}

QJsonArray portSpecsToJson(const QList<PortSpec>& ports) {
    QJsonArray values;
    for (const PortSpec& port : ports)
        values.append(QJsonObject{{"id", port.id},
                                  {"displayName", port.displayName},
                                  {"type", dataTypeName(port.type)},
                                  {"required", port.required},
                                  {"multiple", port.multiple},
                                  {"control", port.control},
                                  // 端口主次角色同步给 Agent，使自动连线遵循与 UI 一致的主/次语义。
                                  {"role", port.role == PortRole::Secondary ? "secondary" : "primary"},
                                  {"joinPolicy", port.joinPolicy == ControlJoinPolicy::All ? "all" : "any"}});
    return values;
}

QByteArray projectFingerprint(const Project* project) {
    return project ? project->executionFingerprint() : QByteArray();
}

bool isAgentVariableType(VarDataType type) {
    return type == VarDataType::Int || type == VarDataType::Double || type == VarDataType::String ||
           type == VarDataType::Bool || type == VarDataType::IntArray || type == VarDataType::DoubleArray ||
           type == VarDataType::StringArray || type == VarDataType::BoolArray;
}

QJsonValue variableValueToJson(const QVariant& value) {
    if (value.userType() == QMetaType::QVariantList) {
        QJsonArray array;
        for (const QVariant& item : value.toList())
            array.append(QJsonValue::fromVariant(item));
        return array;
    }
    return QJsonValue::fromVariant(value);
}

bool jsonValueToVariableValue(VarDataType type, const QJsonValue& json, QVariant& value, QString& errorCode) {
    auto numberAsInt = [](const QJsonValue& item, int& result) {
        if (!item.isDouble())
            return false;
        const double number = item.toDouble();
        if (!std::isfinite(number) || std::floor(number) != number || number < std::numeric_limits<int>::min() ||
            number > std::numeric_limits<int>::max())
            return false;
        result = static_cast<int>(number);
        return true;
    };
    switch (type) {
    case VarDataType::Int: {
        int result = 0;
        if (!numberAsInt(json, result))
            break;
        value = result;
        return true;
    }
    case VarDataType::Double:
        if (json.isDouble() && std::isfinite(json.toDouble())) {
            value = json.toDouble();
            return true;
        }
        break;
    case VarDataType::String:
        if (json.isString()) {
            value = json.toString();
            return true;
        }
        break;
    case VarDataType::Bool:
        if (json.isBool()) {
            value = json.toBool();
            return true;
        }
        break;
    case VarDataType::IntArray:
    case VarDataType::DoubleArray:
    case VarDataType::StringArray:
    case VarDataType::BoolArray: {
        if (!json.isArray())
            break;
        QVariantList result;
        const QJsonArray array = json.toArray();
        result.reserve(array.size());
        for (const QJsonValue& item : array) {
            if (type == VarDataType::IntArray) {
                int number = 0;
                if (!numberAsInt(item, number)) {
                    errorCode = QStringLiteral("VARIABLE_TYPE_MISMATCH");
                    return false;
                }
                result.append(number);
            } else if (type == VarDataType::DoubleArray) {
                if (!item.isDouble() || !std::isfinite(item.toDouble())) {
                    errorCode = QStringLiteral("VARIABLE_TYPE_MISMATCH");
                    return false;
                }
                result.append(item.toDouble());
            } else if (type == VarDataType::StringArray) {
                if (!item.isString()) {
                    errorCode = QStringLiteral("VARIABLE_TYPE_MISMATCH");
                    return false;
                }
                result.append(item.toString());
            } else {
                if (!item.isBool()) {
                    errorCode = QStringLiteral("VARIABLE_TYPE_MISMATCH");
                    return false;
                }
                result.append(item.toBool());
            }
        }
        value = result;
        return true;
    }
    default:
        errorCode = QStringLiteral("UNSUPPORTED_TYPE");
        return false;
    }
    errorCode = QStringLiteral("VARIABLE_TYPE_MISMATCH");
    return false;
}

QJsonObject variableDto(const GlobalVariableSnapshot& snapshot, bool includeValue) {
    QJsonObject dto{{QStringLiteral("name"), snapshot.name},
                    {QStringLiteral("type"), VarModel::dataTypeToString(snapshot.type)},
                    {QStringLiteral("editable"), isAgentVariableType(snapshot.type)}};
    if (includeValue && isAgentVariableType(snapshot.type))
        dto.insert(QStringLiteral("value"), variableValueToJson(snapshot.value));
    return dto;
}

QJsonObject errorObject(const QString& error, const QString& code) {
    QJsonObject result{{"error", error}};
    if (!code.isEmpty())
        result.insert(QStringLiteral("code"), code);
    return result;
}

/// tune_node_and_verify 的参数级失败（success:false + code:invalid_parameter）
QJsonObject invalidParameter(const QString& error, const QString& parameter) {
    QJsonObject result{{"success", false}, {"error", error}, {"code", QStringLiteral("invalid_parameter")}};
    if (!parameter.isEmpty())
        result.insert(QStringLiteral("parameter"), parameter);
    return result;
}

QString scalarToString(const QJsonValue& value) {
    if (value.isString())
        return value.toString();
    if (value.isBool())
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.isDouble()) {
        const double d = value.toDouble();
        if (d == static_cast<double>(qRound64(d)) && qAbs(d) < 1.0e15)
            return QString::number(qRound64(d));
        return QString::number(d);
    }
    if (value.isNull() || value.isUndefined())
        return QString();
    return QString::fromUtf8(QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact));
}

/// 运行期语义的完整参数：插件默认值 + 工程参数覆盖
QJsonObject mergedParams(IModule* mod, const ModuleInstance& inst) {
    QJsonObject merged = mod->defaultParams();
    for (auto it = inst.params.constBegin(); it != inst.params.constEnd(); ++it)
        merged.insert(it.key(), it.value());
    return merged;
}

/**
 * @brief set_param / tune_node_and_verify 共用的参数值归一化
 *
 * 键必须存在于插件默认参数或 ui.parameters；字符串按目标类型（既有值或默认值类型）
 * 转换；类型/范围校验由调用方对完整 merged 参数调用 validateParams 完成。
 */
ParamNormalizeResult normalizeParamValue(IModule* mod, const ModuleInstance& inst, const QString& key,
                                         const QJsonValue& raw) {
    ParamNormalizeResult result;
    const QJsonObject defaults = mod->defaultParams();
    const QJsonObject uiParams =
        PluginManager::instance().pluginInfo(inst.moduleId).ui.value(QStringLiteral("parameters")).toObject();
    if (!defaults.contains(key) && !uiParams.contains(key)) {
        result.error = QString("Unknown parameter '%1' for module %2").arg(key, inst.moduleId);
        return result;
    }
    QJsonValue newVal = raw;
    if (newVal.isString()) {
        const QString s = newVal.toString().trimmed();
        const QJsonValue ref = inst.params.contains(key) ? inst.params.value(key) : defaults.value(key);
        if (ref.isDouble()) {
            bool ok = false;
            const double d = s.toDouble(&ok);
            if (!ok) {
                result.error = QString("Value '%1' is not a number for key %2").arg(s, key);
                return result;
            }
            newVal = d;
        } else if (ref.isBool()) {
            if (s.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0) {
                newVal = true;
            } else if (s.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0) {
                newVal = false;
            } else {
                result.error = QString("Value '%1' is not a boolean for key %2").arg(s, key);
                return result;
            }
        }
    }
    result.ok = true;
    result.value = newVal;
    return result;
}

bool resolveProjectModule(const Project* project, const QString& nodeName, ModuleInstance* out) {
    if (!project || nodeName.trimmed().isEmpty())
        return false;
    for (const ModuleInstance& inst : project->modules()) {
        if (inst.name == nodeName) {
            *out = inst;
            return true;
        }
    }
    for (const ModuleInstance& inst : project->modules()) {
        if (inst.id == nodeName) {
            *out = inst;
            return true;
        }
    }
    return false;
}

/// 解析节点（名称优先、其次实例 id），并要求引擎已加载该模块
bool resolveNodeRef(const Project* project, const QString& nodeName, NodeRef* ref) {
    ModuleInstance inst;
    if (!resolveProjectModule(project, nodeName, &inst))
        return false;
    RunEngine& engine = RunEngine::instance();
    QString runtimeName;
    if (engine.getModule(inst.name))
        runtimeName = inst.name;
    else if (engine.getModule(inst.id))
        runtimeName = inst.id;
    else
        return false;
    ref->runtimeName = runtimeName;
    ref->instanceId = inst.id;
    ref->nodeName = inst.name;
    ref->moduleId = inst.moduleId;
    return true;
}

bool serializePortValue(const QVariant& value, QJsonValue* out) {
    const int typeId = value.userType();
    if (typeId == qMetaTypeId<ImageData>()) {
        const ImageData image = value.value<ImageData>();
        *out = QJsonObject{{QStringLiteral("type"), QStringLiteral("image")},
                           {QStringLiteral("width"), image.width()},
                           {QStringLiteral("height"), image.height()},
                           {QStringLiteral("present"), image.isValid()}};
        return true;
    }
    switch (typeId) {
    case QMetaType::Bool:
        *out = value.toBool();
        return true;
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
        *out = static_cast<double>(value.toLongLong());
        return true;
    case QMetaType::Double:
    case QMetaType::Float:
        *out = value.toDouble();
        return true;
    case QMetaType::QString: {
        const QString s = value.toString();
        if (s.size() <= 512) {
            *out = s;
        } else {
            *out = QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                               {QStringLiteral("value"), s.left(512)},
                               {QStringLiteral("truncated"), true}};
        }
        return true;
    }
    case QMetaType::QVariantList: {
        const QVariantList list = value.toList();
        QJsonObject obj{{QStringLiteral("type"), QStringLiteral("list")}, {QStringLiteral("count"), list.size()}};
        if (!list.isEmpty()) {
            QJsonValue first;
            if (serializePortValue(list.first(), &first))
                obj.insert(QStringLiteral("first"), first);
        }
        *out = obj;
        return true;
    }
    default:
        return false;
    }
}

PortOutputsPayload serializePortOutputs(const PortValueMap& ports) {
    PortOutputsPayload payload;
    for (auto it = ports.constBegin(); it != ports.constEnd(); ++it) {
        QJsonValue serialized;
        if (serializePortValue(it.value(), &serialized))
            payload.outputs.insert(it.key(), serialized);
        else
            payload.unsupported.append(it.key());
    }
    payload.unsupported.sort();
    return payload;
}

QString logLevelName(LogLevel level) {
    switch (level) {
    case LogLevel::Debug:
        return QStringLiteral("debug");
    case LogLevel::Info:
        return QStringLiteral("info");
    case LogLevel::Warning:
        return QStringLiteral("warning");
    case LogLevel::Error:
        return QStringLiteral("error");
    case LogLevel::Success:
        return QStringLiteral("success");
    }
    return QStringLiteral("info");
}

QList<PortSpec> resolveModuleOutputPorts(const ModuleInstance& instance, const PluginInfo& fallbackInfo) {
    std::unique_ptr<IModule> module(PluginManager::instance().createModule(instance.moduleId));
    if (!module)
        return fallbackInfo.outputPorts;
    if (!instance.params.isEmpty())
        module->setParams(instance.params);
    return module->outputPorts();
}

} // namespace DeepLux::AgentActorDetail

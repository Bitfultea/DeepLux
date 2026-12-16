#include "RunSnapshot.h"

#include "../display/DisplayData.h"
#include "../geometry/MeasurementData.h"

#include <QImage>
#include <QJsonValue>
#include <QPixmap>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace DeepLux {

namespace {

bool isSkippedMeasurementKey(const QString& key) {
    return key == QLatin1String("image") || key == QLatin1String("qimage") || key == QLatin1String("pixmap") ||
           key == QLatin1String("display_data") || key == QLatin1String("point_cloud") ||
           key == QLatin1String("pointCloud") || key == QLatin1String("crop_images") || key == QLatin1String("plane") ||
           key == QLatin1String("plane_bounds") || key == QLatin1String("regions") ||
           key == QLatin1String("region_id") || key == QLatin1String("region_label") ||
           key == QLatin1String("auto_map_results") || key.startsWith(QLatin1String("region:"));
}

bool isScalarMeasurementValue(const QVariant& value) {
    if (!value.isValid() || value.isNull()) {
        return false;
    }
    const int typeId = value.userType();
    if (typeId == QMetaType::QImage || typeId == QMetaType::QPixmap || typeId == qMetaTypeId<PointCloudData>() ||
        typeId == qMetaTypeId<DisplayData>()) {
        return false;
    }
    if (typeId == QMetaType::QVariantList || typeId == QMetaType::QVariantMap || typeId == QMetaType::QVariantHash ||
        typeId == QMetaType::QStringList || typeId == QMetaType::QByteArray) {
        return false;
    }
    if (typeId == QMetaType::Double || typeId == QMetaType::Float) {
        return std::isfinite(value.toDouble());
    }
    return typeId == QMetaType::Bool || typeId == QMetaType::Int || typeId == QMetaType::UInt ||
           typeId == QMetaType::LongLong || typeId == QMetaType::ULongLong || typeId == QMetaType::QString;
}

bool isScalarOutputPortType(DataType type) {
    return type == DataType::Number || type == DataType::Integer || type == DataType::Boolean ||
           type == DataType::String;
}

std::optional<bool> resolveModulePass(const QVariantMap& data, bool* fromDefectFlag) {
    if (fromDefectFlag) {
        *fromDefectFlag = false;
    }
    for (const QLatin1String key : {QLatin1String("pass"), QLatin1String("is_pass"), QLatin1String("ok")}) {
        const QVariant val = data.value(key);
        if (val.isValid() && val.userType() == QMetaType::Bool) {
            return val.toBool();
        }
    }
    const QVariant defectsVal = data.value(QStringLiteral("has_defects"));
    if (defectsVal.isValid() && defectsVal.userType() == QMetaType::Bool) {
        if (fromDefectFlag) {
            *fromDefectFlag = true;
        }
        return !defectsVal.toBool();
    }
    return std::nullopt;
}

bool isJudgementTargetKey(const QString& key, bool hasExplicitPassKey) {
    if (key == QLatin1String("pass") || key == QLatin1String("is_pass") || key == QLatin1String("ok") ||
        key == QLatin1String("has_defects")) {
        return true;
    }
    if (hasExplicitPassKey && (key == QLatin1String("planar_degree") || key == QLatin1String("flatness") ||
                               key == QLatin1String("defect_count"))) {
        return true;
    }
    return false;
}

QString defaultLabelForKey(const QString& key, const QList<PortSpec>& outputPorts) {
    for (const PortSpec& port : outputPorts) {
        if (port.id == key && !port.displayName.isEmpty()) {
            return port.displayName;
        }
    }
    static const QHash<QString, QString> kFallbackLabels = {
        {QStringLiteral("flatness"), QStringLiteral("平面度")},
        {QStringLiteral("planar_degree"), QStringLiteral("平面度 (PV)")},
        {QStringLiteral("pass"), QStringLiteral("合格判定")},
        {QStringLiteral("distance"), QStringLiteral("距离")},
        {QStringLiteral("gap"), QStringLiteral("段差/间隙")},
        {QStringLiteral("angle"), QStringLiteral("角度")},
        {QStringLiteral("radius"), QStringLiteral("半径")},
        {QStringLiteral("rms"), QStringLiteral("RMS")},
        {QStringLiteral("rms_dev"), QStringLiteral("RMS 偏差")},
        {QStringLiteral("max_deviation"), QStringLiteral("最大偏差")},
        {QStringLiteral("min_deviation"), QStringLiteral("最小偏差")},
        {QStringLiteral("max_positive_dev"), QStringLiteral("最大正偏差")},
        {QStringLiteral("max_negative_dev"), QStringLiteral("最大负偏差")},
        {QStringLiteral("defect_count"), QStringLiteral("缺陷数量")},
        {QStringLiteral("has_defects"), QStringLiteral("是否存在缺陷")},
        {QStringLiteral("crop_count"), QStringLiteral("有效裁剪数")},
    };
    return kFallbackLabels.value(key, key);
}

void copyIfPresent(const QVariantMap& src, QVariantMap& dst, const QString& key) {
    if (src.contains(key)) {
        dst.insert(key, src.value(key));
    }
}

void appendPlanePatchSceneItem(const RunSnapshotBuilder::ModuleSnapshotInput& mod, const QString& flowId,
                               const QString& frameId, QList<SceneItem>& sceneItems) {
    const QVariant planeVar = mod.data.value(QString::fromLatin1(MeasurementKeys::Plane));
    if (!MeasurementData::parsePlane3D(planeVar, nullptr)) {
        return;
    }

    QVariantMap payload;
    payload.insert(QString::fromLatin1(MeasurementKeys::Plane), planeVar);
    if (!mod.displayName.isEmpty()) {
        payload.insert(QStringLiteral("display_name"), mod.displayName);
    }
    copyIfPresent(mod.data, payload, QStringLiteral("region_id"));
    copyIfPresent(mod.data, payload, QStringLiteral("region_label"));

    static const char* const kPlaneDiagnosticKeys[] = {
        "plane_bounds",  "plane_nx",          "plane_ny",         "plane_nz",
        "plane_d",       "flatness",          "planar_degree",    "max_deviation",
        "min_deviation", "max_positive_dev",  "max_negative_dev", "rms",
        "rms_dev",       "valid_pixel_count", "point_count",      "pass",
    };
    for (const char* key : kPlaneDiagnosticKeys) {
        copyIfPresent(mod.data, payload, QString::fromLatin1(key));
    }

    SceneItem item;
    const QString regionId = mod.data.value(QStringLiteral("region_id")).toString();
    item.itemId = regionId.isEmpty() ? QStringLiteral("%1:plane_patch").arg(mod.instanceId)
                                     : QStringLiteral("%1::%2:plane_patch").arg(mod.instanceId, regionId);
    item.flowId = flowId;
    item.moduleId = mod.instanceId;
    item.regionId = regionId;
    item.frameId = frameId;
    item.layer = SceneLayer::GeometryFit;
    item.kind = SceneItemKind::PlanePatch3D;
    item.payload = std::move(payload);
    sceneItems.append(std::move(item));
}

void appendCropRegionSceneItems(const RunSnapshotBuilder::ModuleSnapshotInput& mod, const QString& flowId,
                                const QString& frameId, QList<SceneItem>& sceneItems) {
    const QVariant cropVar = mod.data.value(QStringLiteral("crop_images"));
    if (cropVar.userType() != QMetaType::QVariantList) {
        return;
    }
    const QVariantList list = cropVar.toList();
    for (int i = 0; i < list.size(); ++i) {
        const QVariantMap row = list.at(i).toMap();
        if (row.contains(QStringLiteral("valid")) && !row.value(QStringLiteral("valid")).toBool()) {
            continue;
        }
        SceneItem item;
        item.itemId = QStringLiteral("%1:crop:%2").arg(mod.instanceId).arg(i);
        item.flowId = flowId;
        item.moduleId = mod.instanceId;
        item.regionId = row.value(QStringLiteral("region_id"), QStringLiteral("rect_%1").arg(i)).toString();
        item.frameId = frameId;
        item.layer = SceneLayer::RegionOverlay;
        item.kind = SceneItemKind::RoiPolygon2D;
        item.payload = row;
        item.payload.remove(QStringLiteral("image"));
        item.payload.remove(QStringLiteral("cropped_image"));
        sceneItems.append(std::move(item));
    }
}

void appendModuleMeasurements(const RunSnapshotBuilder::ModuleSnapshotInput& mod, const QString& flowId,
                              QList<MeasurementItem>& measurements, bool& hasJudgement, bool& overallPass) {
    if (mod.data.isEmpty()) {
        return;
    }

    bool fromDefectFlag = false;
    const std::optional<bool> modulePass = resolveModulePass(mod.data, &fromDefectFlag);
    const bool hasExplicitPassKey = modulePass.has_value() && !fromDefectFlag;

    QStringList orderedKeys;
    QSet<QString> seenKeys;

    // 1. 优先按 ui.results 中 order 升序收集标量结果
    QList<QPair<int, QString>> uiOrdered;
    for (auto it = mod.uiResultsMeta.constBegin(); it != mod.uiResultsMeta.constEnd(); ++it) {
        const QString key = it.key();
        if (isSkippedMeasurementKey(key) || !mod.data.contains(key)) {
            continue;
        }
        if (!isScalarMeasurementValue(mod.data.value(key))) {
            continue;
        }
        const int order = it.value().toObject().value(QStringLiteral("order")).toInt(1000);
        uiOrdered.append({order, key});
    }
    std::stable_sort(uiOrdered.begin(), uiOrdered.end(), [](const auto& lhs, const auto& rhs) {
        if (lhs.first != rhs.first) {
            return lhs.first < rhs.first;
        }
        return lhs.second < rhs.second;
    });
    for (const auto& entry : uiOrdered) {
        orderedKeys.append(entry.second);
        seenKeys.insert(entry.second);
    }

    // 2. 回退遍历输出端口声明（覆盖未写进 ui.results 的标量端口）
    for (const PortSpec& port : mod.outputPorts) {
        if (seenKeys.contains(port.id) || isSkippedMeasurementKey(port.id) || !isScalarOutputPortType(port.type)) {
            continue;
        }
        if (!mod.data.contains(port.id) || !isScalarMeasurementValue(mod.data.value(port.id))) {
            continue;
        }
        orderedKeys.append(port.id);
        seenKeys.insert(port.id);
    }

    // 3. 若元数据与端口均未提供，对已知测量标量键白名单兜底（兼容轻量测试输入）
    if (orderedKeys.isEmpty() && mod.uiResultsMeta.isEmpty() && mod.outputPorts.isEmpty()) {
        static const QStringList kWhitelistKeys = {
            QStringLiteral("planar_degree"),    QStringLiteral("flatness"),      QStringLiteral("pass"),
            QStringLiteral("distance"),         QStringLiteral("gap"),           QStringLiteral("angle"),
            QStringLiteral("radius"),           QStringLiteral("rms"),           QStringLiteral("rms_dev"),
            QStringLiteral("max_deviation"),    QStringLiteral("min_deviation"), QStringLiteral("max_positive_dev"),
            QStringLiteral("max_negative_dev"), QStringLiteral("defect_count"),  QStringLiteral("has_defects"),
            QStringLiteral("crop_count"),
        };
        for (const QString& key : kWhitelistKeys) {
            if (!seenKeys.contains(key) && mod.data.contains(key) && isScalarMeasurementValue(mod.data.value(key))) {
                orderedKeys.append(key);
                seenKeys.insert(key);
            }
        }
    }

    const QString moduleDisplay = mod.displayName.isEmpty() ? mod.instanceId : mod.displayName;
    const QString regionId = mod.data.value(QStringLiteral("region_id")).toString();
    const QString regionLabel = mod.data.value(QStringLiteral("region_label")).toString();
    for (const QString& key : orderedKeys) {
        const QJsonObject meta = mod.uiResultsMeta.value(key).toObject();
        MeasurementItem item;
        item.id = regionId.isEmpty() ? QStringLiteral("%1::%2").arg(mod.instanceId, key)
                                     : QStringLiteral("%1::%2::%3").arg(mod.instanceId, regionId, key);
        item.flowId = flowId;
        item.moduleId = mod.instanceId;
        item.moduleName = moduleDisplay;
        item.regionId = regionId;
        item.regionLabel = regionLabel;
        item.label = meta.value(QStringLiteral("label")).toString();
        if (item.label.isEmpty()) {
            item.label = defaultLabelForKey(key, mod.outputPorts);
        }
        item.value = mod.data.value(key);
        item.unit = meta.value(QStringLiteral("unit")).toString();

        if (modulePass.has_value() && isJudgementTargetKey(key, hasExplicitPassKey)) {
            item.pass = modulePass;
            hasJudgement = true;
            if (!(*modulePass)) {
                overallPass = false;
            }
        }
        measurements.append(std::move(item));
    }
}

} // namespace

CoordinateFrame CoordinateFrame::identity(const QString& frameId, const QString& parentFrameId, const QString& unit) {
    CoordinateFrame frame;
    frame.frameId = frameId;
    frame.parentFrameId = parentFrameId;
    frame.kind = TransformKind::Identity;
    frame.unit = unit;
    return frame;
}

CoordinateFrame CoordinateFrame::fromImageProvenance(const QString& frameId, const QString& parentFrameId,
                                                     const ImageCoordinateProvenance& provenance,
                                                     const QSize& localSize) {
    CoordinateFrame frame = identity(frameId, parentFrameId, QStringLiteral("px"));
    if (!provenance.isValid()) {
        return frame;
    }

    const ImageCoordinateProvenance::Matrix3 m = provenance.localToSourceMatrix();
    frame.kind = TransformKind::Affine2D;
    frame.matrix = {{
        m[0],
        m[1],
        m[2],
        0.0,
        m[3],
        m[4],
        m[5],
        0.0,
        m[6],
        m[7],
        m[8],
        0.0,
        0.0,
        0.0,
        0.0,
        1.0,
    }};
    frame.localBounds.valid = localSize.isValid();
    if (localSize.isValid()) {
        frame.localBounds.rect2D = QRectF(0.0, 0.0, localSize.width(), localSize.height());
    }
    return frame;
}

bool RunSnapshot::isEmpty() const {
    return frameTree.isEmpty() && sceneItems.isEmpty() && measurements.isEmpty();
}

QList<MeasurementItem> RunSnapshot::measurementsForModule(const QString& moduleId) const {
    QList<MeasurementItem> out;
    for (const MeasurementItem& item : measurements) {
        if (item.moduleId == moduleId) {
            out.append(item);
        }
    }
    return out;
}

QList<SceneItem> RunSnapshot::sceneItemsOfKind(SceneItemKind kind) const {
    QList<SceneItem> out;
    for (const SceneItem& item : sceneItems) {
        if (item.kind == kind) {
            out.append(item);
        }
    }
    return out;
}

QList<SceneItem> RunSnapshot::sceneItemsForModule(const QString& moduleId) const {
    QList<SceneItem> out;
    for (const SceneItem& item : sceneItems) {
        if (item.moduleId == moduleId) {
            out.append(item);
        }
    }
    return out;
}

RunSnapshot RunSnapshotBuilder::build(const QString& flowId, quint64 jobId, const QString& runId,
                                      const QList<ModuleSnapshotInput>& modules) {
    RunSnapshot snapshot;
    snapshot.flowId = flowId.isEmpty() ? QStringLiteral("main") : flowId;
    snapshot.jobId = jobId;
    snapshot.runId = runId;
    snapshot.timestamp = QDateTime::currentDateTime();

    const QString rootFrameId = QStringLiteral("root");
    snapshot.frameTree.insert(rootFrameId, CoordinateFrame::identity(rootFrameId, QString(), QStringLiteral("px")));

    for (const ModuleSnapshotInput& mod : modules) {
        if (mod.instanceId.isEmpty()) {
            continue;
        }
        QString frameId = rootFrameId;
        if (mod.provenance.isValid()) {
            frameId = QStringLiteral("module:%1").arg(mod.instanceId);
            snapshot.frameTree.insert(
                frameId, CoordinateFrame::fromImageProvenance(frameId, rootFrameId, mod.provenance, mod.localSize));
        }
        appendCropRegionSceneItems(mod, snapshot.flowId, frameId, snapshot.sceneItems);
        const QVariant autoMapVar = mod.data.value(QStringLiteral("auto_map_results"));
        if (autoMapVar.userType() == QMetaType::QVariantList && !autoMapVar.toList().isEmpty()) {
            const QVariantList entries = autoMapVar.toList();
            for (int i = 0; i < entries.size(); ++i) {
                ModuleSnapshotInput subMod = mod;
                subMod.data = entries.at(i).toMap();
                if (subMod.data.value(QStringLiteral("region_id")).toString().isEmpty()) {
                    subMod.data.insert(QStringLiteral("region_id"), QStringLiteral("rect_%1").arg(i));
                }
                appendPlanePatchSceneItem(subMod, snapshot.flowId, frameId, snapshot.sceneItems);
                appendModuleMeasurements(subMod, snapshot.flowId, snapshot.measurements, snapshot.hasJudgement,
                                         snapshot.overallPass);
            }
        } else {
            appendPlanePatchSceneItem(mod, snapshot.flowId, frameId, snapshot.sceneItems);
            appendModuleMeasurements(mod, snapshot.flowId, snapshot.measurements, snapshot.hasJudgement,
                                     snapshot.overallPass);
        }
    }

    return snapshot;
}

} // namespace DeepLux

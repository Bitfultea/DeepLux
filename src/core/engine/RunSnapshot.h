#pragma once

#include "../deeplux/DataContract.h"
#include "../model/ImageData.h"
#include "../platform/Platform.h"

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QMetaType>
#include <QRectF>
#include <QString>
#include <QVariant>
#include <QVariantMap>
#include <array>
#include <optional>

namespace DeepLux {

/**
 * @brief 空间坐标系变换类型
 */
enum class TransformKind {
    Identity,
    Affine2D, // 3x3 2D 像素/平面仿射矩阵（兼容并取代现有 ImageCoordinateProvenance）
    Rigid3D   // 4x4 SE(3) 3D 刚体变换（旋转 + 平移）
};

/**
 * @brief 空间载荷在自身局部坐标系下的有效范围
 */
struct DEEPLUX_API SpatialBounds {
    bool valid = false;
    QRectF rect2D;
    double minXYZ[3] = {0.0, 0.0, 0.0};
    double maxXYZ[3] = {0.0, 0.0, 0.0};
};

/**
 * @brief 坐标系树节点（local -> parent）
 */
struct DEEPLUX_API CoordinateFrame {
    QString frameId;
    QString parentFrameId;
    TransformKind kind = TransformKind::Identity;
    std::array<double, 16> matrix{{
        1.0,
        0.0,
        0.0,
        0.0,
        0.0,
        1.0,
        0.0,
        0.0,
        0.0,
        0.0,
        1.0,
        0.0,
        0.0,
        0.0,
        0.0,
        1.0,
    }};
    SpatialBounds localBounds;
    QString unit = QStringLiteral("px");

    /// 构造单位坐标系节点
    static CoordinateFrame identity(const QString& frameId, const QString& parentFrameId = QString(),
                                    const QString& unit = QStringLiteral("px"));

    /// 从现有 2D ImageCoordinateProvenance 桥接构造局部坐标系节点
    static CoordinateFrame fromImageProvenance(const QString& frameId, const QString& parentFrameId,
                                               const ImageCoordinateProvenance& provenance,
                                               const QSize& localSize = QSize());
};

/**
 * @brief 视口场景图元分层
 */
enum class SceneLayer {
    BaseMedia,     // 原始 2D 底图 / 原始底云
    RegionOverlay, // ROI 边框、分割掩膜轮廓
    GeometryFit,   // 拟合直线、拟合圆、有界局部拟合平面
    DeviationMap,  // 偏差热力图点云
    Callout        // 视口内标注与角标
};

inline uint qHash(SceneLayer key, uint seed = 0) noexcept {
    return ::qHash(static_cast<int>(key), seed);
}

/**
 * @brief 自描述类型化场景图元种类
 */
enum class SceneItemKind {
    ImageLayer,
    PointCloudLayer,
    RoiPolygon2D,
    Line2D,
    Circle2D,
    PlanePatch3D,
    HeatmapCloud3D,
    TextCallout
};

/**
 * @brief 运行产出的类型化渲染图元（脱离插件 ID 硬编码）
 */
struct DEEPLUX_API SceneItem {
    QString itemId;
    QString flowId;
    QString moduleId;
    QString regionId;
    QString frameId = QStringLiteral("root");
    SceneLayer layer = SceneLayer::GeometryFit;
    SceneItemKind kind = SceneItemKind::ImageLayer;
    QVariantMap payload;
    bool defaultVisible = true;
};

/**
 * @brief 结构化测量结果条目（检查器、全局结果表、导出共享单一事实源）
 */
struct DEEPLUX_API MeasurementItem {
    QString id;
    QString flowId;
    QString moduleId;
    QString moduleName;
    QString regionId;
    QString regionLabel;
    QString label;
    QVariant value;
    QString unit;
    std::optional<double> nominal;
    std::optional<double> tolMin;
    std::optional<double> tolMax;
    std::optional<bool> pass;

    bool isFailure() const {
        return pass.has_value() && !(*pass);
    }
};

/**
 * @brief 不可变运行快照：单次执行帧树、场景图元与测量结果集合
 */
struct DEEPLUX_API RunSnapshot {
    QString flowId = QStringLiteral("main");
    quint64 jobId = 0;
    QString runId;
    QDateTime timestamp;
    QMap<QString, CoordinateFrame> frameTree;
    QList<SceneItem> sceneItems;
    QList<MeasurementItem> measurements;
    bool overallPass = true;
    bool hasJudgement = false;

    bool isEmpty() const;
    QList<MeasurementItem> measurementsForModule(const QString& moduleId) const;
    QList<SceneItem> sceneItemsOfKind(SceneItemKind kind) const;
    QList<SceneItem> sceneItemsForModule(const QString& moduleId) const;
};

/**
 * @brief 默认快照桥接构造器：将现有 ABI v2 模块输出转换为统一 RunSnapshot
 */
struct DEEPLUX_API RunSnapshotBuilder {
    struct ModuleSnapshotInput {
        QString instanceId;
        QString displayName;
        QString pluginId;
        QJsonObject uiResultsMeta;
        QList<PortSpec> outputPorts;
        QVariantMap data;
        ImageCoordinateProvenance provenance;
        QSize localSize;
    };

    static RunSnapshot build(const QString& flowId, quint64 jobId, const QString& runId,
                             const QList<ModuleSnapshotInput>& modules);
};

} // namespace DeepLux

Q_DECLARE_METATYPE(DeepLux::CoordinateFrame)
Q_DECLARE_METATYPE(DeepLux::SceneItem)
Q_DECLARE_METATYPE(DeepLux::MeasurementItem)
Q_DECLARE_METATYPE(DeepLux::RunSnapshot)

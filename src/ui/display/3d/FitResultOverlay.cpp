#include "display/3d/FitResultOverlay.h"

#include "core/geometry/MeasurementData.h"

#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <cmath>
#include <optional>

namespace DeepLux {

namespace {

void appendScalar(QStringList& lines, const QString& label, const QVariantMap& data, const QString& key, int decimals) {
    const QVariant value = data.value(key);
    if (!value.isValid() || !value.canConvert<double>()) {
        return;
    }
    const double number = value.toDouble();
    if (!std::isfinite(number)) {
        return;
    }
    lines.append(QStringLiteral("%1: %2").arg(label).arg(number, 0, 'f', decimals));
}

} // namespace

std::optional<FitResultOverlay> buildFitResultOverlay(const QVariantMap& moduleData,
                                                      const std::optional<QRectF>& cloudBounds) {
    const auto plane =
        MeasurementData::parsePlane3D(moduleData.value(QString::fromLatin1(MeasurementKeys::Plane)), nullptr);
    if (!plane) {
        return std::nullopt;
    }

    FitResultOverlay overlay;
    const Eigen::Vector3d a(plane->p1.x, plane->p1.y, plane->p1.z);
    const Eigen::Vector3d b(plane->p2.x, plane->p2.y, plane->p2.z);
    const Eigen::Vector3d c(plane->p3.x, plane->p3.y, plane->p3.z);

    // 范围优先级：FitPlane 输出的实际拟合区域（plane_bounds）> 视口点云包围盒。
    // 视口可能显示原图/全图点云，而拟合只用了裁剪后的子图；此时必须用拟合区域，
    // 否则面片会铺满原始图像范围。
    std::optional<QRectF> effectiveBounds = cloudBounds;
    const QVariant boundsValue = moduleData.value(QStringLiteral("plane_bounds"));
    if (boundsValue.canConvert<QVariantList>()) {
        const QVariantList values = boundsValue.toList();
        if (values.size() == 4) {
            bool ok = true;
            double nums[4] = {0.0, 0.0, 0.0, 0.0};
            for (int i = 0; i < 4; ++i) {
                nums[i] = values.at(i).toDouble(&ok);
                if (!ok || !std::isfinite(nums[i])) {
                    ok = false;
                    break;
                }
            }
            if (ok && nums[2] > nums[0] && nums[3] > nums[1]) {
                effectiveBounds = QRectF(nums[0], nums[1], nums[2] - nums[0], nums[3] - nums[1]);
            }
        }
    }
    const bool usableBounds = effectiveBounds.has_value() && !effectiveBounds->isEmpty() &&
                              std::isfinite(effectiveBounds->left()) && std::isfinite(effectiveBounds->right()) &&
                              std::isfinite(effectiveBounds->top()) && std::isfinite(effectiveBounds->bottom());
    const Eigen::Vector3d v1 = b - a;
    const Eigen::Vector3d v2 = c - a;
    // 手写叉积：避免依赖 Eigen/Geometry 的表达式模板 cross（libdeeplux_ui 未链接该模块）
    Eigen::Vector3d normal(v1.y() * v2.z() - v1.z() * v2.y(), v1.z() * v2.x() - v1.x() * v2.z(),
                           v1.x() * v2.y() - v1.y() * v2.x());
    const double normalLength = normal.norm();
    const bool usableNormal = std::isfinite(normalLength) && normalLength > 1e-12;
    if (usableNormal) {
        normal /= normalLength;
    }

    if (usableBounds && usableNormal && std::abs(normal.z()) > 1e-9) {
        // 拟合平面由 Plane3D 三点唯一确定；矩形面片覆盖当前点云的世界 XY 范围，
        // 四个顶点按平面方程 z=-(nx·x+ny·y+d)/nz 取高度，因此范围随点云变化。
        // 半透明填充可透出下方点云，用户看到的是「实体面」而非线框。
        if (normal.z() < 0.0) {
            normal = -normal;
        }
        const double d = -normal.dot(a);
        const auto zAt = [&](double x, double y) { return -(normal.x() * x + normal.y() * y + d) / normal.z(); };
        const QRectF bounds = effectiveBounds->normalized();
        MeasurementOverlayFace3D face;
        face.vertices.push_back(Eigen::Vector3d(bounds.left(), bounds.top(), zAt(bounds.left(), bounds.top())));
        face.vertices.push_back(Eigen::Vector3d(bounds.right(), bounds.top(), zAt(bounds.right(), bounds.top())));
        face.vertices.push_back(Eigen::Vector3d(bounds.right(), bounds.bottom(), zAt(bounds.right(), bounds.bottom())));
        face.vertices.push_back(Eigen::Vector3d(bounds.left(), bounds.bottom(), zAt(bounds.left(), bounds.bottom())));
        overlay.faces.append(face);
    } else {
        // 无范围也要让用户看到「面」：用 Plane3D 自身三点构成三角形面片，
        // 同时保留 A/B/C 点线（既兼容既有调用方，也避免只剩线框看不出是平面）。
        if (usableNormal) {
            MeasurementOverlayFace3D triangle;
            triangle.vertices.push_back(a);
            triangle.vertices.push_back(b);
            triangle.vertices.push_back(c);
            overlay.faces.append(triangle);
        }
        overlay.points.append(MeasurementOverlayPoint3D{a, QStringLiteral("A")});
        overlay.points.append(MeasurementOverlayPoint3D{b, QStringLiteral("B")});
        overlay.points.append(MeasurementOverlayPoint3D{c, QStringLiteral("C")});
        overlay.lines.append(MeasurementOverlayLine3D{a, b, QStringLiteral("平面边")});
        overlay.lines.append(MeasurementOverlayLine3D{b, c, QString()});
        overlay.lines.append(MeasurementOverlayLine3D{c, a, QString()});
    }
    QStringList lines;
    lines.append(QStringLiteral("平面拟合"));
    const QString displayName = moduleData.value(QStringLiteral("display_name")).toString();
    if (!displayName.isEmpty() && displayName != QLatin1String("平面拟合")) {
        lines.append(QStringLiteral("来源: %1").arg(displayName));
    }
    appendScalar(lines, QStringLiteral("法向量 X"), moduleData, QStringLiteral("plane_nx"), 4);
    appendScalar(lines, QStringLiteral("法向量 Y"), moduleData, QStringLiteral("plane_ny"), 4);
    appendScalar(lines, QStringLiteral("法向量 Z"), moduleData, QStringLiteral("plane_nz"), 4);
    appendScalar(lines, QStringLiteral("平面距离"), moduleData, QStringLiteral("plane_d"), 3);
    appendScalar(lines, QStringLiteral("平面度"), moduleData, QStringLiteral("flatness"), 4);
    appendScalar(lines, QStringLiteral("平面度 (PV)"), moduleData, QStringLiteral("planar_degree"), 4);
    appendScalar(lines, QStringLiteral("最大偏差"), moduleData, QStringLiteral("max_deviation"), 4);
    appendScalar(lines, QStringLiteral("最小偏差"), moduleData, QStringLiteral("min_deviation"), 4);
    appendScalar(lines, QStringLiteral("最大正偏差"), moduleData, QStringLiteral("max_positive_dev"), 4);
    appendScalar(lines, QStringLiteral("最大负偏差"), moduleData, QStringLiteral("max_negative_dev"), 4);
    appendScalar(lines, QStringLiteral("RMS"), moduleData, QStringLiteral("rms"), 4);
    appendScalar(lines, QStringLiteral("RMS 偏差"), moduleData, QStringLiteral("rms_dev"), 4);
    appendScalar(lines, QStringLiteral("有效点数"), moduleData, QStringLiteral("valid_pixel_count"), 0);
    if (!moduleData.contains(QStringLiteral("valid_pixel_count"))) {
        appendScalar(lines, QStringLiteral("有效点数"), moduleData, QStringLiteral("point_count"), 0);
    }
    const QVariant passVal = moduleData.value(QStringLiteral("pass"));
    if (passVal.isValid() && passVal.userType() == QMetaType::Bool) {
        lines.append(
            QStringLiteral("合格判定: %1").arg(passVal.toBool() ? QStringLiteral("OK") : QStringLiteral("NG")));
    }
    overlay.infoLines = lines;
    return overlay;
}

std::optional<FitResultOverlay> buildFitResultOverlay(const SceneItem& sceneItem,
                                                      const std::optional<QRectF>& cloudBounds) {
    if (sceneItem.kind != SceneItemKind::PlanePatch3D) {
        return std::nullopt;
    }
    return buildFitResultOverlay(sceneItem.payload, cloudBounds);
}

bool hasValidFitPlane(const QVariantMap& moduleData) {
    return MeasurementData::parsePlane3D(moduleData.value(QString::fromLatin1(MeasurementKeys::Plane)), nullptr)
        .has_value();
}

} // namespace DeepLux

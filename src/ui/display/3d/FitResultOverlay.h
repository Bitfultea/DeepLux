#pragma once

#include "core/engine/RunSnapshot.h"
#include "display/3d/MeasurementOverlayPainter.h"

#include <QRectF>
#include <QVariantMap>
#include <optional>

namespace DeepLux {

/**
 * @brief 拟合模块（Plane3D 输出）驱动的 3D 叠加内容
 *
 * 纯函数：只消费 DisplayFrame.moduleDataSnapshot 中单个模块的输出副本，不回读引擎实时输出。
 */
struct FitResultOverlay {
    QList<MeasurementOverlayPoint3D> points;
    QList<MeasurementOverlayLine3D> lines;
    QList<MeasurementOverlayFace3D> faces;
    QStringList infoLines;
};

/**
 * @brief 由 FitPlane 输出（plane / plane_nx.. / plane_d / flatness / 偏差 / rms）构造叠加内容
 *
 * plane 不满足 Plane3D 契约（9 个有限数且三点不共线）时返回 nullopt；
 * 标量项仅在存在且有限时写入信息面板。
 *
 * cloudBounds 为当前视口点云的世界 XY 包围盒：给定时拟合平面以覆盖该范围的
 * 半透明矩形面片显示，四个顶点 Z 由 Plane3D 三点确定的平面方程给出，范围
 * 随点云大小变化；未给定时退化为旧的 A/B/C 三点三角形，兼容既有调用方。
 */
std::optional<FitResultOverlay> buildFitResultOverlay(const QVariantMap& moduleData,
                                                      const std::optional<QRectF>& cloudBounds = std::nullopt);

/// 从 RunSnapshot 统一场景图元（PlanePatch3D）构造 3D 拟合叠加。
std::optional<FitResultOverlay> buildFitResultOverlay(const SceneItem& sceneItem,
                                                      const std::optional<QRectF>& cloudBounds = std::nullopt);

/// 轻量有效性谓词：只解析 Plane3D 契约，不构造叠加内容。
/// 与 buildFitResultOverlay 的 nullopt 判据完全一致（Plane3D 解析失败即无效），
/// 供调用方在确定目标之前筛选候选模块，避免每个候选都完整构造一次叠加。
bool hasValidFitPlane(const QVariantMap& moduleData);

} // namespace DeepLux

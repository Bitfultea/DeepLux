#pragma once

#include <Eigen/Core>
#include <QColor>
#include <QList>
#include <QMatrix4x4>
#include <QSize>
#include <QString>
#include <optional>
#include <vector>

class QPainter;

namespace DeepLux {

struct MeasurementOverlayPoint3D {
    Eigen::Vector3d pos;
    QString label;
};

struct MeasurementOverlayLine3D {
    Eigen::Vector3d p1;
    Eigen::Vector3d p2;
    QString label;
};

/**
 * @brief 3D 填充面片：世界坐标多边形顶点（按顺序，至少 3 个），半透明填充。
 *
 * 用于拟合平面等需要「实体面」而不仅是点/线框的叠加。绘制时先于点线绘制，
 * 半透明色可透出下方点云。
 */
struct MeasurementOverlayFace3D {
    std::vector<Eigen::Vector3d> vertices;
    QColor fillColor = QColor(6, 182, 212, 96); // #06B6D4 半透明青色
};

struct OverlayProjectionState {
    QMatrix4x4 view;
    QMatrix4x4 projection;
    QSize viewport;
    int topInset = 0; // 视口顶部浮动工具栏已占用的高度，信息面板从其下方开始
    bool darkTheme = true;
};

void paintMeasurementOverlay(QPainter* painter, const OverlayProjectionState& state,
                             const QList<MeasurementOverlayPoint3D>& points,
                             const QList<MeasurementOverlayLine3D>& lines, const QStringList& infoLines);

// 填充面片叠加：先于点线绘制，半透明填充；所有顶点须能投影到屏幕才绘制该面。
void paintFilledFaceOverlay(QPainter* painter, const OverlayProjectionState& state,
                            const QList<MeasurementOverlayFace3D>& faces);

// 栅格区域叠加：世界坐标折线（裁剪矩形贴在点云表面）与框选中的橡皮筋（屏幕坐标，
// 与 state.viewport 同一坐标系）。与测量叠加分色（琥珀色），由调用方各自绘制。
void paintRegionOverlay(QPainter* painter, const OverlayProjectionState& state,
                        const QList<std::vector<Eigen::Vector3d>>& polylines, const std::optional<QRectF>& rubberBand);

} // namespace DeepLux

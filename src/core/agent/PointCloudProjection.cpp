#include "PointCloudProjection.h"

#include <QColor>
#include <QFont>
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <limits>

namespace DeepLux {
namespace {

constexpr double kEps = 1e-12;
constexpr int kLegendWidth = 64; // 色条 + 刻度文字预留宽度

struct AxisMapping {
    int u;     // 平面横轴（点坐标分量索引 0=x,1=y,2=z）
    int v;     // 平面纵轴
    int color; // 高度（着色）轴
};

// TopZ: 平面 XY、高度 Z；FrontY: 平面 XZ、高度 Y；SideX: 平面 ZY、高度 X。
constexpr AxisMapping kAxisMappings[3] = {
    {0, 1, 2},
    {0, 2, 1},
    {1, 2, 0},
};

// 五段伪彩色（蓝→青→绿→黄→红），t∈[0,1] 钳位。
QColor heightColor(double t) {
    static constexpr QColor kStops[5] = {QColor(0, 0, 200), QColor(0, 200, 255), QColor(0, 220, 80),
                                         QColor(255, 220, 0), QColor(255, 60, 0)};
    const double clamped = std::min(1.0, std::max(0.0, t));
    const double pos = clamped * 4.0;
    const int seg = std::min(3, static_cast<int>(std::floor(pos)));
    const double f = pos - seg;
    const QColor& a = kStops[seg];
    const QColor& b = kStops[seg + 1];
    return QColor(a.red() + (b.red() - a.red()) * f, a.green() + (b.green() - a.green()) * f,
                  a.blue() + (b.blue() - a.blue()) * f);
}

} // namespace

bool parseProjectionAxis(const QString& text, ProjectionAxis* axis) {
    if (!axis)
        return false;
    if (text == QLatin1String("top_z"))
        *axis = ProjectionAxis::TopZ;
    else if (text == QLatin1String("front_y"))
        *axis = ProjectionAxis::FrontY;
    else if (text == QLatin1String("side_x"))
        *axis = ProjectionAxis::SideX;
    else
        return false;
    return true;
}

QString projectionAxisName(ProjectionAxis axis) {
    switch (axis) {
    case ProjectionAxis::TopZ:
        return QStringLiteral("top_z");
    case ProjectionAxis::FrontY:
        return QStringLiteral("front_y");
    case ProjectionAxis::SideX:
        return QStringLiteral("side_x");
    }
    return QStringLiteral("top_z");
}

PointCloudProjectionResult PointCloudProjection::project(const PointCloudData& cloud, ProjectionAxis axis, int maxW,
                                                         int maxH) {
    PointCloudProjectionResult result;
    const std::vector<Eigen::Vector3d>& points = cloud.points;
    if (points.empty()) {
        result.errorCode = QStringLiteral("no_point_cloud");
        result.errorText = QStringLiteral("point cloud contains no points");
        return result;
    }

    const AxisMapping map = kAxisMappings[static_cast<size_t>(axis)];

    // 有限点过滤 + 三轴包围盒
    std::vector<const Eigen::Vector3d*> finite;
    finite.reserve(points.size());
    double lo[3] = {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                    std::numeric_limits<double>::infinity()};
    double hi[3] = {-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                    -std::numeric_limits<double>::infinity()};
    for (const Eigen::Vector3d& p : points) {
        if (!p.allFinite())
            continue;
        finite.push_back(&p);
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], p[k]);
            hi[k] = std::max(hi[k], p[k]);
        }
    }
    if (finite.empty()) {
        result.errorCode = QStringLiteral("invalid_point_cloud");
        result.errorText = QStringLiteral("all points are NaN or Inf");
        return result;
    }
    result.pointCount = static_cast<int>(finite.size());
    result.bounds[0] = lo[0];
    result.bounds[1] = hi[0];
    result.bounds[2] = lo[1];
    result.bounds[3] = hi[1];
    result.bounds[4] = lo[2];
    result.bounds[5] = hi[2];

    // 保纵横比缩放（退化跨度按 1 处理——单列/单行成像，杜绝除零）
    const int availW = std::max(8, maxW - kLegendWidth);
    const int availH = std::max(8, maxH);
    const double spanU = hi[map.u] - lo[map.u];
    const double spanV = hi[map.v] - lo[map.v];
    const double scaleU = spanU > kEps ? (availW - 1) / spanU : 1.0;
    const double scaleV = spanV > kEps ? (availH - 1) / spanV : 1.0;
    double scale = std::min(scaleU, scaleV);
    if (!std::isfinite(scale) || scale <= 0.0)
        scale = 1.0;
    const int plotW = std::clamp(static_cast<int>(std::ceil(spanU * scale)) + 1, 1, availW);
    const int plotH = std::clamp(static_cast<int>(std::ceil(spanV * scale)) + 1, 1, availH);

    // 分箱高度图：每像素取投影轴最大值（高度图惯例——可见表面）
    std::vector<double> heights(static_cast<size_t>(plotW) * plotH, -std::numeric_limits<double>::infinity());
    std::vector<unsigned char> occupied(static_cast<size_t>(plotW) * plotH, 0);
    for (const Eigen::Vector3d* p : finite) {
        int u = static_cast<int>(std::floor(((*p)[map.u] - lo[map.u]) * scale));
        int v = static_cast<int>(std::floor(((*p)[map.v] - lo[map.v]) * scale));
        v = plotH - 1 - v; // 世界 v 轴向上 → 图像第 0 行在顶部
        if (u < 0 || u >= plotW || v < 0 || v >= plotH)
            continue; // 舍入 safety
        const size_t idx = static_cast<size_t>(v) * plotW + u;
        const double colorValue = (*p)[map.color];
        if (!occupied[idx] || colorValue > heights[idx]) {
            heights[idx] = colorValue;
            occupied[idx] = 1;
        }
    }

    // 着色归一化范围（平坦点云 hMax==hMin → 防除零取均匀中色，同时图例保留真实高度刻度）
    double hMin = std::numeric_limits<double>::infinity();
    double hMax = -std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < heights.size(); ++i) {
        if (!occupied[i])
            continue;
        hMin = std::min(hMin, heights[i]);
        hMax = std::max(hMax, heights[i]);
    }
    const bool flatHeight = !(hMax > hMin);
    const double legendMin = std::isfinite(hMin) ? hMin : 0.0;
    const double legendMax = std::isfinite(hMax) ? hMax : legendMin;

    QImage canvas(plotW + kLegendWidth, plotH, QImage::Format_RGB32);
    canvas.fill(QColor(24, 24, 24));
    // 绘图区：有点像素 = 伪彩色高度；无点像素 = 灰底
    for (int v = 0; v < plotH; ++v) {
        for (int u = 0; u < plotW; ++u) {
            const size_t idx = static_cast<size_t>(v) * plotW + u;
            const double normalized = flatHeight ? 0.5 : (heights[idx] - hMin) / (hMax - hMin);
            const QColor color = occupied[idx] ? heightColor(normalized) : QColor(64, 64, 64);
            canvas.setPixel(u, v, color.rgb());
        }
    }

    // 图例：色条（顶=max 底=min）+ 刻度文字 + 轴名
    QPainter painter(&canvas);
    const int barX = plotW + 8;
    const int barW = 14;
    for (int v = 0; v < plotH; ++v) {
        const double t = 1.0 - static_cast<double>(v) / std::max(1, plotH - 1);
        painter.setPen(heightColor(t));
        painter.drawLine(barX, v, barX + barW, v);
    }
    QFont font = painter.font();
    font.setPixelSize(11);
    painter.setFont(font);
    painter.setPen(QColor(228, 228, 228));
    const QString axisLabel = QString(1, QChar(map.color == 0 ? 'X' : (map.color == 1 ? 'Y' : 'Z')));
    painter.drawText(barX, std::max(10, plotH / 20), axisLabel);
    if (plotH >= 24) {
        painter.drawText(barX + barW + 3, 12, QString::number(legendMax, 'g', 4));
        painter.drawText(barX + barW + 3, plotH - 4, QString::number(legendMin, 'g', 4));
    }
    painter.end();

    result.image = canvas;
    result.valid = true;
    result.plotWidth = plotW;
    return result;
}

} // namespace DeepLux
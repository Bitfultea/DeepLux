#pragma once

#include "display/DisplayData.h" // PointCloudData

#include <QImage>
#include <QString>

namespace DeepLux {

/// 正交投影轴向：平面轴 + 高度（着色）轴组合。
enum class ProjectionAxis {
    TopZ,   // 俯视：平面 XY，高度 Z
    FrontY, // 前视：平面 XZ，高度 Y
    SideX,  // 侧视：平面 ZY，高度 X
};

/// 参数文本 → 轴向（"top_z"/"front_y"/"side_x"）；其它文本返回 false。
bool parseProjectionAxis(const QString& text, ProjectionAxis* axis);
/// 轴向 → 规范名（与参数文本一致）。
QString projectionAxisName(ProjectionAxis axis);

struct PointCloudProjectionResult {
    QImage image; // 投影高度图（含色条图例）；valid == !image.isNull()
    bool valid = false;
    QString errorCode; // no_point_cloud / invalid_point_cloud
    QString errorText;
    int pointCount = 0;                    // 参与投影的有限点数
    double bounds[6] = {0, 0, 0, 0, 0, 0}; // [minX, maxX, minY, maxY, minZ, maxZ]
    int plotWidth = 0;                     // 绘图区宽度（不含图例），供测试与调用方裁剪
};

/// 点云正交投影光栅化（纯 CPU，无 GL 上下文依赖——offscreen/headless 可用）。
///
/// 流程：有限点包围盒 → 保纵横比缩放到 maxW×maxH（扣除外接色条图例宽度）→
/// 按像素分箱取投影轴最大值作高度图 → 伪彩色（五段插值）；无点像素着灰底；
/// 右侧色条 + 最小/最大值 + 轴名图例。退化包围盒（某轴跨度为 0）与平坦高度
/// （hMax==hMin）均有除零防护，不崩溃。
class PointCloudProjection {
public:
    static PointCloudProjectionResult project(const PointCloudData& cloud, ProjectionAxis axis, int maxW = 640,
                                              int maxH = 480);
};

} // namespace DeepLux
#include "core/geometry/MeasurementData.h"

#include <QPointF>
#include <QVariant>
#include <QVariantList>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace DeepLux {

namespace {

MeasurementPoint3D subtract(const MeasurementPoint3D& left, const MeasurementPoint3D& right) {
    return {left.x - right.x, left.y - right.y, left.z - right.z};
}

MeasurementPoint3D addScaled(const MeasurementPoint3D& point, const MeasurementPoint3D& direction, double scale) {
    return {point.x + direction.x * scale, point.y + direction.y * scale, point.z + direction.z * scale};
}

double dot(const MeasurementPoint3D& left, const MeasurementPoint3D& right) {
    return left.x * right.x + left.y * right.y + left.z * right.z;
}

MeasurementPoint3D closestPointOnSegment(const MeasurementPoint3D& point, const MeasurementPoint3D& start,
                                         const MeasurementPoint3D& end) {
    const MeasurementPoint3D direction = subtract(end, start);
    const double lengthSquared = dot(direction, direction);
    if (lengthSquared <= 1e-12) {
        return start;
    }
    const double t = std::clamp(dot(subtract(point, start), direction) / lengthSquared, 0.0, 1.0);
    return addScaled(start, direction, t);
}

MeasurementSegmentDistance3D makeSegmentDistance(const MeasurementPoint3D& first, const MeasurementPoint3D& second) {
    const MeasurementPoint3D delta = subtract(first, second);
    return {first, second, std::sqrt(dot(delta, delta))};
}

} // namespace

// ---------------------------------------------------------------------------
// parsePoint2D
// Accepts: QPointF, or QVariantList with exactly 2 numeric values.
// Rejects: QVariantList with 3 values (users should use 3D measurement).
// ---------------------------------------------------------------------------
std::optional<MeasurementPoint2D> MeasurementData::parsePoint2D(const QVariant& value, QString* error) {
    // Accept QPointF directly
    if (value.canConvert<QPointF>()) {
        QPointF pt = value.toPointF();
        return MeasurementPoint2D{pt.x(), pt.y()};
    }

    if (value.type() == QVariant::List) {
        QVariantList list = value.toList();

        if (static_cast<int>(list.size()) == 3) {
            if (error)
                *error = QStringLiteral("2D measurement requires exactly 2 values (x, y). "
                                        "Use a 3D measurement for (x, y, z).");
            return std::nullopt;
        }

        if (static_cast<int>(list.size()) == 2) {
            bool ok1 = false, ok2 = false;
            double x = list[0].toDouble(&ok1);
            double y = list[1].toDouble(&ok2);
            if (ok1 && ok2)
                return MeasurementPoint2D{x, y};
        }

        if (error)
            *error = QStringLiteral("2D point: expected [x, y] list, got %1 values").arg(list.size());
        return std::nullopt;
    }

    if (error)
        *error = QStringLiteral("2D point: expected QPointF or [x, y] list");
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// parsePoint3D
// Accepts: [x, y] (z = 0) or [x, y, z].
// ---------------------------------------------------------------------------
std::optional<MeasurementPoint3D> MeasurementData::parsePoint3D(const QVariant& value, QString* error) {
    if (value.type() != QVariant::List) {
        if (error)
            *error = QStringLiteral("3D point: expected [x, y] or [x, y, z] list");
        return std::nullopt;
    }

    QVariantList list = value.toList();
    int n = static_cast<int>(list.size());

    if (n == 2) {
        bool ok1 = false, ok2 = false;
        double x = list[0].toDouble(&ok1);
        double y = list[1].toDouble(&ok2);
        if (ok1 && ok2)
            return MeasurementPoint3D{x, y, 0.0};
        if (error)
            *error = QStringLiteral("3D point: values in list must be numeric");
        return std::nullopt;
    }

    if (n == 3) {
        bool ok1 = false, ok2 = false, ok3 = false;
        double x = list[0].toDouble(&ok1);
        double y = list[1].toDouble(&ok2);
        double z = list[2].toDouble(&ok3);
        if (ok1 && ok2 && ok3)
            return MeasurementPoint3D{x, y, z};
        if (error)
            *error = QStringLiteral("3D point: values in list must be numeric");
        return std::nullopt;
    }

    if (error)
        *error = QStringLiteral("3D point: expected [x, y] or [x, y, z] list, got %1 values").arg(n);
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// parseLine2D
// Accepts: QVector<QPointF> with 2 points, or QVariantList [x1,y1,x2,y2].
// ---------------------------------------------------------------------------
std::optional<MeasurementLine2D> MeasurementData::parseLine2D(const QVariant& value, QString* error) {
    // Accept flat list of 4 numbers [x1, y1, x2, y2]
    if (value.type() == QVariant::List) {
        QVariantList list = value.toList();
        if (static_cast<int>(list.size()) == 4) {
            bool ok[4] = {};
            double vals[4];
            for (int i = 0; i < 4; ++i)
                vals[i] = list[i].toDouble(&ok[i]);
            if (ok[0] && ok[1] && ok[2] && ok[3]) {
                return MeasurementLine2D{{vals[0], vals[1]}, {vals[2], vals[3]}};
            }
        }
    }

    // Accept QVector<QPointF> with exactly 2 points
    if (value.canConvert<QVector<QPointF>>()) {
        QVector<QPointF> pts = value.value<QVector<QPointF>>();
        if (pts.size() >= 2) {
            return MeasurementLine2D{{pts[0].x(), pts[0].y()}, {pts[1].x(), pts[1].y()}};
        }
    }

    // Accept QVector<QPointF> or list-of-points with exactly 2 points
    if (value.canConvert<QVariantList>()) {
        QVariantList list = value.toList();
        if (static_cast<int>(list.size()) == 2) {
            QPointF p1, p2;

            // Try to convert each element to QPointF
            if (list[0].canConvert<QPointF>() && list[1].canConvert<QPointF>()) {
                p1 = list[0].toPointF();
                p2 = list[1].toPointF();
                return MeasurementLine2D{{p1.x(), p1.y()}, {p2.x(), p2.y()}};
            }

            // Try to interpret each element as a 2-element list [x, y]
            if (list[0].type() == QVariant::List && list[1].type() == QVariant::List) {
                QVariantList sub1 = list[0].toList();
                QVariantList sub2 = list[1].toList();
                if (sub1.size() >= 2 && sub2.size() >= 2) {
                    bool ok[4] = {};
                    p1.setX(sub1[0].toDouble(&ok[0]));
                    p1.setY(sub1[1].toDouble(&ok[1]));
                    p2.setX(sub2[0].toDouble(&ok[2]));
                    p2.setY(sub2[1].toDouble(&ok[3]));
                    if (ok[0] && ok[1] && ok[2] && ok[3])
                        return MeasurementLine2D{{p1.x(), p1.y()}, {p2.x(), p2.y()}};
                }
            }
        }
    }

    if (error)
        *error = QStringLiteral("2D line: expected two QPointF values or [x1,y1,x2,y2] list");
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// parsePlane3D
// Accepts: exactly 9 numeric values representing 3 points.
// Rejects: collinear points (normal length < 1e-10).
// ---------------------------------------------------------------------------
std::optional<MeasurementPlane3D> MeasurementData::parsePlane3D(const QVariant& value, QString* error) {
    if (value.type() != QVariant::List) {
        if (error)
            *error = QStringLiteral("3D plane: expected list of 9 numeric values [x1,y1,z1, x2,y2,z2, x3,y3,z3]");
        return std::nullopt;
    }

    QVariantList list = value.toList();
    if (static_cast<int>(list.size()) != 9) {
        if (error)
            *error = QStringLiteral("3D plane: expected 9 values, got %1").arg(list.size());
        return std::nullopt;
    }

    // Parse 9 values
    double v[9];
    for (int i = 0; i < 9; ++i) {
        bool ok = false;
        v[i] = list[i].toDouble(&ok);
        if (!ok) {
            if (error)
                *error = QStringLiteral("3D plane: value at index %1 is not numeric").arg(i);
            return std::nullopt;
        }
    }

    MeasurementPoint3D p1{v[0], v[1], v[2]};
    MeasurementPoint3D p2{v[3], v[4], v[5]};
    MeasurementPoint3D p3{v[6], v[7], v[8]};

    // Check for degenerate (collinear) points via cross-product
    double ux = p2.x - p1.x;
    double uy = p2.y - p1.y;
    double uz = p2.z - p1.z;

    double vx = p3.x - p1.x;
    double vy = p3.y - p1.y;
    double vz = p3.z - p1.z;

    // Cross product: u x v
    double nx = uy * vz - uz * vy;
    double ny = uz * vx - ux * vz;
    double nz = ux * vy - uy * vx;

    double normalLen = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (normalLen < 1e-10) {
        if (error)
            *error = QStringLiteral("3D plane: points are collinear, cannot define a plane");
        return std::nullopt;
    }

    return MeasurementPlane3D{p1, p2, p3};
}

MeasurementSegmentDistance3D MeasurementData::closestPointsBetweenSegments(const MeasurementPoint3D& firstStart,
                                                                           const MeasurementPoint3D& firstEnd,
                                                                           const MeasurementPoint3D& secondStart,
                                                                           const MeasurementPoint3D& secondEnd) {
    const MeasurementPoint3D firstDirection = subtract(firstEnd, firstStart);
    const MeasurementPoint3D secondDirection = subtract(secondEnd, secondStart);
    const MeasurementPoint3D betweenStarts = subtract(firstStart, secondStart);
    const double firstLengthSquared = dot(firstDirection, firstDirection);
    const double secondLengthSquared = dot(secondDirection, secondDirection);

    if (firstLengthSquared <= 1e-12 && secondLengthSquared <= 1e-12) {
        return makeSegmentDistance(firstStart, secondStart);
    }
    if (firstLengthSquared <= 1e-12) {
        return makeSegmentDistance(firstStart, closestPointOnSegment(firstStart, secondStart, secondEnd));
    }
    if (secondLengthSquared <= 1e-12) {
        return makeSegmentDistance(closestPointOnSegment(secondStart, firstStart, firstEnd), secondStart);
    }

    const double directionDot = dot(firstDirection, secondDirection);
    const double firstStartDot = dot(firstDirection, betweenStarts);
    const double secondStartDot = dot(secondDirection, betweenStarts);
    const double denominator = firstLengthSquared * secondLengthSquared - directionDot * directionDot;

    if (denominator <= 1e-12 * firstLengthSquared * secondLengthSquared) {
        MeasurementSegmentDistance3D closest =
            makeSegmentDistance(firstStart, closestPointOnSegment(firstStart, secondStart, secondEnd));
        const MeasurementSegmentDistance3D candidates[] = {
            makeSegmentDistance(firstEnd, closestPointOnSegment(firstEnd, secondStart, secondEnd)),
            makeSegmentDistance(closestPointOnSegment(secondStart, firstStart, firstEnd), secondStart),
            makeSegmentDistance(closestPointOnSegment(secondEnd, firstStart, firstEnd), secondEnd),
        };
        for (const MeasurementSegmentDistance3D& candidate : candidates) {
            if (candidate.distance < closest.distance) {
                closest = candidate;
            }
        }
        return closest;
    }

    double firstT =
        std::clamp((directionDot * secondStartDot - firstStartDot * secondLengthSquared) / denominator, 0.0, 1.0);
    double secondT = (directionDot * firstT + secondStartDot) / secondLengthSquared;
    if (secondT <= 0.0) {
        secondT = 0.0;
        firstT = std::clamp(-firstStartDot / firstLengthSquared, 0.0, 1.0);
    } else if (secondT >= 1.0) {
        secondT = 1.0;
        firstT = std::clamp((directionDot - firstStartDot) / firstLengthSquared, 0.0, 1.0);
    }

    return makeSegmentDistance(addScaled(firstStart, firstDirection, firstT),
                               addScaled(secondStart, secondDirection, secondT));
}

// ---------------------------------------------------------------------------
// setPointCloud / pointCloud / zero-copy helpers
// Stores PointCloudData into ImageData metadata under MeasurementKeys::PointCloud.
// ---------------------------------------------------------------------------
QVariant MeasurementData::makePointCloudVariant(PointCloudData&& cloud) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    // Qt 6.2 实测：QVariant::fromValue 只有 const& 重载，直接传 std::move 会退化为拷贝、
    // 源对象不排空（CI test pointCloudZeroCopyRefAndMoveSet 红）。先做结构体级 move——
    // std::vector 成员的移动语义与 Qt 版本无关，必然排空源（与下方 Qt5 路径的
    // move-assign 同一假设）；随后 fromValue 的内部拷贝不再影响「移动并排空源」契约。
    PointCloudData drained;
    drained = std::move(cloud);
    return QVariant::fromValue(drained);
#else
    QVariant var(qMetaTypeId<PointCloudData>(), nullptr);
    if (auto* target = static_cast<PointCloudData*>(var.data())) {
        *target = std::move(cloud);
    } else {
        var = QVariant::fromValue(cloud);
    }
    return var;
#endif
}

void MeasurementData::setPointCloud(ImageData& image, const PointCloudData& cloud) {
    image.setData(QString::fromLatin1(MeasurementKeys::PointCloud), QVariant::fromValue(cloud));
}

void MeasurementData::setPointCloud(ImageData& image, PointCloudData&& cloud) {
    image.setData(QString::fromLatin1(MeasurementKeys::PointCloud), makePointCloudVariant(std::move(cloud)));
}

bool MeasurementData::hasPointCloud(const ImageData& image) {
    const QVariant var = image.data(QString::fromLatin1(MeasurementKeys::PointCloud));
    return var.isValid() && (var.userType() == qMetaTypeId<PointCloudData>() || var.canConvert<PointCloudData>());
}

MeasurementData::PointCloudRef MeasurementData::pointCloudRef(const QVariant& value, QString* error) {
    if (!value.isValid()) {
        if (error)
            *error = QStringLiteral("point_cloud key not found in ImageData metadata");
        return {};
    }

    if (value.userType() == qMetaTypeId<PointCloudData>()) {
        return PointCloudRef(value);
    }

    if (value.canConvert<PointCloudData>()) {
        return PointCloudRef(makePointCloudVariant(value.value<PointCloudData>()));
    }

    if (error)
        *error = QStringLiteral("point_cloud value is not a PointCloudData");
    return {};
}

MeasurementData::PointCloudRef MeasurementData::pointCloudRef(const ImageData& image, QString* error) {
    return pointCloudRef(image.data(QString::fromLatin1(MeasurementKeys::PointCloud)), error);
}

// ---------------------------------------------------------------------------
// pointCloud
// Retrieves PointCloudData from ImageData metadata.
// ---------------------------------------------------------------------------
std::optional<PointCloudData> MeasurementData::pointCloud(const ImageData& image, QString* error) {
    const PointCloudRef ref = pointCloudRef(image, error);
    if (!ref) {
        return std::nullopt;
    }
    return *ref;
}

// ---------------------------------------------------------------------------
// 栅格点云与图像像素的对应关系
// ---------------------------------------------------------------------------

Eigen::Vector3d MeasurementData::RasterGridFit::world(double column, double row, double z) const {
    return Eigen::Vector3d(originX + column * stepX, originY + row * stepY, z);
}

bool MeasurementData::RasterGridFit::index(double x, double y, int* column, int* row) const {
    if (!column || !row || !(stepX > 0.0) || !(stepY > 0.0)) {
        return false;
    }
    const double fx = (x - originX) / stepX;
    const double fy = (y - originY) / stepY;
    const double cx = std::round(fx);
    const double cy = std::round(fy);
    // 比较写成 !(a <= b) 形式：fx 为 NaN 时同样判为不在格点上
    if (!(std::abs(fx - cx) <= 0.25) || !(std::abs(fy - cy) <= 0.25)) {
        return false;
    }
    const int c = static_cast<int>(cx);
    const int r = static_cast<int>(cy);
    if (c < 0 || r < 0 || c >= columns || r >= rows) {
        return false;
    }
    *column = c;
    *row = r;
    return true;
}

std::optional<MeasurementData::RasterGridFit> MeasurementData::fitRasterGrid(const PointCloudData& cloud,
                                                                             QSize imageSize) {
    const int columns = imageSize.width();
    const int rows = imageSize.height();
    if (columns < 2 || rows < 2) {
        return std::nullopt;
    }
    const size_t requiredPoints = static_cast<size_t>(columns) * static_cast<size_t>(rows);
    if (cloud.points.size() < requiredPoints) {
        return std::nullopt;
    }

    // 第一遍 O(N)：求有效点的 X/Y 极值与计数，避免对百万点做两次 O(N log N) 全量排序。
    double minX = std::numeric_limits<double>::infinity();
    double maxX = -std::numeric_limits<double>::infinity();
    double minY = std::numeric_limits<double>::infinity();
    double maxY = -std::numeric_limits<double>::infinity();
    size_t finiteCount = 0;
    for (const Eigen::Vector3d& point : cloud.points) {
        const double x = point.x();
        const double y = point.y();
        const double z = point.z();
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            continue;
        }
        ++finiteCount;
        if (x < minX)
            minX = x;
        if (x > maxX)
            maxX = x;
        if (y < minY)
            minY = y;
        if (y > maxY)
            maxY = y;
    }
    // 每个像素至少要有一个格点，点数少于像素数时不可能覆盖整幅栅格
    if (finiteCount < requiredPoints) {
        return std::nullopt;
    }

    const double rangeX = maxX - minX;
    const double rangeY = maxY - minY;
    if (!(rangeX > 0.0) || !std::isfinite(rangeX) || !(rangeY > 0.0) || !std::isfinite(rangeY)) {
        return std::nullopt;
    }
    const double stepX = rangeX / static_cast<double>(columns - 1);
    const double stepY = rangeY / static_cast<double>(rows - 1);
    if (!(stepX > 0.0) || !std::isfinite(stepX) || !(stepY > 0.0) || !std::isfinite(stepY)) {
        return std::nullopt;
    }

    // 容差取一格的千分之一：相邻格点间距远大于它，同一格点的浮点抖动远小于它。
    const double tolX = stepX * 1e-3;
    const double tolY = stepY * 1e-3;
    const double invStepX = 1.0 / stepX;
    const double invStepY = 1.0 / stepY;

    // 第二遍 O(N)：验证每个有效点落在等间距格点上，且每一列、每一行至少覆盖一次。
    std::vector<uint8_t> seenX(static_cast<size_t>(columns), 0);
    std::vector<uint8_t> seenY(static_cast<size_t>(rows), 0);
    int uniqueXCount = 0;
    int uniqueYCount = 0;
    for (const Eigen::Vector3d& point : cloud.points) {
        const double x = point.x();
        const double y = point.y();
        const double z = point.z();
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            continue;
        }
        const double fx = (x - minX) * invStepX;
        const double cx = std::round(fx);
        const int col = static_cast<int>(cx);
        if (col < 0 || col >= columns || std::abs(x - (minX + cx * stepX)) > tolX) {
            return std::nullopt;
        }
        const double fy = (y - minY) * invStepY;
        const double cy = std::round(fy);
        const int row = static_cast<int>(cy);
        if (row < 0 || row >= rows || std::abs(y - (minY + cy * stepY)) > tolY) {
            return std::nullopt;
        }
        if (!seenX[static_cast<size_t>(col)]) {
            seenX[static_cast<size_t>(col)] = 1;
            ++uniqueXCount;
        }
        if (!seenY[static_cast<size_t>(row)]) {
            seenY[static_cast<size_t>(row)] = 1;
            ++uniqueYCount;
        }
    }
    if (uniqueXCount != columns || uniqueYCount != rows) {
        return std::nullopt;
    }

    RasterGridFit grid;
    grid.originX = minX;
    grid.originY = minY;
    grid.stepX = stepX;
    grid.stepY = stepY;
    grid.columns = columns;
    grid.rows = rows;
    return grid;
}

std::optional<MeasurementData::RasterPixelBounds> MeasurementData::rasterPixelBoundsInScreenRegion(
    const PointCloudData& cloud, const RasterGridFit& grid,
    const std::function<bool(const Eigen::Vector3d&, QPointF*)>& projectToScreen, const QRectF& screenRegion) {
    RasterPixelBounds bounds;
    bool any = false;
    for (const Eigen::Vector3d& point : cloud.points) {
        if (!point.allFinite()) {
            continue;
        }
        int column = 0;
        int row = 0;
        if (!grid.index(point.x(), point.y(), &column, &row)) {
            continue;
        }
        QPointF screen;
        if (!projectToScreen(point, &screen) || !screenRegion.contains(screen)) {
            continue;
        }
        if (!any) {
            bounds.x0 = column;
            bounds.y0 = row;
            bounds.x1 = column + 1;
            bounds.y1 = row + 1;
            any = true;
        } else {
            bounds.x0 = std::min(bounds.x0, column);
            bounds.y0 = std::min(bounds.y0, row);
            bounds.x1 = std::max(bounds.x1, column + 1);
            bounds.y1 = std::max(bounds.y1, row + 1);
        }
        ++bounds.selectedCount;
    }
    if (!any) {
        return std::nullopt;
    }
    return bounds;
}

QList<std::vector<Eigen::Vector3d>> MeasurementData::rasterBoundaryOnSurface(const PointCloudData& cloud,
                                                                             const RasterGridFit& grid,
                                                                             const QPolygonF& pixelPolygon,
                                                                             int boundarySamples) {
    const int cornerCount = pixelPolygon.size();
    if (cornerCount < 2 || cloud.points.empty()) {
        return {};
    }

    // 逐边累计周长，采样点按弧长均匀落在边界上（最后一条边回到起点，边界闭合）。
    std::vector<double> cumulative(static_cast<size_t>(cornerCount), 0.0);
    double perimeter = 0.0;
    for (int i = 0; i < cornerCount; ++i) {
        const QPointF edge = pixelPolygon[(i + 1) % cornerCount] - pixelPolygon[i];
        perimeter += std::hypot(edge.x(), edge.y());
        cumulative[static_cast<size_t>(i)] = perimeter;
    }
    if (!(perimeter > 0.0) || !std::isfinite(perimeter)) {
        return {};
    }

    // 只为多边形包围盒内的格点建索引
    double minX = pixelPolygon.first().x();
    double maxX = minX;
    double minY = pixelPolygon.first().y();
    double maxY = minY;
    for (const QPointF& corner : pixelPolygon) {
        minX = std::min(minX, corner.x());
        maxX = std::max(maxX, corner.x());
        minY = std::min(minY, corner.y());
        maxY = std::max(maxY, corner.y());
    }
    const int boxX0 = std::max(0, static_cast<int>(std::floor(minX)) - 1);
    const int boxY0 = std::max(0, static_cast<int>(std::floor(minY)) - 1);
    const int boxX1 = std::min(grid.columns - 1, static_cast<int>(std::ceil(maxX)) + 1);
    const int boxY1 = std::min(grid.rows - 1, static_cast<int>(std::ceil(maxY)) + 1);
    if (boxX0 > boxX1 || boxY0 > boxY1) {
        return {};
    }
    const long long boxWidth = static_cast<long long>(boxX1) - boxX0 + 1;
    const long long boxHeight = static_cast<long long>(boxY1) - boxY0 + 1;
    // 包围盒过大时放弃贴表面预览，避免一次性分配过大的索引
    if (boxWidth * boxHeight > 64LL * 1024 * 1024) {
        return {};
    }
    std::vector<int> cellPoint(static_cast<size_t>(boxWidth * boxHeight), -1);
    for (size_t i = 0; i < cloud.points.size(); ++i) {
        const Eigen::Vector3d& point = cloud.points[i];
        if (!point.allFinite()) {
            continue;
        }
        int column = 0;
        int row = 0;
        if (!grid.index(point.x(), point.y(), &column, &row)) {
            continue;
        }
        if (column < boxX0 || column > boxX1 || row < boxY0 || row > boxY1) {
            continue;
        }
        cellPoint[static_cast<size_t>((static_cast<long long>(row) - boxY0) * boxWidth + (column - boxX0))] =
            static_cast<int>(i);
    }

    // 每个采样点在切比雪夫距离 3 格内找最近的实际格点；找不到说明该处是无效像素。
    const int samples = std::clamp(boundarySamples, 16, 2048);
    std::vector<int> nearest(static_cast<size_t>(samples), -1);
    constexpr int kMaxSearchRadius = 3;
    for (int k = 0; k < samples; ++k) {
        const double distance = perimeter * static_cast<double>(k) / samples;
        int edge = 0;
        while (edge < cornerCount - 1 && cumulative[static_cast<size_t>(edge)] <= distance) {
            ++edge;
        }
        const double edgeStart = edge > 0 ? cumulative[static_cast<size_t>(edge) - 1] : 0.0;
        const double edgeLength = cumulative[static_cast<size_t>(edge)] - edgeStart;
        const QPointF a = pixelPolygon[edge];
        const QPointF b = pixelPolygon[(edge + 1) % cornerCount];
        const double t = edgeLength > 0.0 ? (distance - edgeStart) / edgeLength : 0.0;
        const double px = a.x() + (b.x() - a.x()) * t;
        const double py = a.y() + (b.y() - a.y()) * t;
        const int cc = std::clamp(static_cast<int>(std::round(px)) - boxX0, 0, static_cast<int>(boxWidth) - 1);
        const int cr = std::clamp(static_cast<int>(std::round(py)) - boxY0, 0, static_cast<int>(boxHeight) - 1);
        int best = -1;
        double bestDistance = std::numeric_limits<double>::infinity();
        for (int radius = 0; radius <= kMaxSearchRadius && best < 0; ++radius) {
            for (int dr = -radius; dr <= radius; ++dr) {
                for (int dc = -radius; dc <= radius; ++dc) {
                    if (std::max(std::abs(dr), std::abs(dc)) != radius) {
                        continue;
                    }
                    const int r = cr + dr;
                    const int c = cc + dc;
                    if (r < 0 || c < 0 || r >= boxHeight || c >= boxWidth) {
                        continue;
                    }
                    const int candidate = cellPoint[static_cast<size_t>(static_cast<long long>(r) * boxWidth + c)];
                    if (candidate < 0) {
                        continue;
                    }
                    const Eigen::Vector3d& point = cloud.points[static_cast<size_t>(candidate)];
                    const double distanceSq = (point.x() - px) * (point.x() - px) + (point.y() - py) * (point.y() - py);
                    if (distanceSq < bestDistance) {
                        bestDistance = distanceSq;
                        best = candidate;
                    }
                }
            }
        }
        nearest[static_cast<size_t>(k)] = best;
    }

    // 相邻采样点都有格点时连成一段；遇到无效像素处断开，首尾采样点之间也相连（闭合边界）。
    QList<std::vector<Eigen::Vector3d>> polylines;
    bool open = false;
    for (int k = 0; k < samples; ++k) {
        const int current = nearest[static_cast<size_t>(k)];
        const int next = nearest[static_cast<size_t>((k + 1) % samples)];
        if (current < 0 || next < 0) {
            open = false;
            continue;
        }
        const Eigen::Vector3d& from = cloud.points[static_cast<size_t>(current)];
        const Eigen::Vector3d& to = cloud.points[static_cast<size_t>(next)];
        if (!open || polylines.back().back() != from) {
            polylines.append({from, to});
        } else {
            polylines.back().push_back(to);
        }
        open = true;
    }
    return polylines;
}

} // namespace DeepLux

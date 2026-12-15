#pragma once

#include "display/DisplayData.h"
#include "model/ImageData.h"

#include <Eigen/Core>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QSize>
#include <QVariant>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace DeepLux {

struct MeasurementPoint2D {
    double x = 0.0;
    double y = 0.0;
};

struct MeasurementPoint3D {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct MeasurementLine2D {
    MeasurementPoint2D p1;
    MeasurementPoint2D p2;
};

struct MeasurementPlane3D {
    MeasurementPoint3D p1;
    MeasurementPoint3D p2;
    MeasurementPoint3D p3;
};

struct MeasurementSegmentDistance3D {
    MeasurementPoint3D pointOnFirst;
    MeasurementPoint3D pointOnSecond;
    double distance = 0.0;
};

namespace MeasurementKeys {
inline constexpr const char* Point = "point";
inline constexpr const char* Point1 = "point1";
inline constexpr const char* Point2 = "point2";
inline constexpr const char* Line = "line";
inline constexpr const char* Line1 = "line1";
inline constexpr const char* Line2 = "line2";
inline constexpr const char* Plane = "plane";
inline constexpr const char* PointCloud = "point_cloud";
inline constexpr const char* Dimension = "measurement_dimension";
} // namespace MeasurementKeys

class MeasurementData {
public:
    static std::optional<MeasurementPoint2D> parsePoint2D(const QVariant& value, QString* error);
    static std::optional<MeasurementPoint3D> parsePoint3D(const QVariant& value, QString* error);
    static std::optional<MeasurementLine2D> parseLine2D(const QVariant& value, QString* error);
    static std::optional<MeasurementPlane3D> parsePlane3D(const QVariant& value, QString* error);

    // Returns the closest pair on two finite 3D segments, including degenerate segments.
    static MeasurementSegmentDistance3D closestPointsBetweenSegments(const MeasurementPoint3D& firstStart,
                                                                     const MeasurementPoint3D& firstEnd,
                                                                     const MeasurementPoint3D& secondStart,
                                                                     const MeasurementPoint3D& secondEnd);

    class PointCloudRef {
    public:
        PointCloudRef() = default;
        explicit PointCloudRef(QVariant holder) : m_holder(std::move(holder)) {}

        explicit operator bool() const {
            return m_holder.userType() == qMetaTypeId<PointCloudData>();
        }
        const PointCloudData* get() const {
            return *this ? static_cast<const PointCloudData*>(m_holder.constData()) : nullptr;
        }
        const PointCloudData& operator*() const {
            return *get();
        }
        const PointCloudData* operator->() const {
            return get();
        }

    private:
        QVariant m_holder;
    };

    static QVariant makePointCloudVariant(PointCloudData&& cloud);
    static void setPointCloud(ImageData& image, const PointCloudData& cloud);
    static void setPointCloud(ImageData& image, PointCloudData&& cloud);
    static bool hasPointCloud(const ImageData& image);
    static std::optional<PointCloudData> pointCloud(const ImageData& image, QString* error);
    static PointCloudRef pointCloudRef(const QVariant& value, QString* error = nullptr);
    static PointCloudRef pointCloudRef(const ImageData& image, QString* error = nullptr);

    // ===== 栅格点云与图像像素的对应关系（TIFF 等 2.5D 高度图） =====
    // 图像第 column 列、第 row 行的像素中心对应世界点 (originX + column·stepX,
    // originY + row·stepY)。只描述 XY 栅格，不携带高度。
    struct RasterGridFit {
        int columns = 0;      // 栅格列数（= 图像宽）
        int rows = 0;         // 栅格行数（= 图像高）
        double originX = 0.0; // 第 0 列的世界 x
        double originY = 0.0; // 第 0 行的世界 y
        double stepX = 0.0;   // 相邻列的世界间距（> 0）
        double stepY = 0.0;   // 相邻行的世界间距（> 0）

        Eigen::Vector3d world(double column, double row, double z) const;
        // 世界 (x, y) → 最近格点索引；偏离格点超过 1/4 格时返回 false。
        bool index(double x, double y, int* column, int* row) const;
    };

    // 由点云反推它与 imageSize 图像的栅格对应：要求点的 x/y 取值恰为 columns/rows 个等间距
    // 格点（即每一行、每一列至少有一个有效点），且格点数与图像宽高逐一相等；否则无解。
    static std::optional<RasterGridFit> fitRasterGrid(const PointCloudData& cloud, QSize imageSize);

    // 落在屏幕矩形内的栅格像素的轴对齐包围盒（半开区间 [x0,x1) × [y0,y1)，像素索引）；
    // 矩形内没有任何格点时无解。projectToScreen 把世界点换算到屏幕坐标。
    struct RasterPixelBounds {
        int x0 = 0;
        int y0 = 0;
        int x1 = 0;
        int y1 = 0;
        long long selectedCount = 0;
    };
    static std::optional<RasterPixelBounds>
    rasterPixelBoundsInScreenRegion(const PointCloudData& cloud, const RasterGridFit& grid,
                                    const std::function<bool(const Eigen::Vector3d&, QPointF*)>& projectToScreen,
                                    const QRectF& screenRegion);

    // 把像素坐标多边形的边界贴到栅格表面：沿周长均匀采样，每个采样点取附近最近的实际格点
    // 作为折线顶点；采样点附近没有格点（无效像素）处断开。返回若干条世界坐标折线。
    static QList<std::vector<Eigen::Vector3d>> rasterBoundaryOnSurface(const PointCloudData& cloud,
                                                                       const RasterGridFit& grid,
                                                                       const QPolygonF& pixelPolygon,
                                                                       int boundarySamples);
};

} // namespace DeepLux

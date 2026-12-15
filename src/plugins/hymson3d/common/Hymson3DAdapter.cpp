#include "Hymson3DAdapter.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <memory>

#ifdef DEEPLUX_HAS_HYMSON3D
#define HYMSON3D_DISABLE_FMT_ENUM_FALLBACK
#include "3D/KDtree.h"
#include "3D/Plane.h"
#include "3D/PointCloud.h"
#include "3D/PointCloudView.h"
#include "DefectDetection.h"
#include "Distance.h"
#include "Logger.h"
#include "PlaneDetection.h"
#endif

namespace DeepLux {
namespace Hymson3DAdapter {

namespace {

#ifdef DEEPLUX_HAS_HYMSON3D
Eigen::Vector3d deviationToHeatColor(double signedDist, double halfTolerance) {
    // Blue (-halfTol) -> Green (0) -> Red (+halfTol)
    const double scale = (halfTolerance > 1e-12) ? halfTolerance : 1.0;
    const double t = std::max(-1.0, std::min(1.0, signedDist / scale));
    if (t >= 0.0) {
        return Eigen::Vector3d(t, 1.0 - t, 0.0);
    }
    const double u = -t;
    return Eigen::Vector3d(0.0, 1.0 - u, u);
}
#endif

} // namespace

bool isHymson3DAvailable() {
#ifdef DEEPLUX_HAS_HYMSON3D
    return true;
#else
    return false;
#endif
}

void installHymsonLogBridge(std::function<void(int level, const std::string& message)> callback) {
#ifdef DEEPLUX_HAS_HYMSON3D
    if (auto* logger = hymson3d::utility::Logger::getInstance()) {
        logger->setLogCallback(std::move(callback), /*muteConsole=*/true);
    }
#else
    (void) callback;
#endif
}

PlanarDegreeResult runPlanarDegree(const PointCloudView& input, const PlanarDegreeOptions& options) {
    PlanarDegreeResult result;
#ifndef DEEPLUX_HAS_HYMSON3D
    (void) input;
    (void) options;
    result.status.ok = false;
    result.status.error = "HymsonVision3D SDK 未启用";
    return result;
#else
    if (input.empty() || input.pointCount < 3) {
        result.status.ok = false;
        result.status.error = "输入点云有效点数不足 3 个，无法计算平面度";
        return result;
    }

    try {
        // Fast zero-copy check: if all points are finite, bind input.points directly without copying.
        bool allFinite = true;
        Eigen::Vector3d centroid = Eigen::Vector3d::Zero();
        for (size_t i = 0; i < input.pointCount; ++i) {
            const Eigen::Vector3d& pt = input.points[i];
            if (!pt.allFinite()) {
                allFinite = false;
                break;
            }
            centroid += pt;
        }

        std::vector<Eigen::Vector3d> filteredPoints;
        hymson3d::geometry::PointCloudView view;
        view.raster.width = input.raster.width;
        view.raster.height = input.raster.height;
        view.raster.scale_x = input.raster.scaleX;
        view.raster.scale_y = input.raster.scaleY;
        view.raster.scale_z = input.raster.scaleZ;

        if (allFinite) {
            centroid /= static_cast<double>(input.pointCount);
            view.points = input.points;
            view.point_count = input.pointCount;
        } else {
            centroid = Eigen::Vector3d::Zero();
            filteredPoints.reserve(input.pointCount);
            for (size_t i = 0; i < input.pointCount; ++i) {
                const Eigen::Vector3d& pt = input.points[i];
                if (pt.allFinite()) {
                    filteredPoints.push_back(pt);
                    centroid += pt;
                }
            }
            if (filteredPoints.size() < 3) {
                result.status.ok = false;
                result.status.error = "过滤非有限值后有效点数不足 3 个";
                return result;
            }
            centroid /= static_cast<double>(filteredPoints.size());
            view.points = filteredPoints.data();
            view.point_count = filteredPoints.size();
        }

        hymson3d::core::PlaneDetection planeDetector;
        hymson3d::geometry::Plane::Ptr plane;
        if (options.useRansac) {
            const double distThresh = (options.ransacDistanceThreshold > 0.0) ? options.ransacDistanceThreshold : 0.01;
            const int iters = std::max(1, options.ransacIterations);
            plane = planeDetector.fit_a_plane_ransc(view, distThresh, 3, iters);
        } else {
            plane = planeDetector.fit_a_plane(view);
        }

        if (!plane) {
            result.status.ok = false;
            result.status.error = "HymsonVision3D 平面拟合返回空结果";
            return result;
        }

        const double normalNorm = plane->normal_.norm();
        if (!(normalNorm > 1e-12) || !plane->normal_.allFinite() || !std::isfinite(plane->coeff_[3])) {
            result.status.ok = false;
            result.status.error = "拟合平面退化（法向量模长为零或包含非有限值）";
            return result;
        }

        // Normalize plane equation so +z always means positive deviation
        if (plane->normal_.z() < 0.0) {
            plane->normal_ = -plane->normal_;
            plane->coeff_ = -plane->coeff_;
        }
        const Eigen::Vector3d unitNormal = plane->normal_ / normalNorm;
        const double dNormalized = plane->coeff_[3] / normalNorm;
        plane->normal_ = unitNormal;
        plane->coeff_ = Eigen::Vector4d(unitNormal.x(), unitNormal.y(), unitNormal.z(), dNormalized);

        result.planeCoeffs = {unitNormal.x(), unitNormal.y(), unitNormal.z(), dNormalized};
        const Eigen::Vector3d planeOrigin = centroid - (unitNormal.dot(centroid) + dNormalized) * unitNormal;
        const Eigen::Vector3d refAxis =
            (std::abs(unitNormal.x()) < 0.9) ? Eigen::Vector3d::UnitX() : Eigen::Vector3d::UnitY();
        const Eigen::Vector3d basisU = refAxis.cross(unitNormal).normalized();
        const Eigen::Vector3d basisV = unitNormal.cross(basisU).normalized();
        const Eigen::Vector3d p1 = planeOrigin + basisU;
        const Eigen::Vector3d p2 = planeOrigin - basisU;
        const Eigen::Vector3d p3 = planeOrigin + basisV;
        result.planeSamplePoints = {p1.x(), p1.y(), p1.z(), p2.x(), p2.y(), p2.z(), p3.x(), p3.y(), p3.z()};
        result.pointCount = static_cast<int>(view.point_count);

        const double tol = (options.toleranceThreshold > 0.0) ? options.toleranceThreshold : 0.1;
        const double halfTol = tol * 0.5;

        double maxPos = -std::numeric_limits<double>::infinity();
        double minNeg = std::numeric_limits<double>::infinity();
        double sumSq = 0.0;
        int inliers = 0;

        if (options.colorizeByDeviation) {
            if (filteredPoints.empty()) {
                result.coloredCloud.points.assign(view.points, view.points + view.point_count);
            } else {
                result.coloredCloud.points = std::move(filteredPoints);
            }
            result.coloredCloud.colors.resize(view.point_count);
        }

        for (size_t i = 0; i < view.point_count; ++i) {
            const double signedDist = hymson3d::core::feature::point_to_plane_signed_distance(view.points[i], *plane);
            if (!std::isfinite(signedDist)) {
                if (options.colorizeByDeviation) {
                    result.coloredCloud.colors[i] = Eigen::Vector3d(0.5, 0.5, 0.5);
                }
                continue;
            }
            if (signedDist > maxPos) {
                maxPos = signedDist;
            }
            if (signedDist < minNeg) {
                minNeg = signedDist;
            }
            sumSq += signedDist * signedDist;
            if (std::abs(signedDist) <= halfTol) {
                ++inliers;
            }
            if (options.colorizeByDeviation) {
                result.coloredCloud.colors[i] = deviationToHeatColor(signedDist, halfTol);
            }
        }

        if (!std::isfinite(maxPos) || !std::isfinite(minNeg)) {
            result.status.ok = false;
            result.status.error = "点到平面距离计算全部为非有限值";
            return result;
        }

        result.maxPositiveDeviation = maxPos;
        result.maxNegativeDeviation = minNeg;
        result.planarDegree = maxPos - minNeg;
        result.rmsDeviation = std::sqrt(sumSq / static_cast<double>(view.point_count));
        result.inlierCount = inliers;
        result.pass = (result.planarDegree <= tol);
        result.status.ok = true;
        return result;
    } catch (const std::exception& e) {
        result.status.ok = false;
        result.status.error = std::string("HymsonVision3D 平面度计算异常: ") + e.what();
        return result;
    } catch (...) {
        result.status.ok = false;
        result.status.error = "HymsonVision3D 平面度计算发生未知 C++ 异常";
        return result;
    }
#endif
}

DefectDetectionResult runSmoothSurfaceDefectDetection(const PointCloudView& input,
                                                      const DefectDetectionOptions& options) {
    DefectDetectionResult result;
#ifndef DEEPLUX_HAS_HYMSON3D
    (void) input;
    (void) options;
    result.status.ok = false;
    result.status.error = "HymsonVision3D SDK 未启用，缺陷检测不可用";
    return result;
#else
    if (input.empty()) {
        result.status.ok = false;
        result.status.error = "输入中未找到有效点云数据";
        return result;
    }

    try {
        auto cloud = std::make_shared<hymson3d::geometry::PointCloud>();
        cloud->points_.reserve(input.pointCount);
        const bool hasNormals = input.hasNormals();
        const bool hasColors = input.hasColors();
        const bool hasIntensities = input.hasIntensities();
        const bool hasLabels = input.hasLabels();

        hymson3d::geometry::RasterMetadata rasterMeta;
        rasterMeta.width = input.raster.width;
        rasterMeta.height = input.raster.height;
        rasterMeta.scale_x = input.raster.scaleX;
        rasterMeta.scale_y = input.raster.scaleY;
        rasterMeta.scale_z = input.raster.scaleZ;
        cloud->SetRasterMetadata(rasterMeta);

        for (size_t i = 0; i < input.pointCount; ++i) {
            if (!input.points[i].allFinite()) {
                continue;
            }
            cloud->points_.push_back(input.points[i]);
            if (hasNormals) {
                cloud->normals_.push_back(input.normals[i]);
            }
            if (hasColors) {
                cloud->colors_.push_back(input.colors[i]);
            }
            if (hasIntensities) {
                cloud->intensities_.push_back(input.intensities[i]);
            }
            if (hasLabels) {
                cloud->labels_.push_back(input.labels[i]);
            }
        }

        if (cloud->points_.empty()) {
            result.status.ok = false;
            result.status.error = "过滤非有限值后无有效点云数据";
            return result;
        }

        hymson3d::geometry::KDTreeSearchParamRadius searchParam(options.radius);

        std::vector<hymson3d::geometry::PointCloud::Ptr> defectClouds;
        hymson3d::pipeline::DefectDetection::detect_smooth_surface_dll(
            cloud, searchParam, options.normalDegree, options.curvatureThreshold, options.minDefectsSize,
            options.heightThreshold, defectClouds, options.debugMode);

        size_t totalDefectPts = 0;
        for (const auto& dc : defectClouds) {
            if (dc) {
                totalDefectPts += dc->points_.size();
            }
        }
        result.clusterCount = static_cast<int>(defectClouds.size());
        result.defectCloud.points.reserve(totalDefectPts);
        result.defectCloud.normals.reserve(totalDefectPts);
        result.defectCloud.colors.reserve(totalDefectPts);
        result.defectCloud.intensities.reserve(totalDefectPts);

        for (const auto& dc : defectClouds) {
            if (!dc) {
                continue;
            }
            result.defectCloud.points.insert(result.defectCloud.points.end(), dc->points_.begin(), dc->points_.end());
            if (dc->HasNormals()) {
                result.defectCloud.normals.insert(result.defectCloud.normals.end(), dc->normals_.begin(),
                                                  dc->normals_.end());
            }
            if (dc->HasColors()) {
                result.defectCloud.colors.insert(result.defectCloud.colors.end(), dc->colors_.begin(),
                                                 dc->colors_.end());
            }
            if (dc->HasIntensities()) {
                result.defectCloud.intensities.insert(result.defectCloud.intensities.end(), dc->intensities_.begin(),
                                                      dc->intensities_.end());
            }
        }

        result.defectCloud.labels.assign(result.defectCloud.points.size(), 1);
        result.status.ok = true;
        return result;
    } catch (const std::exception& e) {
        result.status.ok = false;
        result.status.error = std::string("HymsonVision3D 缺陷检测异常: ") + e.what();
        return result;
    } catch (...) {
        result.status.ok = false;
        result.status.error = "HymsonVision3D 缺陷检测发生未知 C++ 异常";
        return result;
    }
#endif
}

} // namespace Hymson3DAdapter
} // namespace DeepLux

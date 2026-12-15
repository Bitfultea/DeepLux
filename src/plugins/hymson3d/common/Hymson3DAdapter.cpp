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
#include "DefectDetection.h"
#include "Distance.h"
#include "Logger.h"
#include "PlaneDetection.h"
#endif

namespace DeepLux {
namespace Hymson3DAdapter {

namespace {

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

PlanarDegreeResult runPlanarDegree(const std::vector<Eigen::Vector3d>& points, const PlanarDegreeOptions& options) {
    PlanarDegreeResult result;
#ifndef DEEPLUX_HAS_HYMSON3D
    (void) points;
    (void) options;
    result.status.ok = false;
    result.status.error = "HymsonVision3D SDK 未启用";
    return result;
#else
    if (points.size() < 3) {
        result.status.ok = false;
        result.status.error = "输入点云有效点数不足 3 个，无法计算平面度";
        return result;
    }

    try {
        // Filter non-finite points defensively before passing to HymsonVision3D
        hymson3d::geometry::PointCloud cloud;
        cloud.points_.reserve(points.size());
        Eigen::Vector3d centroid = Eigen::Vector3d::Zero();
        for (const Eigen::Vector3d& pt : points) {
            if (pt.allFinite()) {
                cloud.points_.push_back(pt);
                centroid += pt;
            }
        }
        if (cloud.points_.size() < 3) {
            result.status.ok = false;
            result.status.error = "过滤非有限值后有效点数不足 3 个";
            return result;
        }
        centroid /= static_cast<double>(cloud.points_.size());

        hymson3d::core::PlaneDetection planeDetector;
        hymson3d::geometry::Plane::Ptr plane;
        if (options.useRansac) {
            const double distThresh = (options.ransacDistanceThreshold > 0.0) ? options.ransacDistanceThreshold : 0.01;
            const int iters = std::max(1, options.ransacIterations);
            plane = planeDetector.fit_a_plane_ransc(cloud, distThresh, 3, iters);
        } else {
            plane = planeDetector.fit_a_plane(cloud);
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
        result.pointCount = static_cast<int>(cloud.points_.size());

        const double tol = (options.toleranceThreshold > 0.0) ? options.toleranceThreshold : 0.1;
        const double halfTol = tol * 0.5;

        double maxPos = -std::numeric_limits<double>::infinity();
        double minNeg = std::numeric_limits<double>::infinity();
        double sumSq = 0.0;
        int inliers = 0;

        if (options.colorizeByDeviation) {
            result.coloredCloud.points = cloud.points_;
            result.coloredCloud.colors.resize(cloud.points_.size());
        }

        for (size_t i = 0; i < cloud.points_.size(); ++i) {
            const double signedDist = hymson3d::core::feature::point_to_plane_signed_distance(cloud.points_[i], *plane);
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
        result.rmsDeviation = std::sqrt(sumSq / static_cast<double>(cloud.points_.size()));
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

DefectDetectionResult runSmoothSurfaceDefectDetection(const HymsonPointCloudBuffer& input,
                                                      const DefectDetectionOptions& options) {
    DefectDetectionResult result;
#ifndef DEEPLUX_HAS_HYMSON3D
    (void) input;
    (void) options;
    result.status.ok = false;
    result.status.error = "HymsonVision3D SDK 未启用，缺陷检测不可用";
    return result;
#else
    if (input.points.empty()) {
        result.status.ok = false;
        result.status.error = "输入中未找到有效点云数据";
        return result;
    }

    try {
        auto cloud = std::make_shared<hymson3d::geometry::PointCloud>();
        cloud->points_.reserve(input.points.size());
        const bool hasNormals = (input.normals.size() == input.points.size());
        const bool hasColors = (input.colors.size() == input.points.size());
        const bool hasIntensities = (input.intensities.size() == input.points.size());
        const bool hasLabels = (input.labels.size() == input.points.size());

        for (size_t i = 0; i < input.points.size(); ++i) {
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

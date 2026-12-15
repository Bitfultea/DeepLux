#include "FreeformSurfacePlugin.h"

#include "common/Logger.h"
#include "core/geometry/MeasurementData.h"

#include <Eigen/Eigenvalues>
#include <QWidget>
#include <algorithm>
#include <array>
#include <cmath>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/opencv.hpp>
#endif

namespace DeepLux {

FreeformSurfacePlugin::FreeformSurfacePlugin(QObject* parent) : ModuleBase(parent) {}

FreeformSurfacePlugin::~FreeformSurfacePlugin() {}

bool FreeformSurfacePlugin::initialize() {
    if (!ModuleBase::initialize()) {
        return false;
    }
    qDebug() << "FreeformSurfacePlugin initialized";
    return true;
}

void FreeformSurfacePlugin::shutdown() {
#ifdef DEEPLUX_HAS_OPENCV
    m_pointCloud.release();
#endif
    ModuleBase::shutdown();
}

bool FreeformSurfacePlugin::process(const ImageData& input, ImageData& output) {
    output = input;

    // P0-2: 每次执行先重置结果，避免点数不足/拟合失败时沿用上次结果
    m_pointCount = 0;
    m_surfaceArea = 0;
    m_surfaceRoughness = 0;

#ifdef DEEPLUX_HAS_OPENCV
    // 优先通过 MeasurementData::pointCloudRef 零拷贝读取点云
    std::vector<Eigen::Vector3d> fallbackPoints;
    const std::vector<Eigen::Vector3d>* pointsPtr = nullptr;

    QString cloudError;
    const auto cloudData = MeasurementData::pointCloudRef(input, &cloudError);
    if (cloudData) {
        pointsPtr = &cloudData->points;
    } else {
        QVariant pointsVar = input.data("point_cloud");
        if (pointsVar.isValid()) {
            const QList<QVariant> pointsList = pointsVar.toList();
            fallbackPoints.reserve(static_cast<size_t>(pointsList.size()));
            for (const QVariant& v : pointsList) {
                const QList<QVariant> pt = v.toList();
                if (pt.size() >= 3) {
                    fallbackPoints.emplace_back(pt[0].toDouble(), pt[1].toDouble(), pt[2].toDouble());
                }
            }
        }
        pointsPtr = &fallbackPoints;
    }

    if (!pointsPtr || pointsPtr->empty()) {
        emit errorOccurred(tr("未提供点云数据"));
        return false;
    }

    const std::vector<Eigen::Vector3d>& points = *pointsPtr;
    m_pointCount = static_cast<int>(points.size());

    if (points.size() >= 3) {
        // 拟合平面 ax + by + cz + d = 0（O(N) 3x3 协方差特征分解，无 Nx3 大矩阵分配）
        Eigen::Vector4d planeCoeffs;
        double roughness = 0.0;
        if (fitPlaneToPoints(points, planeCoeffs, &roughness)) {
            m_surfaceRoughness = roughness;
            computeProjectedArea(points, planeCoeffs.head<3>());
        } else {
            m_surfaceArea = 0;
            m_surfaceRoughness = 0;
        }
    }

    output.setData("point_count", m_pointCount);
    output.setData("surface_area", m_surfaceArea);
    output.setData("surface_roughness", m_surfaceRoughness);

    QString result = QString("自由曲面: 点数=%1, 面积=%2, 粗糙度=%3")
                         .arg(m_pointCount)
                         .arg(m_surfaceArea, 0, 'f', 2)
                         .arg(m_surfaceRoughness, 0, 'f', 4);
    Logger::instance().debug(result, "FreeformSurface");

    return true;
#else
    Q_UNUSED(input);
    emit errorOccurred(tr("OpenCV未启用"));
    return false;
#endif
}

bool FreeformSurfacePlugin::fitPlaneToPoints(const std::vector<Eigen::Vector3d>& points, Eigen::Vector4d& planeCoeffs,
                                             double* outRoughness) {
    if (points.size() < 3)
        return false;

    Eigen::Vector3d centroid = Eigen::Vector3d::Zero();
    for (const Eigen::Vector3d& p : points) {
        centroid += p;
    }
    const double n = static_cast<double>(points.size());
    centroid /= n;

    Eigen::Matrix3d cov = Eigen::Matrix3d::Zero();
    for (const Eigen::Vector3d& p : points) {
        const Eigen::Vector3d d = p - centroid;
        cov.noalias() += d * d.transpose();
    }

    const Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> solver(cov);
    if (solver.info() != Eigen::Success)
        return false;

    const Eigen::Vector3d normal = solver.eigenvectors().col(0);
    const double normLen = normal.norm();
    if (!normal.allFinite() || normLen < 1e-10)
        return false;

    const Eigen::Vector3d unitNormal = normal / normLen;
    planeCoeffs.head<3>() = unitNormal;
    planeCoeffs[3] = -unitNormal.dot(centroid);
    if (outRoughness) {
        *outRoughness = std::sqrt(std::max(0.0, solver.eigenvalues()[0]) / n);
    }
    return true;
}

void FreeformSurfacePlugin::computeProjectedArea(const std::vector<Eigen::Vector3d>& points,
                                                 const Eigen::Vector3d& normal) {
#ifdef DEEPLUX_HAS_OPENCV
    const double normLen = normal.norm();
    if (normLen < 1e-10 || points.size() < 3) {
        m_surfaceArea = 0;
        return;
    }

    const Eigen::Vector3d unitNormal = normal / normLen;
    const Eigen::Vector3d ref =
        (std::abs(unitNormal.x()) < 0.9) ? Eigen::Vector3d(1.0, 0.0, 0.0) : Eigen::Vector3d(0.0, 1.0, 0.0);
    Eigen::Vector3d uAxis = unitNormal.cross(ref);
    const double uLen = uAxis.norm();
    if (uLen < 1e-10) {
        m_surfaceArea = 0;
        return;
    }
    uAxis /= uLen;
    const Eigen::Vector3d vAxis = unitNormal.cross(uAxis);

    std::vector<cv::Point2f> projected2D;
    projected2D.reserve(points.size());
    size_t minUIdx = 0;
    size_t maxUIdx = 0;
    size_t minVIdx = 0;
    size_t maxVIdx = 0;
    for (size_t i = 0; i < points.size(); ++i) {
        const Eigen::Vector3d& p = points[i];
        const float u = static_cast<float>(p.dot(uAxis));
        const float v = static_cast<float>(p.dot(vAxis));
        projected2D.emplace_back(u, v);
        if (u < projected2D[minUIdx].x)
            minUIdx = i;
        if (u > projected2D[maxUIdx].x)
            maxUIdx = i;
        if (v < projected2D[minVIdx].y)
            minVIdx = i;
        if (v > projected2D[maxVIdx].y)
            maxVIdx = i;
    }

    // Akl-Toussaint 四极点四边形内点剔除：大点云仅保留四边形之外的点送入 convexHull
    const std::vector<cv::Point2f>* hullInput = &projected2D;
    std::vector<cv::Point2f> filtered2D;
    if (projected2D.size() > 64) {
        const std::array<cv::Point2f, 4> rawQuad{projected2D[minUIdx], projected2D[minVIdx], projected2D[maxUIdx],
                                                 projected2D[maxVIdx]};
        std::vector<cv::Point2f> quad;
        quad.reserve(4);
        for (const cv::Point2f& q : rawQuad) {
            bool dup = false;
            for (const cv::Point2f& existing : quad) {
                if (std::abs(existing.x - q.x) <= 1e-7f && std::abs(existing.y - q.y) <= 1e-7f) {
                    dup = true;
                    break;
                }
            }
            if (!dup)
                quad.push_back(q);
        }
        if (quad.size() >= 3) {
            bool strictlyConvex = true;
            for (size_t e = 0; e < quad.size(); ++e) {
                const cv::Point2f& a = quad[e];
                const cv::Point2f& b = quad[(e + 1) % quad.size()];
                const cv::Point2f& c = quad[(e + 2) % quad.size()];
                const double cross =
                    static_cast<double>(b.x - a.x) * (c.y - a.y) - static_cast<double>(b.y - a.y) * (c.x - a.x);
                if (cross <= 1e-12) {
                    strictlyConvex = false;
                    break;
                }
            }
            if (strictlyConvex) {
                filtered2D.reserve(projected2D.size() / 4 + 16);
                for (const cv::Point2f& p : projected2D) {
                    bool inside = true;
                    for (size_t e = 0; e < quad.size(); ++e) {
                        const cv::Point2f& a = quad[e];
                        const cv::Point2f& b = quad[(e + 1) % quad.size()];
                        const double cross =
                            static_cast<double>(b.x - a.x) * (p.y - a.y) - static_cast<double>(b.y - a.y) * (p.x - a.x);
                        if (cross <= 0.0) {
                            inside = false;
                            break;
                        }
                    }
                    if (!inside)
                        filtered2D.push_back(p);
                }
                if (filtered2D.size() >= 3)
                    hullInput = &filtered2D;
            }
        }
    }

    std::vector<int> hullIndices;
    cv::convexHull(*hullInput, hullIndices);
    if (hullIndices.size() >= 3) {
        std::vector<cv::Point2f> hullPoints;
        hullPoints.reserve(hullIndices.size());
        for (int idx : hullIndices) {
            hullPoints.push_back((*hullInput)[static_cast<size_t>(idx)]);
        }
        m_surfaceArea = static_cast<float>(cv::contourArea(hullPoints));
    } else {
        m_surfaceArea = 0;
    }
#else
    Q_UNUSED(points);
    Q_UNUSED(normal);
    m_surfaceArea = 0;
#endif
}

bool FreeformSurfacePlugin::doValidateParams(const QJsonObject& params, QString& error) const {
    if (params.contains(QStringLiteral("samplingInterval"))) {
        error = tr("samplingInterval 已停用；FreeformSurface 使用全部输入点");
        return false;
    }
    error.clear();
    return true;
}

QWidget* FreeformSurfacePlugin::createConfigWidget() {
    return new QWidget();
}

IModule* FreeformSurfacePlugin::cloneImpl() const {
    FreeformSurfacePlugin* clone = new FreeformSurfacePlugin();
    return clone;
}

} // namespace DeepLux

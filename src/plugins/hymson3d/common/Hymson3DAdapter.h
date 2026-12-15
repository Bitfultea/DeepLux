#pragma once

#include <Eigen/Core>
#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace DeepLux {
namespace Hymson3DAdapter {

struct HymsonStatus {
    bool ok = false;
    std::string error;
};

struct RasterMetadata {
    size_t width = 0;
    size_t height = 0;
    double scaleX = 1.0;
    double scaleY = 1.0;
    double scaleZ = 1.0;
};

struct PointCloudView {
    const Eigen::Vector3d* points = nullptr;
    size_t pointCount = 0;

    const Eigen::Vector3d* normals = nullptr;
    size_t normalCount = 0;

    const Eigen::Vector3d* colors = nullptr;
    size_t colorCount = 0;

    const float* intensities = nullptr;
    size_t intensityCount = 0;

    const int* labels = nullptr;
    size_t labelCount = 0;

    RasterMetadata raster;

    bool empty() const {
        return points == nullptr || pointCount == 0;
    }
    bool hasNormals() const {
        return normals != nullptr && pointCount > 0 && normalCount == pointCount;
    }
    bool hasColors() const {
        return colors != nullptr && pointCount > 0 && colorCount == pointCount;
    }
    bool hasIntensities() const {
        return intensities != nullptr && pointCount > 0 && intensityCount == pointCount;
    }
    bool hasLabels() const {
        return labels != nullptr && pointCount > 0 && labelCount == pointCount;
    }
};

struct HymsonPointCloudBuffer {
    std::vector<Eigen::Vector3d> points;
    std::vector<Eigen::Vector3d> normals;
    std::vector<Eigen::Vector3d> colors;
    std::vector<float> intensities;
    std::vector<int> labels;
};

struct PlanarDegreeOptions {
    double toleranceThreshold = 0.1;
    bool useRansac = false;
    double ransacDistanceThreshold = 0.01;
    int ransacIterations = 100;
    bool colorizeByDeviation = true;
};

struct PlanarDegreeResult {
    HymsonStatus status;
    double planarDegree = 0.0;
    double maxPositiveDeviation = 0.0;
    double maxNegativeDeviation = 0.0;
    double rmsDeviation = 0.0;
    std::array<double, 4> planeCoeffs{0.0, 0.0, 1.0, 0.0};
    // Three non-collinear points on the fitted plane (DeepLux Plane3D payload format)
    std::array<double, 9> planeSamplePoints{1.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 1.0, 0.0};
    bool pass = false;
    int pointCount = 0;
    int inlierCount = 0;
    HymsonPointCloudBuffer coloredCloud;
};

struct DefectDetectionOptions {
    float normalDegree = 30.0f;
    float curvatureThreshold = 0.02f;
    float heightThreshold = 0.0f;
    float radius = 0.08f;
    int minDefectsSize = 500;
    bool debugMode = false;
};

struct DefectDetectionResult {
    HymsonStatus status;
    HymsonPointCloudBuffer defectCloud;
    int clusterCount = 0;
};

bool isHymson3DAvailable();

// Bridges internal HymsonVision3D logs to the host application logger.
// Level matches spdlog levels: 0=trace, 1=debug, 2=info, 3=warn, 4=err, 5=critical.
void installHymsonLogBridge(std::function<void(int level, const std::string& message)> callback);

PlanarDegreeResult runPlanarDegree(const PointCloudView& input, const PlanarDegreeOptions& options);

DefectDetectionResult runSmoothSurfaceDefectDetection(const PointCloudView& input,
                                                      const DefectDetectionOptions& options);

} // namespace Hymson3DAdapter
} // namespace DeepLux

#pragma once

#include <Eigen/Core>
#include <array>
#include <functional>
#include <string>
#include <vector>

namespace DeepLux {
namespace Hymson3DAdapter {

struct HymsonStatus {
    bool ok = false;
    std::string error;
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

PlanarDegreeResult runPlanarDegree(const std::vector<Eigen::Vector3d>& points, const PlanarDegreeOptions& options);

DefectDetectionResult runSmoothSurfaceDefectDetection(const HymsonPointCloudBuffer& input,
                                                      const DefectDetectionOptions& options);

} // namespace Hymson3DAdapter
} // namespace DeepLux

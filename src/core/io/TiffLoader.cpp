#include "TiffLoader.h"

#include <QDebug>
#include <QString>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <type_traits>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/opencv.hpp>
#endif

namespace DeepLux {

#ifdef DEEPLUX_HAS_OPENCV
namespace {

bool validateConfig(const TiffLoader::Config& config, QString& errorMsg) {
    if (!std::isfinite(config.scaleX) || !std::isfinite(config.scaleY) || !std::isfinite(config.scaleZ) ||
        !std::isfinite(config.offsetZ)) {
        errorMsg = "TIFF scale and offset values must be finite";
        return false;
    }
    if (config.validMin && config.validMax && *config.validMin > *config.validMax) {
        errorMsg = "TIFF valid minimum must not exceed valid maximum";
        return false;
    }
    // 阶7 批3复核四轮（P2-3）：显式哨兵/有效范围必须有限——invalidValue=NaN 会
    // 关闭自动检测且后续所有比较恒假，统一在读取图像前失败关闭
    if (config.invalidValue && !std::isfinite(*config.invalidValue)) {
        errorMsg = "TIFF explicit invalid value must be finite";
        return false;
    }
    if (config.validMin && !std::isfinite(*config.validMin)) {
        errorMsg = "TIFF valid minimum must be finite";
        return false;
    }
    if (config.validMax && !std::isfinite(*config.validMax)) {
        errorMsg = "TIFF valid maximum must be finite";
        return false;
    }
    // 阶7 批3复核五轮（P2-2）：间隙下限为启发式可调参数，必须为非负有限数
    if (!std::isfinite(config.noDataMinGap) || config.noDataMinGap < 0.0) {
        errorMsg = "TIFF noDataMinGap must be a finite non-negative number";
        return false;
    }
    return true;
}

bool isSupportedDepth(int depth) {
    switch (depth) {
    case CV_8U:
    case CV_8S:
    case CV_16U:
    case CV_16S:
    case CV_32S:
    case CV_32F:
    case CV_64F:
        return true;
    default:
        return false;
    }
}

template <typename T>
TiffLoader::NoDataResult detectRepeatedExtremeNoDataImpl(const cv::Mat& image, double minGapFloor) {
    TiffLoader::NoDataResult result;

    double minimum = std::numeric_limits<double>::infinity();
    double secondMinimum = std::numeric_limits<double>::infinity();
    double maximum = -std::numeric_limits<double>::infinity();
    double secondMaximum = -std::numeric_limits<double>::infinity();
    qint64 finiteCount = 0;
    qint64 minimumCount = 0;
    qint64 maximumCount = 0;

    for (int y = 0; y < image.rows; ++y) {
        const T* row = image.ptr<T>(y);
        for (int x = 0; x < image.cols; ++x) {
            const double value = static_cast<double>(row[x]);
            if (!std::isfinite(value)) {
                continue;
            }
            ++finiteCount;
            if (value < minimum) {
                if (std::isfinite(minimum)) {
                    secondMinimum = minimum;
                }
                minimum = value;
                minimumCount = 1;
            } else if (value == minimum) {
                ++minimumCount;
            } else if (value < secondMinimum) {
                secondMinimum = value;
            }

            if (value > maximum) {
                if (std::isfinite(maximum)) {
                    secondMaximum = maximum;
                }
                maximum = value;
                maximumCount = 1;
            } else if (value == maximum) {
                ++maximumCount;
            } else if (value > secondMaximum) {
                secondMaximum = value;
            }
        }
    }

    if (finiteCount < 3 || minimum == maximum) {
        return result;
    }

    // 阶7 批3复核三轮（P1-1）：两侧独立评估；四轮/五轮：重复率 + 间隙阈值 + 歧义上报
    const double repeatedThreshold = std::max(16.0, static_cast<double>(finiteCount) * 0.05);
    const double interiorRange =
        (std::isfinite(secondMinimum) && std::isfinite(secondMaximum) && secondMaximum > secondMinimum)
            ? (secondMaximum - secondMinimum)
            : 0.0;
    const double gapThreshold = std::max(interiorRange * 100.0, minGapFloor);
    const auto sentinelLike = [&](double extreme, qint64 count, double nearestInterior) {
        if (count < repeatedThreshold) {
            return false;
        }
        if (!std::isfinite(nearestInterior)) {
            return false; // 除候选极值外无其他值，无法建立分离判据
        }
        return std::abs(nearestInterior - extreme) > gapThreshold;
    };
    const bool minimumIsNoData = sentinelLike(minimum, minimumCount, secondMinimum);
    const bool maximumIsNoData = sentinelLike(maximum, maximumCount, secondMaximum);

    if (minimumIsNoData && maximumIsNoData) {
        result.status = TiffLoader::NoDataStatus::Ambiguous;
        return result;
    }
    if (minimumIsNoData == maximumIsNoData) {
        return result;
    }
    result.status = TiffLoader::NoDataStatus::Found;
    result.value = minimumIsNoData ? minimum : maximum;
    return result;
}

TiffLoader::NoDataResult detectRepeatedExtremeNoData(const cv::Mat& image, double minGapFloor) {
    if (image.channels() != 1) {
        return TiffLoader::NoDataResult{};
    }
    if (image.depth() == CV_32F) {
        return detectRepeatedExtremeNoDataImpl<float>(image, minGapFloor);
    }
    if (image.depth() == CV_64F) {
        return detectRepeatedExtremeNoDataImpl<double>(image, minGapFloor);
    }
    return TiffLoader::NoDataResult{};
}

template <typename T>
void extractSingleChannel(const cv::Mat& img, int step, const TiffLoader::Config& config,
                          const std::optional<double>& invalidValue, PointCloudData& outData, qint64& rejectedCount) {
    const double scaleX = config.scaleX;
    const double scaleY = config.scaleY;
    const double scaleZ = config.scaleZ;
    const double offsetZ = config.offsetZ;
    const bool hasInvalid = invalidValue.has_value();
    const double invalid = hasInvalid ? *invalidValue : 0.0;
    const bool hasMin = config.validMin.has_value();
    const double minZ = hasMin ? *config.validMin : 0.0;
    const bool hasMax = config.validMax.has_value();
    const double maxZ = hasMax ? *config.validMax : 0.0;

    for (int y = 0; y < img.rows; y += step) {
        const T* row = img.ptr<T>(y);
        const double worldY = y * scaleY;
        for (int x = 0; x < img.cols; x += step) {
            const double z = static_cast<double>(row[x]);
            if constexpr (std::is_floating_point_v<T>) {
                if (!std::isfinite(z)) {
                    ++rejectedCount;
                    continue;
                }
            }
            if ((hasInvalid && z == invalid) || (hasMin && z < minZ) || (hasMax && z > maxZ)) {
                ++rejectedCount;
                continue;
            }
            outData.points.emplace_back(x * scaleX, worldY, z * scaleZ + offsetZ);
        }
    }
}

template <typename T, int ColorMaxInvScaleTag>
void extractColorChannels(const cv::Mat& img, int step, int channels, const TiffLoader::Config& config,
                          const std::optional<double>& invalidValue, PointCloudData& outData, qint64& rejectedCount) {
    const double scaleX = config.scaleX;
    const double scaleY = config.scaleY;
    const double scaleZ = config.scaleZ;
    const double offsetZ = config.offsetZ;
    const bool hasInvalid = invalidValue.has_value();
    const double invalid = hasInvalid ? *invalidValue : 0.0;
    const bool hasMin = config.validMin.has_value();
    const double minZ = hasMin ? *config.validMin : 0.0;
    const bool hasMax = config.validMax.has_value();
    const double maxZ = hasMax ? *config.validMax : 0.0;

    double colorInv = 1.0;
    if constexpr (ColorMaxInvScaleTag == 255) {
        colorInv = 1.0 / 255.0;
    } else if constexpr (ColorMaxInvScaleTag == 65535) {
        colorInv = 1.0 / 65535.0;
    }

    for (int y = 0; y < img.rows; y += step) {
        const T* row = img.ptr<T>(y);
        const double worldY = y * scaleY;
        for (int x = 0; x < img.cols; x += step) {
            const int offset = x * channels;
            const double b = static_cast<double>(row[offset]);
            const double g = static_cast<double>(row[offset + 1]);
            const double r = static_cast<double>(row[offset + 2]);
            const double z = 0.299 * r + 0.587 * g + 0.114 * b;

            if (!std::isfinite(z) || (hasInvalid && z == invalid) || (hasMin && z < minZ) || (hasMax && z > maxZ)) {
                ++rejectedCount;
                continue;
            }

            outData.points.emplace_back(x * scaleX, worldY, z * scaleZ + offsetZ);
            outData.colors.emplace_back(std::clamp(r * colorInv, 0.0, 1.0), std::clamp(g * colorInv, 0.0, 1.0),
                                        std::clamp(b * colorInv, 0.0, 1.0));
        }
    }
}

} // namespace
#endif

bool TiffLoader::fromMat(const cv::Mat& img, PointCloudData& outData, QString& errorMsg, const Config& config,
                         const QString& sourceLabel) {
#ifdef DEEPLUX_HAS_OPENCV
    errorMsg.clear();
    if (!validateConfig(config, errorMsg)) {
        return false;
    }
    if (img.empty()) {
        errorMsg = sourceLabel.isEmpty() ? QStringLiteral("Cannot extract point cloud from empty image")
                                         : QString("Cannot open TIFF file: %1").arg(sourceLabel);
        return false;
    }

    const int channels = img.channels();
    const int depth = img.depth();
    const int step = qMax(1, config.step);

    if (channels != 1 && channels < 3) {
        errorMsg = QString("Unsupported TIFF channel count: %1").arg(channels);
        return false;
    }
    if (channels == 1 && !isSupportedDepth(depth)) {
        errorMsg = QString("Unsupported TIFF pixel depth: %1").arg(depth);
        return false;
    }
    if (channels >= 3 && depth != CV_8U && depth != CV_16U && depth != CV_32F && depth != CV_64F) {
        errorMsg = QString("Unsupported TIFF pixel depth: %1").arg(depth);
        return false;
    }

    std::optional<double> invalidValue = config.invalidValue;
    // 阶7 批3复核三轮（P2-5）：显式哨兵按源图存储精度量化
    if (invalidValue) {
        if (depth == CV_32F) {
            invalidValue = static_cast<double>(static_cast<float>(*invalidValue));
        } else if (depth != CV_64F) {
            invalidValue = std::nearbyint(*invalidValue);
        }
    }
    if (!invalidValue && !config.validMin && !config.validMax && config.autoDetectNoData) {
        const NoDataResult detected = detectRepeatedExtremeNoData(img, config.noDataMinGap);
        if (detected.status == NoDataStatus::Ambiguous) {
            errorMsg = "Ambiguous NoData: both extremes satisfy the sentinel criteria; "
                       "set Config.invalidValue explicitly";
            return false;
        }
        if (detected.status == NoDataStatus::Found) {
            invalidValue = detected.value;
        }
    }

    outData.clear();
    const size_t totalPixels =
        static_cast<size_t>((img.rows + step - 1) / step) * static_cast<size_t>((img.cols + step - 1) / step);
    outData.points.reserve(totalPixels);
    if (channels >= 3) {
        outData.colors.reserve(totalPixels);
    }

    qint64 rejectedCount = 0;
    if (channels == 1) {
        switch (depth) {
        case CV_8U:
            extractSingleChannel<uchar>(img, step, config, invalidValue, outData, rejectedCount);
            break;
        case CV_8S:
            extractSingleChannel<signed char>(img, step, config, invalidValue, outData, rejectedCount);
            break;
        case CV_16U:
            extractSingleChannel<ushort>(img, step, config, invalidValue, outData, rejectedCount);
            break;
        case CV_16S:
            extractSingleChannel<short>(img, step, config, invalidValue, outData, rejectedCount);
            break;
        case CV_32S:
            extractSingleChannel<int>(img, step, config, invalidValue, outData, rejectedCount);
            break;
        case CV_32F:
            extractSingleChannel<float>(img, step, config, invalidValue, outData, rejectedCount);
            break;
        case CV_64F:
            extractSingleChannel<double>(img, step, config, invalidValue, outData, rejectedCount);
            break;
        }
    } else {
        switch (depth) {
        case CV_8U:
            extractColorChannels<uchar, 255>(img, step, channels, config, invalidValue, outData, rejectedCount);
            break;
        case CV_16U:
            extractColorChannels<ushort, 65535>(img, step, channels, config, invalidValue, outData, rejectedCount);
            break;
        case CV_32F:
            extractColorChannels<float, 1>(img, step, channels, config, invalidValue, outData, rejectedCount);
            break;
        case CV_64F:
            extractColorChannels<double, 1>(img, step, channels, config, invalidValue, outData, rejectedCount);
            break;
        }
    }

    qDebug() << "TiffLoader: loaded" << outData.points.size() << "points from"
             << (sourceLabel.isEmpty() ? QStringLiteral("<mat>") : sourceLabel) << "rejected" << rejectedCount
             << "auto/explicit no-data" << (invalidValue ? QString::number(*invalidValue, 'g', 12) : QString("none"));

    if (outData.points.empty()) {
        errorMsg = "TIFF contains no valid height samples";
        return false;
    }

    return true;
#else
    Q_UNUSED(img);
    Q_UNUSED(outData);
    Q_UNUSED(config);
    Q_UNUSED(sourceLabel);
    errorMsg = "OpenCV not available (DEEPLUX_HAS_OPENCV not defined)";
    return false;
#endif
}

bool TiffLoader::load(const QString& filePath, PointCloudData& outData, QString& errorMsg, const Config& config) {
#ifdef DEEPLUX_HAS_OPENCV
    errorMsg.clear();
    if (!validateConfig(config, errorMsg)) {
        return false;
    }

    cv::Mat img = cv::imread(filePath.toStdString(), cv::IMREAD_UNCHANGED);
    if (img.empty()) {
        errorMsg = QString("Cannot open TIFF file: %1").arg(filePath);
        return false;
    }
    return fromMat(img, outData, errorMsg, config, filePath);
#else
    Q_UNUSED(filePath);
    Q_UNUSED(outData);
    Q_UNUSED(config);
    errorMsg = "OpenCV not available (DEEPLUX_HAS_OPENCV not defined)";
    return false;
#endif
}

TiffLoader::NoDataResult TiffLoader::detectNoData(const cv::Mat& image, double minGapFloor) {
    // 阶7 批3复核六轮（P2-2）：非法阈值上报 InvalidConfig，不与"未检出"混淆
    if (!std::isfinite(minGapFloor) || minGapFloor < 0.0) {
        NoDataResult invalid;
        invalid.status = NoDataStatus::InvalidConfig;
        return invalid;
    }
#ifdef DEEPLUX_HAS_OPENCV
    return detectRepeatedExtremeNoData(image, minGapFloor);
#else
    Q_UNUSED(image);
    return NoDataResult{};
#endif
}

} // namespace DeepLux

#pragma once

#include "../display/DisplayData.h"
#include "../platform/Platform.h"

#include <QImage>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QRect>
#include <QString>

namespace DeepLux {

class DEEPLUX_API VisualTuningHelpers {
public:
    struct SweepCell {
        QString label;
        QString metricsText;
        QImage image;
        bool ok = true;
    };

    /// Parse optional [x, y, w, h] JSON array into QRect.
    /// Returns true if val is undefined/null (leaves outRect empty/invalid) OR valid 4-int array with w>0, h>0.
    /// Returns false and sets outError on malformed shape.
    static bool parseCropRect(const QJsonValue& val, QRect* outRect, QString* outError = nullptr);

    /// Crop image (if cropRect is valid) and optionally draw pixel coordinate grid + ticks in ORIGINAL image
    /// coordinates.
    /// Returns null QImage if src is null or cropRect does not intersect src.rect().
    static QImage applyCropAndGrid(const QImage& src, const QRect& cropRect, bool annotateGrid, int gridStepPx = 0,
                                   QRect* outAppliedCrop = nullptr);

    /// Compose side-by-side Before | After comparison image (with optional 3rd Diff panel if includeDiffHighlight
    /// && same size).
    /// Returns null QImage if both inputs are null.
    static QImage composeBeforeAfterComparison(const QImage& beforeImg, const QImage& afterImg,
                                               const QString& beforeLabel, const QString& afterLabel,
                                               bool includeDiffHighlight = false);

    /// Compose 2x2 point-cloud multi-view: TopZ, FrontY, SideX (via PointCloudProjection::project) + Z-stats
    /// summary card.
    static QImage composePointCloudMultiView(const PointCloudData& cloud, int cellW = 480, int cellH = 360,
                                             QString* outErrorCode = nullptr, QString* outErrorText = nullptr);

    /// Compose 2..6 candidate sweep cells into a labeled Contact Sheet grid (2x1, 2x2, or 3x2).
    static QImage composeParameterSweepSheet(const QList<SweepCell>& cells, const QString& headerTitle, int cellW = 420,
                                             int cellH = 320);

    /// Analyze 2D image luminance/histogram/Otsu/gradient/nonZeroRatio/RGB stats inside roi (empty roi = full
    /// image).
    static QJsonObject analyzeImageRegionStats(const QImage& image, const QRect& roi = QRect());

    /// Analyze 3D point cloud bounds, finite count, Z quantiles (p1..p99), outlierRatio, and 10-bin Z histogram.
    static QJsonObject analyzePointCloudStats(const PointCloudData& cloud);

    /// Declarative family-based visual tuning hints for a plugin name and category.
    static QJsonObject tuningHintsForPlugin(const QString& pluginName, const QString& category);
};

} // namespace DeepLux
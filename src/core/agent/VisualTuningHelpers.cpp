#include "VisualTuningHelpers.h"

#include "PointCloudProjection.h"

#include <QFont>
#include <QJsonArray>
#include <QPainter>
#include <QPen>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

namespace DeepLux {
namespace {

// Shared palette
const QColor kBgColor(30, 41, 59);      // #1E293B
const QColor kBorderColor(71, 85, 105); // #475569
const QColor kOkColor(34, 197, 94);     // #22C55E
const QColor kFailColor(239, 68, 68);   // #EF4444
const QColor kDimTextColor(148, 163, 184);

/// Draw text on a dark translucent pill so it stays readable on bright and dark images alike.
void drawPillLabel(QPainter& p, const QString& text, int x, int y, bool bold = false) {
    p.save();
    QFont font = p.font();
    font.setBold(bold);
    font.setPixelSize(bold ? 12 : 11);
    p.setFont(font);
    QRect box = p.fontMetrics().boundingRect(text).adjusted(-3, -2, 3, 2);
    box.moveTo(x, y);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 150));
    p.drawRect(box);
    p.setPen(QColor(255, 255, 255));
    p.drawText(box, Qt::AlignCenter, text);
    p.restore();
}

/// Scale an image to fit maxW x maxH preserving aspect ratio. Null in → null out.
QImage fitImage(const QImage& img, int maxW, int maxH) {
    if (img.isNull()) {
        return {};
    }
    if (img.width() <= maxW && img.height() <= maxH) {
        return img;
    }
    return img.scaled(maxW, maxH, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

/// Gray "N/A" placeholder panel.
QImage makePlaceholder(int w, int h) {
    w = qMax(1, w);
    h = qMax(1, h);
    QImage ph(w, h, QImage::Format_ARGB32);
    ph.fill(QColor(51, 65, 85)); // slate gray
    QPainter p(&ph);
    p.setPen(Qt::white);
    QFont font = p.font();
    font.setBold(true);
    font.setPixelSize(qMax(14, h / 8));
    p.setFont(font);
    p.drawText(ph.rect(), Qt::AlignCenter, QStringLiteral("N/A"));
    p.end();
    return ph;
}

/// Exact quantile from a sorted vector by fractional position (nearest-rank via rounding).
double sortedQuantile(const std::vector<double>& sorted, double frac) {
    if (sorted.empty()) {
        return 0.0;
    }
    const size_t idx = static_cast<size_t>(std::lround(frac * static_cast<double>(sorted.size() - 1)));
    return sorted[std::min(idx, sorted.size() - 1)];
}

using SymptomPair = std::pair<QString, QString>;

} // namespace

bool VisualTuningHelpers::parseCropRect(const QJsonValue& val, QRect* outRect, QString* outError) {
    if (!outRect) {
        return false;
    }
    if (val.isUndefined() || val.isNull()) {
        *outRect = QRect();
        return true;
    }
    if (!val.isArray()) {
        if (outError) {
            *outError = QStringLiteral("cropRect must be a JSON array [x, y, w, h]");
        }
        return false;
    }
    const QJsonArray arr = val.toArray();
    if (arr.size() != 4) {
        if (outError) {
            *outError = QStringLiteral("cropRect must have exactly 4 elements [x, y, w, h]");
        }
        return false;
    }
    double nums[4] = {0.0, 0.0, 0.0, 0.0};
    for (int i = 0; i < 4; ++i) {
        const QJsonValue& v = arr.at(i);
        if (!v.isDouble()) {
            if (outError) {
                *outError = QStringLiteral("cropRect element %1 must be a number").arg(i);
            }
            return false;
        }
        const double d = v.toDouble();
        if (!std::isfinite(d)) {
            if (outError) {
                *outError = QStringLiteral("cropRect element %1 must be finite").arg(i);
            }
            return false;
        }
        if (std::floor(d) != d) {
            if (outError) {
                *outError = QStringLiteral("cropRect element %1 must be an integer").arg(i);
            }
            return false;
        }
        nums[i] = d;
    }
    if (nums[2] <= 0.0 || nums[3] <= 0.0) {
        if (outError) {
            *outError = QStringLiteral("cropRect width and height must be > 0");
        }
        return false;
    }
    *outRect = QRect(static_cast<int>(nums[0]), static_cast<int>(nums[1]), static_cast<int>(nums[2]),
                     static_cast<int>(nums[3]));
    return true;
}

QImage VisualTuningHelpers::applyCropAndGrid(const QImage& src, const QRect& cropRect, bool annotateGrid,
                                             int gridStepPx, QRect* outAppliedCrop) {
    if (src.isNull()) {
        return {};
    }
    QRect applied = src.rect();
    if (cropRect.isValid()) {
        applied = cropRect.intersected(src.rect());
        if (applied.isEmpty()) {
            return {};
        }
    }
    if (outAppliedCrop) {
        *outAppliedCrop = applied;
    }
    QImage out = (applied == src.rect()) ? src.copy() : src.copy(applied);
    if (!annotateGrid) {
        return out;
    }

    out = out.convertToFormat(QImage::Format_ARGB32);

    int step = gridStepPx;
    if (step <= 0) {
        const int candidates[] = {25, 50, 100, 200, 400, 800};
        step = 800;
        const int longest = qMax(out.width(), out.height());
        for (int c : candidates) {
            if (longest / c <= 8) {
                step = c;
                break;
            }
        }
    }

    QPainter painter(&out);
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setPen(QPen(QColor(0, 220, 255, 110), 1));

    // Vertical grid lines at original-image x coordinates.
    for (int gx = ((applied.x() + step - 1) / step) * step; gx < applied.x() + applied.width(); gx += step) {
        const int lx = gx - applied.x();
        painter.drawLine(lx, 0, lx, out.height() - 1);
        drawPillLabel(painter, QString::number(gx), lx + 2, 12);
    }
    // Horizontal grid lines at original-image y coordinates.
    for (int gy = ((applied.y() + step - 1) / step) * step; gy < applied.y() + applied.height(); gy += step) {
        const int ly = gy - applied.y();
        painter.drawLine(0, ly, out.width() - 1, ly);
        drawPillLabel(painter, QString::number(gy), 4, ly - 2);
    }

    // Top-left summary badge (offset below the horizontal label row to avoid overlap).
    const bool cropped = (applied != src.rect());
    const QString badge = cropped ? QStringLiteral("crop [%1,%2,%3x%4] / %5x%6")
                                        .arg(applied.x())
                                        .arg(applied.y())
                                        .arg(applied.width())
                                        .arg(applied.height())
                                        .arg(src.width())
                                        .arg(src.height())
                                  : QStringLiteral("%1x%2 (step %3px)").arg(out.width()).arg(out.height()).arg(step);
    drawPillLabel(painter, badge, 4, 30, /*bold=*/true);

    painter.end();
    return out;
}

QImage VisualTuningHelpers::composeBeforeAfterComparison(const QImage& beforeImg, const QImage& afterImg,
                                                         const QString& beforeLabel, const QString& afterLabel,
                                                         bool includeDiffHighlight) {
    if (beforeImg.isNull() && afterImg.isNull()) {
        return {};
    }
    const int maxW = 640;
    const int maxH = 480;
    const int pad = 8;
    const int headerH = 26;

    QImage beforePanel = fitImage(beforeImg, maxW, maxH);
    QImage afterPanel = fitImage(afterImg, maxW, maxH);

    auto placeholderFor = [](const QImage& other) {
        const int w = other.isNull() ? 320 : other.width();
        const int h = other.isNull() ? 240 : other.height();
        return makePlaceholder(w, h);
    };
    QImage bPanel = beforePanel.isNull() ? placeholderFor(afterPanel) : beforePanel;
    QImage aPanel = afterPanel.isNull() ? placeholderFor(beforePanel) : afterPanel;

    // Optional Diff panel: per-pixel grayscale abs-diff on the (equally scaled) panels.
    QImage diffPanel;
    QString diffTitle;
    const bool diffEnabled =
        includeDiffHighlight && !beforeImg.isNull() && !afterImg.isNull() && beforeImg.size() == afterImg.size();
    if (diffEnabled) {
        const QImage a = beforePanel.convertToFormat(QImage::Format_ARGB32);
        const QImage b = afterPanel.convertToFormat(QImage::Format_ARGB32);
        diffPanel = QImage(a.size(), QImage::Format_ARGB32);
        const int total = a.width() * a.height();
        int changed = 0;
        for (int y = 0; y < a.height(); ++y) {
            const QRgb* pa = reinterpret_cast<const QRgb*>(a.constScanLine(y));
            const QRgb* pb = reinterpret_cast<const QRgb*>(b.constScanLine(y));
            QRgb* pd = reinterpret_cast<QRgb*>(diffPanel.scanLine(y));
            for (int x = 0; x < a.width(); ++x) {
                const int d = std::abs(qGray(pa[x]) - qGray(pb[x]));
                const QRgb& q = pb[x];
                // Dimmed after-image base; changed pixels get magenta blended over it.
                const int dimR = (qRed(q) * 35) / 100;
                const int dimG = (qGreen(q) * 35) / 100;
                const int dimB = (qBlue(q) * 35) / 100;
                if (d > 15) {
                    ++changed;
                    pd[x] = qRgb((7 * 255 + 3 * dimR) / 10, (7 * 64 + 3 * dimG) / 10, (7 * 180 + 3 * dimB) / 10);
                } else {
                    pd[x] = qRgb(dimR, dimG, dimB);
                }
            }
        }
        const double changedRatioPct =
            total > 0 ? 100.0 * static_cast<double>(changed) / static_cast<double>(total) : 0.0;
        diffTitle = QStringLiteral("Diff (%1% changed)").arg(changedRatioPct, 0, 'f', 1);
    }

    struct Panel {
        QImage image;
        QString title;
    };
    std::vector<Panel> panels;
    panels.push_back({bPanel, beforeLabel.isEmpty() ? QStringLiteral("Before") : beforeLabel});
    panels.push_back({aPanel, afterLabel.isEmpty() ? QStringLiteral("After") : afterLabel});
    if (diffEnabled && !diffPanel.isNull()) {
        panels.push_back({diffPanel, diffTitle});
    }

    int totalW = pad;
    int maxImgH = 0;
    for (const Panel& panel : panels) {
        totalW += panel.image.width() + pad;
        maxImgH = qMax(maxImgH, panel.image.height());
    }
    QImage canvas(totalW, headerH + maxImgH + pad * 2, QImage::Format_ARGB32);
    canvas.fill(kBgColor);

    QPainter painter(&canvas);
    int x = pad;
    for (const Panel& panel : panels) {
        const QRect cell(x, pad, panel.image.width(), headerH + panel.image.height());
        painter.setPen(Qt::NoPen);
        painter.setBrush(kBgColor);
        painter.drawRect(cell);
        painter.drawImage(x, pad + headerH, panel.image);
        painter.setPen(Qt::white);
        painter.drawText(QRect(x, pad, panel.image.width(), headerH), Qt::AlignCenter, panel.title);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(kBorderColor);
        painter.drawRect(cell);
        x += panel.image.width() + pad;
    }
    painter.end();
    return canvas;
}

QImage VisualTuningHelpers::composePointCloudMultiView(const PointCloudData& cloud, int cellW, int cellH,
                                                       QString* outErrorCode, QString* outErrorText) {
    const PointCloudProjectionResult top = PointCloudProjection::project(cloud, ProjectionAxis::TopZ, cellW, cellH);
    if (!top.valid) {
        if (outErrorCode) {
            *outErrorCode = top.errorCode;
        }
        if (outErrorText) {
            *outErrorText = top.errorText;
        }
        return {};
    }
    const PointCloudProjectionResult front = PointCloudProjection::project(cloud, ProjectionAxis::FrontY, cellW, cellH);
    if (!front.valid) {
        if (outErrorCode) {
            *outErrorCode = front.errorCode;
        }
        if (outErrorText) {
            *outErrorText = front.errorText;
        }
        return {};
    }
    const PointCloudProjectionResult side = PointCloudProjection::project(cloud, ProjectionAxis::SideX, cellW, cellH);
    if (!side.valid) {
        if (outErrorCode) {
            *outErrorCode = side.errorCode;
        }
        if (outErrorText) {
            *outErrorText = side.errorText;
        }
        return {};
    }

    const QJsonObject stats = analyzePointCloudStats(cloud);

    // 4th panel: Z-stats summary card with 10-bar Z histogram.
    QImage statsPanel(cellW, cellH, QImage::Format_ARGB32);
    statsPanel.fill(kBgColor);
    {
        QPainter p(&statsPanel);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(Qt::white);
        QFont titleFont = p.font();
        titleFont.setBold(true);
        titleFont.setPixelSize(14);
        p.setFont(titleFont);
        p.drawText(QRect(8, 6, cellW - 16, 20), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("3D Point Cloud Stats"));

        QFont bodyFont = p.font();
        bodyFont.setBold(false);
        bodyFont.setPixelSize(12);
        p.setFont(bodyFont);

        const QJsonObject bounds = stats.value(QStringLiteral("bounds")).toObject();
        const QJsonObject zStats = stats.value(QStringLiteral("zStats")).toObject();
        auto fmt = [](double v) { return QString::number(v, 'f', 3); };
        QStringList lines;
        lines << QStringLiteral("Points: %1 / %2")
                     .arg(stats.value(QStringLiteral("finitePoints")).toInt())
                     .arg(stats.value(QStringLiteral("totalPoints")).toInt());
        lines << QStringLiteral("X: [%1, %2]")
                     .arg(fmt(bounds.value(QStringLiteral("minX")).toDouble()),
                          fmt(bounds.value(QStringLiteral("maxX")).toDouble()));
        lines << QStringLiteral("Y: [%1, %2]")
                     .arg(fmt(bounds.value(QStringLiteral("minY")).toDouble()),
                          fmt(bounds.value(QStringLiteral("maxY")).toDouble()));
        lines << QStringLiteral("Z: [%1, %2]")
                     .arg(fmt(bounds.value(QStringLiteral("minZ")).toDouble()),
                          fmt(bounds.value(QStringLiteral("maxZ")).toDouble()));
        lines << QStringLiteral("Z p5 / p50 / p95 / p99: %1 / %2 / %3 / %4")
                     .arg(fmt(zStats.value(QStringLiteral("p5")).toDouble()))
                     .arg(fmt(zStats.value(QStringLiteral("p50")).toDouble()))
                     .arg(fmt(zStats.value(QStringLiteral("p95")).toDouble()))
                     .arg(fmt(zStats.value(QStringLiteral("p99")).toDouble()));
        lines << QStringLiteral("Outlier ratio: %1%")
                     .arg(zStats.value(QStringLiteral("outlierRatio")).toDouble() * 100.0, 0, 'f', 1);
        int textY = 32;
        for (const QString& line : lines) {
            p.drawText(QRect(8, textY, cellW - 16, 16), Qt::AlignLeft | Qt::AlignVCenter, line);
            textY += 16;
        }

        const QJsonArray hist = stats.value(QStringLiteral("zHistogram")).toArray();
        double maxCount = 0.0;
        for (const QJsonValue& v : hist) {
            maxCount = qMax(maxCount, v.toObject().value(QStringLiteral("count")).toDouble());
        }
        if (maxCount <= 0.0) {
            maxCount = 1.0;
        }
        const int chartH = qMin(90, qMax(20, cellH - textY - 24));
        const int chartY = cellH - chartH - 14;
        const int chartX = 8;
        const int chartW = cellW - 16;
        const int barW = hist.isEmpty() ? 0 : chartW / hist.size();
        for (int i = 0; i < hist.size(); ++i) {
            const double cnt = hist.at(i).toObject().value(QStringLiteral("count")).toDouble();
            const int bh = static_cast<int>(static_cast<double>(chartH) * cnt / maxCount);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 220, 255, 200));
            p.drawRect(chartX + i * barW, chartY + chartH - bh, qMax(1, barW - 2), bh);
        }
        p.setBrush(Qt::NoBrush);
        p.setPen(kBorderColor);
        p.drawRect(chartX - 1, chartY - 1, chartW + 2, chartH + 2);
        p.setPen(kDimTextColor);
        QFont capFont = p.font();
        capFont.setPixelSize(10);
        p.setFont(capFont);
        p.drawText(QRect(chartX, chartY + chartH + 1, chartW, 12), Qt::AlignCenter,
                   QStringLiteral("Z histogram (10 bins)"));
    }

    // 2x2 canvas.
    const int pad = 6;
    const int headerH = 24;
    struct Cell {
        QImage image;
        QString title;
    };
    std::vector<Cell> cells = {
        {top.image, QStringLiteral("TopZ (XY->Z)")},
        {front.image, QStringLiteral("FrontY (XZ->Y)")},
        {side.image, QStringLiteral("SideX (ZY->X)")},
        {statsPanel, QStringLiteral("Z Stats")},
    };

    QImage canvas(2 * cellW + 3 * pad, 2 * (cellH + headerH) + 3 * pad, QImage::Format_ARGB32);
    canvas.fill(kBgColor);
    QPainter painter(&canvas);
    for (size_t i = 0; i < cells.size(); ++i) {
        const int col = static_cast<int>(i) % 2;
        const int row = static_cast<int>(i) / 2;
        const int x = pad + col * (cellW + pad);
        const int y = pad + row * (cellH + headerH + pad);
        const QRect headerRect(x, y, cellW, headerH);
        painter.setPen(Qt::white);
        painter.drawText(headerRect, Qt::AlignCenter, cells[i].title);
        const QRect bodyRect(x, y + headerH, cellW, cellH);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(15, 23, 42));
        painter.drawRect(bodyRect);
        if (!cells[i].image.isNull()) {
            painter.drawImage(bodyRect.x(), bodyRect.y(), cells[i].image);
        }
        painter.setBrush(Qt::NoBrush);
        painter.setPen(kBorderColor);
        painter.drawRect(QRect(x, y, cellW, headerH + cellH));
    }
    painter.end();
    return canvas;
}

QImage VisualTuningHelpers::composeParameterSweepSheet(const QList<SweepCell>& cells, const QString& headerTitle,
                                                       int cellW, int cellH) {
    if (cells.isEmpty()) {
        return {};
    }
    const int n = cells.size();
    const int cols = n <= 2 ? n : (n <= 4 ? 2 : 3);
    const int rows = (n + cols - 1) / cols;
    const int titleH = 28;
    const int headerH = 34;
    const int pad = 4;

    const int totalW = cols * cellW + (cols + 1) * pad;
    const int totalH = titleH + rows * (cellH + headerH) + (rows + 1) * pad;
    QImage canvas(totalW, totalH, QImage::Format_ARGB32);
    canvas.fill(kBgColor);

    QPainter painter(&canvas);
    painter.setRenderHint(QPainter::Antialiasing, false);

    painter.setPen(Qt::white);
    QFont titleFont = painter.font();
    titleFont.setBold(true);
    titleFont.setPixelSize(14);
    painter.setFont(titleFont);
    painter.drawText(QRect(pad, pad, totalW - 2 * pad, titleH), Qt::AlignCenter,
                     headerTitle.isEmpty() ? QStringLiteral("Parameter Sweep") : headerTitle);

    for (int i = 0; i < n; ++i) {
        const int col = i % cols;
        const int row = i / cols;
        const int x = pad + col * (cellW + pad);
        const int y = titleH + pad + row * (cellH + headerH + pad);
        const SweepCell& cell = cells.at(i);

        // Two-line header: bold label + smaller metrics text.
        painter.setFont(titleFont);
        painter.setPen(Qt::white);
        painter.drawText(QRect(x, y, cellW, headerH / 2), Qt::AlignCenter, cell.label);
        QFont metricsFont = titleFont;
        metricsFont.setBold(false);
        metricsFont.setPixelSize(10);
        painter.setFont(metricsFont);
        painter.setPen(kDimTextColor);
        painter.drawText(QRect(x, y + headerH / 2, cellW, headerH - headerH / 2), Qt::AlignCenter, cell.metricsText);

        // Image area.
        const QRect imgRect(x, y + headerH, cellW, cellH);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(15, 23, 42));
        painter.drawRect(imgRect);
        if (!cell.image.isNull()) {
            const QImage scaled = cell.image.scaled(cellW, cellH, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            painter.drawImage(imgRect.x() + (cellW - scaled.width()) / 2, imgRect.y() + (cellH - scaled.height()) / 2,
                              scaled);
        } else {
            painter.setPen(kFailColor);
            painter.drawText(imgRect, Qt::AlignCenter, QStringLiteral("NO IMAGE / FAILED"));
        }

        // Status border.
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(cell.ok ? kOkColor : kFailColor, 2));
        painter.drawRect(QRect(x, y, cellW, headerH + cellH));
    }
    painter.end();
    return canvas;
}

QJsonObject VisualTuningHelpers::analyzeImageRegionStats(const QImage& image, const QRect& roi) {
    if (image.isNull()) {
        return QJsonObject{{"error", "Image is empty"}, {"code", "no_image"}};
    }
    QRect applied = image.rect();
    if (roi.isValid()) {
        applied = roi.intersected(image.rect());
        if (applied.isEmpty()) {
            return QJsonObject{{"error", "ROI is outside image bounds"}, {"code", "invalid_param"}};
        }
    }
    const QImage gray = image.copy(applied).convertToFormat(QImage::Format_RGB32);
    const int w = gray.width();
    const int h = gray.height();
    const qint64 count = static_cast<qint64>(w) * static_cast<qint64>(h);

    std::vector<long long> hist(256, 0);
    long long sum = 0;
    long long sumSq = 0;
    long long sumR = 0;
    long long sumG = 0;
    long long sumB = 0;
    long long nonZero = 0;
    int mn = 255;
    int mx = 0;
    bool isColor = false;
    for (int y = 0; y < h; ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(gray.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = line[x];
            const int g = qGray(px);
            hist[g] += 1;
            sum += g;
            sumSq += static_cast<long long>(g) * g;
            if (g > 0) {
                ++nonZero;
            }
            sumR += qRed(px);
            sumG += qGreen(px);
            sumB += qBlue(px);
            mn = qMin(mn, g);
            mx = qMax(mx, g);
            if (qRed(px) != qGreen(px) || qGreen(px) != qBlue(px)) {
                isColor = true;
            }
        }
    }

    // Sobel-like gradient magnitude (|dI/dx| + |dI/dy|) averaged over interior pixels.
    double gradSum = 0.0;
    qint64 gradCount = 0;
    if (w >= 3 && h >= 3) {
        for (int y = 1; y < h - 1; ++y) {
            const QRgb* cur = reinterpret_cast<const QRgb*>(gray.constScanLine(y));
            const QRgb* up = reinterpret_cast<const QRgb*>(gray.constScanLine(y - 1));
            const QRgb* dn = reinterpret_cast<const QRgb*>(gray.constScanLine(y + 1));
            for (int x = 1; x < w - 1; ++x) {
                const int dx = std::abs(qGray(cur[x + 1]) - qGray(cur[x - 1]));
                const int dy = std::abs(qGray(dn[x]) - qGray(up[x]));
                gradSum += static_cast<double>(dx + dy);
                ++gradCount;
            }
        }
    }

    const double mean = count > 0 ? static_cast<double>(sum) / static_cast<double>(count) : 0.0;
    const double variance = count > 0 ? static_cast<double>(sumSq) / static_cast<double>(count) - mean * mean : 0.0;
    const double stddev = std::sqrt(std::max(0.0, variance));

    // Quantiles from the 256-bin histogram.
    auto quantile = [&](double frac) -> double {
        if (count <= 0) {
            return 0.0;
        }
        const qint64 target = static_cast<qint64>(std::ceil(frac * static_cast<double>(count)));
        qint64 acc = 0;
        for (int i = 0; i < 256; ++i) {
            acc += hist[i];
            if (acc >= target) {
                return static_cast<double>(i);
            }
        }
        return 255.0;
    };

    // Otsu threshold: maximize between-class variance.
    int otsu = 0;
    double bestBetween = -1.0;
    long long wB = 0;
    double sumBackground = 0.0;
    for (int t = 0; t < 256; ++t) {
        wB += hist[t];
        if (wB == 0) {
            continue;
        }
        const qint64 wF = count - wB;
        if (wF == 0) {
            break;
        }
        sumBackground += static_cast<double>(t) * static_cast<double>(hist[t]);
        const double muB = sumBackground / static_cast<double>(wB);
        const double muF = (static_cast<double>(sum) - sumBackground) / static_cast<double>(wF);
        const double dMu = muB - muF;
        const double between = static_cast<double>(wB) * static_cast<double>(wF) * dMu * dMu;
        if (between > bestBetween) {
            bestBetween = between;
            otsu = t;
        }
    }

    // Up to 2 dominant peaks: 5-bin box smoothing + local maxima separated by >= 20 levels.
    std::vector<double> smoothed(256, 0.0);
    for (int i = 0; i < 256; ++i) {
        long long acc = 0;
        for (int k = -2; k <= 2; ++k) {
            const int j = i + k;
            if (j >= 0 && j < 256) {
                acc += hist[j];
            }
        }
        smoothed[i] = static_cast<double>(acc) / 5.0;
    }
    std::vector<int> candidates;
    for (int i = 1; i < 255; ++i) {
        if (smoothed[i] > 0.0 && smoothed[i] >= smoothed[i - 1] && smoothed[i] >= smoothed[i + 1]) {
            candidates.push_back(i);
        }
    }
    if (candidates.empty()) {
        int argmax = 0;
        for (int i = 1; i < 256; ++i) {
            if (smoothed[i] > smoothed[argmax]) {
                argmax = i;
            }
        }
        candidates.push_back(argmax);
    }
    std::sort(candidates.begin(), candidates.end(), [&smoothed](int a, int b) { return smoothed[a] > smoothed[b]; });
    std::vector<int> peaks;
    for (int c : candidates) {
        bool separated = true;
        for (int p : peaks) {
            if (std::abs(c - p) < 20) {
                separated = false;
                break;
            }
        }
        if (separated) {
            peaks.push_back(c);
            if (peaks.size() == 2) {
                break;
            }
        }
    }
    QJsonArray peaksArr;
    for (int p : peaks) {
        peaksArr.append(p);
    }

    QJsonObject grayObj;
    grayObj.insert(QStringLiteral("min"), mn);
    grayObj.insert(QStringLiteral("max"), mx);
    grayObj.insert(QStringLiteral("mean"), mean);
    grayObj.insert(QStringLiteral("stddev"), stddev);
    grayObj.insert(QStringLiteral("p5"), quantile(0.05));
    grayObj.insert(QStringLiteral("p25"), quantile(0.25));
    grayObj.insert(QStringLiteral("p50"), quantile(0.50));
    grayObj.insert(QStringLiteral("p75"), quantile(0.75));
    grayObj.insert(QStringLiteral("p95"), quantile(0.95));
    grayObj.insert(QStringLiteral("otsuThreshold"), otsu);
    grayObj.insert(QStringLiteral("peaks"), peaksArr);
    grayObj.insert(QStringLiteral("nonZeroRatio"),
                   count > 0 ? static_cast<double>(nonZero) / static_cast<double>(count) : 0.0);

    QJsonObject result;
    result.insert(QStringLiteral("imageWidth"), image.width());
    result.insert(QStringLiteral("imageHeight"), image.height());
    result.insert(
        QStringLiteral("roi"),
        QJsonObject{{"x", applied.x()}, {"y", applied.y()}, {"width", applied.width()}, {"height", applied.height()}});
    result.insert(QStringLiteral("pixelCount"), static_cast<qint64>(count));
    result.insert(QStringLiteral("grayscale"), grayObj);
    result.insert(QStringLiteral("meanGradient"), gradCount > 0 ? gradSum / static_cast<double>(gradCount) : 0.0);
    result.insert(QStringLiteral("isColor"), isColor);
    if (isColor && count > 0) {
        result.insert(QStringLiteral("rgbMean"),
                      QJsonObject{{"r", static_cast<double>(sumR) / static_cast<double>(count)},
                                  {"g", static_cast<double>(sumG) / static_cast<double>(count)},
                                  {"b", static_cast<double>(sumB) / static_cast<double>(count)}});
    }
    return result;
}

QJsonObject VisualTuningHelpers::analyzePointCloudStats(const PointCloudData& cloud) {
    const qint64 totalPoints = static_cast<qint64>(cloud.points.size());
    double minX = std::numeric_limits<double>::infinity();
    double maxX = -std::numeric_limits<double>::infinity();
    double minY = std::numeric_limits<double>::infinity();
    double maxY = -std::numeric_limits<double>::infinity();
    double minZ = std::numeric_limits<double>::infinity();
    double maxZ = -std::numeric_limits<double>::infinity();
    double zSum = 0.0;
    double zSumSq = 0.0;
    std::vector<double> zs;
    zs.reserve(static_cast<size_t>(totalPoints));
    for (const Eigen::Vector3d& pt : cloud.points) {
        const double x = pt[0];
        const double y = pt[1];
        const double z = pt[2];
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            continue;
        }
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
        minZ = std::min(minZ, z);
        maxZ = std::max(maxZ, z);
        zSum += z;
        zSumSq += z * z;
        zs.push_back(z);
    }
    const size_t n = zs.size();
    if (n == 0) {
        return QJsonObject{{"error", "Point cloud has no finite points"}, {"code", "no_point_cloud"}};
    }

    std::sort(zs.begin(), zs.end());
    const double p1 = sortedQuantile(zs, 0.01);
    const double p5 = sortedQuantile(zs, 0.05);
    const double p25 = sortedQuantile(zs, 0.25);
    const double p50 = sortedQuantile(zs, 0.50);
    const double p75 = sortedQuantile(zs, 0.75);
    const double p95 = sortedQuantile(zs, 0.95);
    const double p99 = sortedQuantile(zs, 0.99);

    const double mean = zSum / static_cast<double>(n);
    const double variance = zSumSq / static_cast<double>(n) - mean * mean;
    const double stddev = std::sqrt(std::max(0.0, variance));
    const double iqr = p75 - p25;
    const double threshold = iqr > 1e-9 ? 3.0 * iqr : 3.0 * stddev;
    long long outliers = 0;
    if (threshold > 1e-9) {
        for (double z : zs) {
            if (std::abs(z - p50) > threshold) {
                ++outliers;
            }
        }
    }

    // 10-bin Z histogram.
    const double zSpan = maxZ - minZ;
    QJsonArray histArr;
    long long binCounts[10] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    if (zSpan > 1e-12) {
        const double binW = zSpan / 10.0;
        for (double z : zs) {
            int idx = static_cast<int>((z - minZ) / binW);
            idx = std::min(9, std::max(0, idx));
            binCounts[idx] += 1;
        }
    } else {
        binCounts[0] = static_cast<long long>(n);
    }
    for (int i = 0; i < 10; ++i) {
        histArr.append(QJsonObject{
            {"binMin", minZ + zSpan * i / 10.0}, {"binMax", minZ + zSpan * (i + 1) / 10.0}, {"count", binCounts[i]}});
    }

    QJsonObject bounds;
    bounds.insert(QStringLiteral("minX"), minX);
    bounds.insert(QStringLiteral("maxX"), maxX);
    bounds.insert(QStringLiteral("minY"), minY);
    bounds.insert(QStringLiteral("maxY"), maxY);
    bounds.insert(QStringLiteral("minZ"), minZ);
    bounds.insert(QStringLiteral("maxZ"), maxZ);
    bounds.insert(QStringLiteral("spanX"), maxX - minX);
    bounds.insert(QStringLiteral("spanY"), maxY - minY);
    bounds.insert(QStringLiteral("spanZ"), zSpan);

    QJsonObject zStats;
    zStats.insert(QStringLiteral("mean"), mean);
    zStats.insert(QStringLiteral("stddev"), stddev);
    zStats.insert(QStringLiteral("p1"), p1);
    zStats.insert(QStringLiteral("p5"), p5);
    zStats.insert(QStringLiteral("p25"), p25);
    zStats.insert(QStringLiteral("p50"), p50);
    zStats.insert(QStringLiteral("p75"), p75);
    zStats.insert(QStringLiteral("p95"), p95);
    zStats.insert(QStringLiteral("p99"), p99);
    zStats.insert(QStringLiteral("outlierRatio"), static_cast<double>(outliers) / static_cast<double>(n));

    QJsonObject result;
    result.insert(QStringLiteral("totalPoints"), totalPoints);
    result.insert(QStringLiteral("finitePoints"), static_cast<qint64>(n));
    result.insert(QStringLiteral("bounds"), bounds);
    result.insert(QStringLiteral("zStats"), zStats);
    result.insert(QStringLiteral("zHistogram"), histArr);
    return result;
}

QJsonObject VisualTuningHelpers::tuningHintsForPlugin(const QString& pluginName, const QString& category) {
    const QString name = pluginName.toLower();
    const QString cat = category.toLower();

    const QStringList roiGeometryPlugins = {QStringLiteral("cropimage"), QStringLiteral("findcircle"),
                                            QStringLiteral("fitline"),   QStringLiteral("fitellipse"),
                                            QStringLiteral("fitcircle"), QStringLiteral("matching"),
                                            QStringLiteral("qrcode")};
    const QStringList preprocessPlugins = {QStringLiteral("perprocessing"),     QStringLiteral("blob"),
                                           QStringLiteral("colorrecognition"),  QStringLiteral("edgedefectdetection"),
                                           QStringLiteral("jierhandefectsdet"), QStringLiteral("regionstats")};
    const QStringList measurementPlugins = {QStringLiteral("measureline"),   QStringLiteral("measurecircle"),
                                            QStringLiteral("measurerect"),   QStringLiteral("measuregap"),
                                            QStringLiteral("distancepp"),    QStringLiteral("distancepl"),
                                            QStringLiteral("linesdistance"), QStringLiteral("npointcalibration")};
    const QStringList samPlugins = {QStringLiteral("sampredict")};
    const QStringList pointCloudPlugins = {QStringLiteral("preprocessing3d"), QStringLiteral("fitplane"),
                                           QStringLiteral("defectdetection"), QStringLiteral("hymsonplanardegree"),
                                           QStringLiteral("gapmeasure3d"),    QStringLiteral("pointsurfacedistance"),
                                           QStringLiteral("freeformsurface"), QStringLiteral("loadpointcloud")};

    QString family;
    QString matchedPlugin;
    auto matchPluginList = [&name](const QStringList& list) -> QString {
        for (const QString& plugin : list) {
            if (name.contains(plugin)) {
                return plugin;
            }
        }
        return {};
    };

    if (!matchPluginList(roiGeometryPlugins).isEmpty()) {
        family = QStringLiteral("roi_geometry");
        matchedPlugin = matchPluginList(roiGeometryPlugins);
    } else if (!matchPluginList(preprocessPlugins).isEmpty()) {
        family = QStringLiteral("preprocess_segmentation");
        matchedPlugin = matchPluginList(preprocessPlugins);
    } else if (!matchPluginList(measurementPlugins).isEmpty()) {
        family = QStringLiteral("measurement_caliper");
        matchedPlugin = matchPluginList(measurementPlugins);
    } else if (!matchPluginList(samPlugins).isEmpty()) {
        family = QStringLiteral("sam_ai");
        matchedPlugin = matchPluginList(samPlugins);
    } else if (!matchPluginList(pointCloudPlugins).isEmpty()) {
        family = QStringLiteral("pointcloud_3d");
        matchedPlugin = matchPluginList(pointCloudPlugins);
    } else if (cat.contains(QStringLiteral("sam"))) {
        family = QStringLiteral("sam_ai");
    } else if (cat.contains(QStringLiteral("pointcloud")) || cat.contains(QStringLiteral("3d")) ||
               cat.contains(QStringLiteral("hymson"))) {
        family = QStringLiteral("pointcloud_3d");
    } else if (cat.contains(QStringLiteral("measur")) || cat.contains(QStringLiteral("caliper")) ||
               cat.contains(QStringLiteral("calibr"))) {
        family = QStringLiteral("measurement_caliper");
    } else if (cat.contains(QStringLiteral("roi")) || cat.contains(QStringLiteral("geometry"))) {
        family = QStringLiteral("roi_geometry");
    } else if (cat.contains(QStringLiteral("preprocess")) || cat.contains(QStringLiteral("segment")) ||
               cat.contains(QStringLiteral("image_processing")) || cat.contains(QStringLiteral("detection"))) {
        family = QStringLiteral("preprocess_segmentation");
    } else {
        family = QStringLiteral("general");
    }

    QString recommendedCapture;
    QStringList recommendedTools;
    std::vector<SymptomPair> symptoms;

    if (family == QLatin1String("roi_geometry")) {
        recommendedCapture = QStringLiteral("annotateGrid=true with a tight cropRect around the feature region");
        recommendedTools =
            QStringList{QStringLiteral("capture_viewport_image"), QStringLiteral("analyze_image_region"),
                        QStringLiteral("preview_parameter_sweep"), QStringLiteral("tune_node_with_rollback")};
        symptoms = {
            {"feature edge lost / truncated in view", "shrink cropRect to the feature and set annotateGrid=true"},
            {"geometry unstable across runs", "capture with grid overlay and compare pixel coordinates before/after"},
            {"wrong candidate selected", "use preview_parameter_sweep to compare candidate thresholds side by side"},
        };
        if (matchedPlugin == QLatin1String("findcircle")) {
            symptoms.emplace_back(
                QStringLiteral("FindCircle picks wrong radius"),
                QStringLiteral("narrow cropRect to the arc region, then sweep radius/edge thresholds with rollback"));
        } else if (matchedPlugin == QLatin1String("fitline")) {
            symptoms.emplace_back(QStringLiteral("FitLine drifts near image border"),
                                  QStringLiteral("cropRect to the line segment region of interest"));
        } else if (matchedPlugin == QLatin1String("qrcode")) {
            symptoms.emplace_back(QStringLiteral("QRCode decode fails on glare"),
                                  QStringLiteral("cropRect to the code region and re-capture with grid"));
        }
    } else if (family == QLatin1String("preprocess_segmentation")) {
        recommendedCapture = QStringLiteral("captureComparison=true, includeDiff=true to expose segmentation changes");
        recommendedTools =
            QStringList{QStringLiteral("capture_viewport_image"), QStringLiteral("analyze_image_region"),
                        QStringLiteral("preview_parameter_sweep"), QStringLiteral("tune_node_with_rollback")};
        symptoms = {
            {"over-segmentation / fragmented regions", "lower threshold or smoothing and compare with Diff panel"},
            {"target region missed", "raise threshold or adjust ROI crop, verify with region stats"},
            {"noise speckles in mask", "increase filtering strength and check nonZeroRatio in analysis"},
        };
        if (matchedPlugin == QLatin1String("blob")) {
            symptoms.emplace_back(QStringLiteral("Blob merges/splits objects"),
                                  QStringLiteral("sweep area and threshold params with before/after diff"));
        } else if (matchedPlugin == QLatin1String("colorrecognition")) {
            symptoms.emplace_back(QStringLiteral("Color class unstable"),
                                  QStringLiteral("compare captured frames with Diff panel and analyze region RGB"));
        }
    } else if (family == QLatin1String("measurement_caliper")) {
        recommendedCapture =
            QStringLiteral("capture_viewport_image with edge overlay + analyze_image_region for caliper evidence");
        recommendedTools =
            QStringList{QStringLiteral("capture_viewport_image"), QStringLiteral("analyze_image_region"),
                        QStringLiteral("preview_parameter_sweep"), QStringLiteral("tune_node_with_rollback")};
        symptoms = {
            {"caliper edge jumps between frames", "capture with grid overlay and compare edge positions"},
            {"measurement out of tolerance", "analyze ROI luminance stats to detect exposure/contrast drift"},
            {"search interval too wide", "preview_parameter_sweep over caliper widths with rollback"},
        };
        if (matchedPlugin == QLatin1String("measurecircle")) {
            symptoms.emplace_back(
                QStringLiteral("MeasureCircle finds false circles"),
                QStringLiteral("narrow cropRect and sweep edge threshold with before/after comparison"));
        } else if (matchedPlugin == QLatin1String("measuregap")) {
            symptoms.emplace_back(QStringLiteral("MeasureGap unstable"),
                                  QStringLiteral("capture comparison around gap edges and inspect diff highlight"));
        }
    } else if (family == QLatin1String("sam_ai")) {
        recommendedCapture = QStringLiteral("capture_viewport_image with mask overlay on the SAM prompt region");
        recommendedTools = QStringList{QStringLiteral("capture_viewport_image"), QStringLiteral("analyze_image_region"),
                                       QStringLiteral("tune_node_with_rollback")};
        symptoms = {
            {"mask misses prompt region", "re-prompt with tighter cropRect and capture mask overlay"},
            {"mask over-expands", "compare before/after diff and adjust prompt point/box"},
            {"unstable across runs", "capture multiple frames and analyze ROI stats for drift"},
        };
    } else if (family == QLatin1String("pointcloud_3d")) {
        recommendedCapture = QStringLiteral("projection=\"multi_view\" (TopZ/FrontY/SideX) plus Z stats card");
        recommendedTools =
            QStringList{QStringLiteral("capture_viewport_image"), QStringLiteral("analyze_image_region"),
                        QStringLiteral("preview_parameter_sweep"), QStringLiteral("tune_node_with_rollback")};
        symptoms = {
            {"plane fit residual too high", "inspect Z histogram and outlier ratio from stats card"},
            {"points missing in one view", "check bounds spans in multi-view capture"},
            {"height jumps / spikes", "raise outlier filter and re-check p95/p99 quantiles"},
        };
        if (matchedPlugin == QLatin1String("fitplane")) {
            symptoms.emplace_back(QStringLiteral("FitPlane tilted result"),
                                  QStringLiteral("capture multi_view and inspect Z distribution before tuning"));
        } else if (matchedPlugin == QLatin1String("gapmeasure3d")) {
            symptoms.emplace_back(QStringLiteral("GapMeasure3D noise"),
                                  QStringLiteral("compare Z histograms across parameter candidates"));
        }
    } else {
        recommendedCapture = QStringLiteral("capture_viewport_image with annotateGrid=true for orientation");
        recommendedTools = QStringList{QStringLiteral("capture_viewport_image"), QStringLiteral("analyze_image_region"),
                                       QStringLiteral("tune_node_with_rollback")};
        symptoms = {
            {"result unclear from current view", "capture with grid annotation and analyze ROI stats"},
            {"parameter effect unknown", "use preview_parameter_sweep with rollback if available"},
        };
    }
    if (symptoms.size() > 4) {
        symptoms.erase(symptoms.begin() + 4, symptoms.end());
    }

    QJsonArray toolsArr;
    for (const QString& tool : recommendedTools) {
        toolsArr.append(tool);
    }
    QJsonArray symptomsArr;
    for (const auto& symptom : symptoms) {
        symptomsArr.append(QJsonObject{{"symptom", symptom.first}, {"action", symptom.second}});
    }

    QJsonObject result;
    result.insert(QStringLiteral("family"), family);
    result.insert(QStringLiteral("recommendedCapture"), recommendedCapture);
    result.insert(QStringLiteral("recommendedTools"), toolsArr);
    result.insert(QStringLiteral("symptomToParam"), symptomsArr);
    return result;
}

} // namespace DeepLux
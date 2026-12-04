#include "MeasurementOverlayPainter.h"

#include <QBrush>
#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QRect>
#include <QVector3D>
#include <cmath>

namespace DeepLux {
namespace {

bool projectToScreen(const Eigen::Vector3d& worldPos, const OverlayProjectionState& state, QPointF* screenPos) {
    if (!screenPos || state.viewport.isEmpty()) {
        return false;
    }

    const QRect viewport(0, 0, state.viewport.width(), state.viewport.height());
    const QVector3D projected =
        QVector3D(static_cast<float>(worldPos.x()), static_cast<float>(worldPos.y()), static_cast<float>(worldPos.z()))
            .project(state.view, state.projection, viewport);
    if (!std::isfinite(projected.x()) || !std::isfinite(projected.y()) || !std::isfinite(projected.z()) ||
        projected.z() < 0.0f || projected.z() > 1.0f) {
        return false;
    }

    *screenPos = QPointF(projected.x(), state.viewport.height() - projected.y());
    return true;
}

} // namespace

void paintFilledFaceOverlay(QPainter* painter, const OverlayProjectionState& state,
                            const QList<MeasurementOverlayFace3D>& faces) {
    if (!painter || faces.isEmpty()) {
        return;
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    for (const MeasurementOverlayFace3D& face : faces) {
        if (face.vertices.size() < 3) {
            continue;
        }
        QPolygonF polygon;
        polygon.reserve(static_cast<int>(face.vertices.size()));
        bool allProjected = true;
        for (const Eigen::Vector3d& vertex : face.vertices) {
            QPointF screen;
            if (!projectToScreen(vertex, state, &screen)) {
                allProjected = false;
                break;
            }
            polygon.append(screen);
        }
        if (!allProjected || polygon.size() < 3) {
            continue;
        }
        painter->setPen(Qt::NoPen);
        painter->setBrush(QBrush(face.fillColor));
        painter->drawPolygon(polygon, Qt::OddEvenFill);
    }
    painter->restore();
}

void paintMeasurementOverlay(QPainter* painter, const OverlayProjectionState& state,
                             const QList<MeasurementOverlayPoint3D>& points,
                             const QList<MeasurementOverlayLine3D>& lines, const QStringList& infoLines) {
    if (!painter || (points.isEmpty() && lines.isEmpty() && infoLines.isEmpty())) {
        return;
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    QPen linePen(QColor(QStringLiteral("#06B6D4")), 2.0);
    linePen.setCapStyle(Qt::RoundCap);
    linePen.setJoinStyle(Qt::RoundJoin);
    painter->setPen(linePen);

    for (const MeasurementOverlayLine3D& line : lines) {
        QPointF p1;
        QPointF p2;
        if (!projectToScreen(line.p1, state, &p1) || !projectToScreen(line.p2, state, &p2)) {
            continue;
        }
        painter->drawLine(p1, p2);

        if (!line.label.isEmpty()) {
            const QPointF mid = (p1 + p2) * 0.5;
            const QRect textRect = painter->fontMetrics()
                                       .boundingRect(line.label)
                                       .adjusted(-4, -2, 4, 2)
                                       .translated(mid.toPoint() + QPoint(8, -8));
            painter->fillRect(textRect, QColor(17, 24, 39, 190));
            painter->setPen(QColor(QStringLiteral("#F8FAFC")));
            painter->drawText(textRect, Qt::AlignCenter, line.label);
            painter->setPen(linePen);
        }
    }

    QPen pointPen(QColor(QStringLiteral("#FFF7ED")), 1.5);
    QBrush pointBrush(QColor(QStringLiteral("#F59E0B")));
    QFont font = painter->font();
    font.setPointSize(10);
    font.setBold(true);
    painter->setFont(font);

    for (const MeasurementOverlayPoint3D& point : points) {
        QPointF screen;
        if (!projectToScreen(point.pos, state, &screen)) {
            continue;
        }

        painter->setPen(pointPen);
        painter->setBrush(pointBrush);
        painter->drawEllipse(screen, 5.0, 5.0);

        if (!point.label.isEmpty()) {
            const QRect textRect = painter->fontMetrics()
                                       .boundingRect(point.label)
                                       .adjusted(-4, -2, 4, 2)
                                       .translated(screen.toPoint() + QPoint(8, -14));
            painter->fillRect(textRect, QColor(17, 24, 39, 190));
            painter->setPen(QColor(QStringLiteral("#F8FAFC")));
            painter->drawText(textRect, Qt::AlignCenter, point.label);
        }
    }

    if (!infoLines.isEmpty()) {
        QFont baseFont = painter->font();
        baseFont.setPointSize(10);
        QFont boldFont = baseFont;
        boldFont.setBold(true);

        const QFontMetrics fm(baseFont);
        const QFontMetrics fmBold(boldFont);
        const int lineH = fm.height() + 4;
        const int padX = 10;
        const int padY = 8;

        int maxW = 0;
        for (int i = 0; i < infoLines.size(); ++i) {
            const QFontMetrics& metrics = (i == infoLines.size() - 1) ? fmBold : fm;
            maxW = qMax(maxW, metrics.horizontalAdvance(infoLines.at(i)));
        }
        const int panelW = maxW + padX * 2;
        const int panelH = infoLines.size() * lineH + padY * 2;
        const int margin = 12;
        // 工具栏浮在右上角：面板紧贴其下方；空间不足时向上收紧但不越过上边距。
        const int desiredTop = qMax(margin, state.topInset);
        const int panelTop = qMin(desiredTop, qMax(margin, state.viewport.height() - margin - panelH));
        const QRect panelRect(state.viewport.width() - margin - panelW, panelTop, panelW, panelH);

        const QColor panelBg = state.darkTheme ? QColor(17, 24, 39, 215) : QColor(255, 255, 255, 230);
        const QColor panelBorder(6, 182, 212, 140);
        const QColor textNormal =
            state.darkTheme ? QColor(QStringLiteral("#E2E8F0")) : QColor(QStringLiteral("#1E293B"));
        const QColor textHighlight =
            state.darkTheme ? QColor(QStringLiteral("#22D3EE")) : QColor(QStringLiteral("#0891B2"));

        painter->setPen(QPen(panelBorder, 1));
        painter->setBrush(panelBg);
        painter->drawRoundedRect(panelRect, 6, 6);

        int y = panelRect.top() + padY;
        for (int i = 0; i < infoLines.size(); ++i) {
            const bool isLast = (i == infoLines.size() - 1);
            painter->setFont(isLast ? boldFont : baseFont);
            painter->setPen(isLast ? textHighlight : textNormal);
            const QRect lineRect(panelRect.left() + padX, y, panelW - padX * 2, lineH);
            painter->drawText(lineRect, Qt::AlignLeft | Qt::AlignVCenter, infoLines.at(i));
            y += lineH;
        }
        painter->setFont(baseFont);
    }

    painter->restore();
}

void paintRegionOverlay(QPainter* painter, const OverlayProjectionState& state,
                        const QList<std::vector<Eigen::Vector3d>>& polylines, const std::optional<QRectF>& rubberBand) {
    if (!painter || (polylines.isEmpty() && !rubberBand.has_value())) {
        return;
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    if (!polylines.isEmpty()) {
        QPen regionPen(QColor(QStringLiteral("#F59E0B")), 2.0);
        regionPen.setCapStyle(Qt::RoundCap);
        regionPen.setJoinStyle(Qt::RoundJoin);
        painter->setPen(regionPen);
        painter->setBrush(Qt::NoBrush);
        for (const std::vector<Eigen::Vector3d>& polyline : polylines) {
            for (size_t i = 1; i < polyline.size(); ++i) {
                QPointF from;
                QPointF to;
                // 两个端点必须都能投影到视口内，否则这一小段不画（跨到相机背后的线不拉出长线）
                if (!projectToScreen(polyline[i - 1], state, &from) || !projectToScreen(polyline[i], state, &to)) {
                    continue;
                }
                painter->drawLine(from, to);
            }
        }
    }

    if (rubberBand.has_value()) {
        const QRectF band = rubberBand->intersected(QRectF(QPointF(0, 0), QSizeF(state.viewport)));
        if (band.width() < 2.0 && band.height() < 2.0) {
            // 第一角已拾取：画十字标记，提示用户点击第二角。
            const QPointF center = band.center();
            painter->setPen(QPen(QColor(QStringLiteral("#F59E0B")), 2));
            painter->setBrush(QColor(245, 158, 11, 60));
            painter->drawEllipse(center, 5.0, 5.0);
            painter->drawLine(center - QPointF(10, 0), center + QPointF(10, 0));
            painter->drawLine(center - QPointF(0, 10), center + QPointF(0, 10));
        } else {
            painter->setPen(QPen(QColor(QStringLiteral("#F59E0B")), 1, Qt::DashLine));
            painter->setBrush(QColor(245, 158, 11, 30));
            painter->drawRect(band);
        }
    }

    painter->restore();
}

} // namespace DeepLux

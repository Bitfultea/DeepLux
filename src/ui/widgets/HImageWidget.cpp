#include "HImageWidget.h"

#include <QDebug>
#include <QLineF>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QStyle>
#include <QStyleOption>
#include <QUuid>
#include <QWheelEvent>
#include <cmath>

namespace DeepLux {

HImageWidget::HImageWidget(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    // Auto-fill background so stylesheet color is applied before paintEvent
    setAutoFillBackground(true);
    setAttribute(Qt::WA_StyledBackground, true);
}

HImageWidget::~HImageWidget() {}

void HImageWidget::setImage(const QImage& image, bool preserveView) {
    ImageCoordinateProvenance provenance;
    if (!image.isNull()) {
        provenance.sourceImageId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        provenance.sourceSize = image.size();
    }
    setImage(image, provenance, preserveView);
}

void HImageWidget::setImage(const QImage& image, const ImageCoordinateProvenance& provenance, bool preserveView) {
    cancelPendingPointerInput(preserveView);
    const bool hadImage = m_hasImage;
    m_image = image;
    m_cachedPixmap = QPixmap();
    m_hasImage = !image.isNull();
    m_coordinateProvenance = m_hasImage && provenance.isValid() ? provenance : ImageCoordinateProvenance();

    if (m_hasImage) {
        m_imageWidth = image.width();
        m_imageHeight = image.height();
        // 设计 §7.4：后台/周期刷新保留 zoom/offset（不重置 ROI/叠加）；
        // 首次显示、resize、显式适配与模块选择仍走 fit（preserveView=false）。
        if (!preserveView || !hadImage) {
            fitToWindow();
        }
        emit imageLoaded(image);
    } else {
        m_imageWidth = 0;
        m_imageHeight = 0;
        if (hadImage)
            emit imageCleared();
    }

    update();
}

void HImageWidget::clearImage() {
    cancelPendingPointerInput();
    const bool hadImage = m_hasImage;
    m_image = QImage();
    m_cachedPixmap = QPixmap();
    m_coordinateProvenance = ImageCoordinateProvenance();
    m_hasImage = false;
    m_imageWidth = 0;
    m_imageHeight = 0;
    m_zoom = 1.0;
    m_offset = QPointF();
    m_measurementPoints.clear();
    m_measurementLines.clear();
    m_regionPolygons.clear();
    updateTransform();
    update();
    if (hadImage)
        emit imageCleared();
}

void HImageWidget::cancelPendingPointerInput(bool preservePan) {
    const bool wasPanning = m_isPanning;
    m_clickIsLeftButton = false;
    m_isDrawing = false;
    resetRegionEdit();
    m_regionSelecting = false; // 只中止进行中的拖动，框选模式本身保持
    m_regionAwaitingSecondClick = false;
    if (!preservePan)
        m_isPanning = false;
    if (wasPanning && !preservePan)
        unsetCursor();
    update();
}

void HImageWidget::setRegionSelectMode(bool enabled) {
    cancelPendingPointerInput();
    m_regionSelectMode = enabled;
    if (enabled)
        setCursor(Qt::CrossCursor);
    else
        unsetCursor();
    update();
}

void HImageWidget::setRegionPolygons(const QList<QPolygonF>& polygons) {
    m_regionPolygons = polygons;
    if (m_regionEditIndex < 0 || m_regionEditIndex >= m_regionPolygons.size())
        resetRegionEdit();
    update();
}

HImageWidget::RegionHit HImageWidget::hitTestRegion(const QPointF& widgetPoint) const {
    constexpr double handleRadius = 7.0;
    for (int polygonIndex = m_regionPolygons.size() - 1; polygonIndex >= 0; --polygonIndex) {
        const QPolygonF& polygon = m_regionPolygons.at(polygonIndex);
        if (polygon.size() < 3)
            continue;
        const QPolygonF widgetPolygon = m_transform.map(polygon);
        for (int vertexIndex = 0; vertexIndex < widgetPolygon.size(); ++vertexIndex) {
            if (QLineF(widgetPoint, widgetPolygon.at(vertexIndex)).length() <= handleRadius)
                return {polygonIndex, vertexIndex};
        }
    }
    for (int polygonIndex = m_regionPolygons.size() - 1; polygonIndex >= 0; --polygonIndex) {
        const QPolygonF& polygon = m_regionPolygons.at(polygonIndex);
        if (polygon.size() >= 3 && m_transform.map(polygon).containsPoint(widgetPoint, Qt::OddEvenFill))
            return {polygonIndex, -1};
    }
    return {};
}

void HImageWidget::updateRegionCursor(const QPointF& widgetPoint) {
    const RegionHit hit = hitTestRegion(widgetPoint);
    if (hit.vertexIndex >= 0) {
        const QPolygonF polygon = m_regionPolygons.at(hit.polygonIndex);
        const QPointF diagonal = polygon.at(hit.vertexIndex) - polygon.at((hit.vertexIndex + 2) % polygon.size());
        setCursor(diagonal.x() * diagonal.y() >= 0.0 ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
    } else if (hit.polygonIndex >= 0) {
        setCursor(Qt::SizeAllCursor);
    } else {
        setCursor(Qt::CrossCursor);
    }
}

QPolygonF HImageWidget::resizedRegionPolygon(const QPolygonF& polygon, int vertexIndex,
                                             const QPointF& imagePoint) const {
    if (polygon.size() != 4 || vertexIndex < 0 || vertexIndex >= polygon.size())
        return polygon;

    const int oppositeIndex = (vertexIndex + 2) % 4;
    const int adjacentAIndex = (vertexIndex + 1) % 4;
    const int adjacentBIndex = (vertexIndex + 3) % 4;
    const QPointF fixed = polygon.at(oppositeIndex);
    const QPointF edgeA = polygon.at(adjacentAIndex) - fixed;
    const QPointF edgeB = polygon.at(adjacentBIndex) - fixed;
    const double lengthA = std::hypot(edgeA.x(), edgeA.y());
    const double lengthB = std::hypot(edgeB.x(), edgeB.y());
    if (lengthA <= 1e-9 || lengthB <= 1e-9)
        return polygon;

    const QPointF unitA = edgeA / lengthA;
    const QPointF unitB = edgeB / lengthB;
    const QPointF relative = clampedToImage(imagePoint) - fixed;
    const double newLengthA = qMax(1.0, QPointF::dotProduct(relative, unitA));
    const double newLengthB = qMax(1.0, QPointF::dotProduct(relative, unitB));

    QPolygonF resized = polygon;
    resized[adjacentAIndex] = fixed + unitA * newLengthA;
    resized[adjacentBIndex] = fixed + unitB * newLengthB;
    resized[vertexIndex] = fixed + unitA * newLengthA + unitB * newLengthB;
    return resized;
}

void HImageWidget::resetRegionEdit() {
    m_regionEditIndex = -1;
    m_regionEditVertex = -1;
    m_regionEditOriginal.clear();
}

QPointF HImageWidget::clampedToImage(const QPointF& imagePoint) const {
    return QPointF(qBound(0.0, imagePoint.x(), static_cast<double>(m_imageWidth)),
                   qBound(0.0, imagePoint.y(), static_cast<double>(m_imageHeight)));
}

void HImageWidget::setZoom(double factor) {
    factor = qBound(0.1, factor, 20.0);
    if (!qFuzzyCompare(m_zoom, factor)) {
        m_zoom = factor;
        updateTransform();
        update();
        emit zoomChanged(factor);
    }
}

void HImageWidget::fitToWindow() {
    if (!m_hasImage || m_imageWidth <= 0 || m_imageHeight <= 0 || width() <= 0 || height() <= 0)
        return;

    double scaleX = (double) width() / m_imageWidth;
    double scaleY = (double) height() / m_imageHeight;
    m_zoom = qBound(0.05, qMin(scaleX, scaleY) * 0.95, 20.0);

    // 居中
    double imgW = m_imageWidth * m_zoom;
    double imgH = m_imageHeight * m_zoom;
    m_offset = QPointF((width() - imgW) / 2.0, (height() - imgH) / 2.0);

    updateTransform();
    update();
    emit zoomChanged(m_zoom);
}

void HImageWidget::actualSize() {
    m_zoom = 1.0;
    m_offset = QPointF((width() - m_imageWidth) / 2.0, (height() - m_imageHeight) / 2.0);
    updateTransform();
    update();
    emit zoomChanged(m_zoom);
}

void HImageWidget::setRoiMode(RoiType type) {
    cancelPendingPointerInput();
    m_roiMode = type;
}

void HImageWidget::clearRois() {
    m_rois.clear();
    update();
}

void HImageWidget::setMeasurementOverlay(const QList<MeasurementOverlayPoint>& points,
                                         const QList<MeasurementOverlayLine>& lines) {
    m_measurementPoints = points;
    m_measurementLines = lines;
    update();
}

void HImageWidget::clearMeasurementOverlay() {
    m_measurementPoints.clear();
    m_measurementLines.clear();
    update();
}

void HImageWidget::updateTransform() {
    m_transform = QTransform();
    m_transform.translate(m_offset.x(), m_offset.y());
    m_transform.scale(m_zoom, m_zoom);
    m_inverseTransform = m_transform.inverted();
}

QPointF HImageWidget::widgetToImage(const QPointF& widgetPoint) const {
    return m_inverseTransform.map(widgetPoint);
}

QPointF HImageWidget::imageToWidget(const QPointF& imagePoint) const {
    return m_transform.map(imagePoint);
}

QRectF HImageWidget::imageRectInWidget() const {
    return QRectF(m_offset, QSizeF(m_imageWidth * m_zoom, m_imageHeight * m_zoom));
}

void HImageWidget::paintEvent(QPaintEvent* event) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, m_zoom < 1.0);
    painter.setRenderHint(QPainter::TextAntialiasing);

    painter.fillRect(rect(), palette().color(QPalette::Window));

    QStyleOption option;
    option.initFrom(this);
    style()->drawPrimitive(QStyle::PE_Widget, &option, &painter, this);

    if (m_hasImage) {
        // 按视口可见脏区域裁切源矩形，并用原生 QPixmap 缓存加速绘制。
        const QRectF fullTarget = imageRectInWidget();
        const QRectF clipRect = event ? QRectF(event->rect()).intersected(QRectF(rect())) : QRectF(rect());
        const QRectF visibleTarget = fullTarget.intersected(clipRect);
        if (!visibleTarget.isEmpty() && m_imageWidth > 0 && m_imageHeight > 0) {
            if (m_cachedPixmap.isNull()) {
                m_cachedPixmap = QPixmap::fromImage(m_image);
            }
            const QRectF sourceRect =
                m_inverseTransform.mapRect(visibleTarget).intersected(QRectF(0.0, 0.0, m_imageWidth, m_imageHeight));
            if (!sourceRect.isEmpty()) {
                const QRectF snappedTarget = m_transform.mapRect(sourceRect);
                if (!m_cachedPixmap.isNull()) {
                    painter.drawPixmap(snappedTarget, m_cachedPixmap, sourceRect);
                } else {
                    painter.drawImage(snappedTarget, m_image, sourceRect);
                }
            }
        }

        // 绘制 ROI
        painter.setPen(QPen(Qt::green, 1));
        for (const RoiData& roi : m_rois) {
            QPointF p1 = imageToWidget(QPointF(roi.x1, roi.y1));
            QPointF p2 = imageToWidget(QPointF(roi.x2, roi.y2));
            painter.drawRect(QRectF(p1, p2).normalized());
        }

        // 绘制中的 ROI
        if (m_isDrawing) {
            painter.setPen(QPen(Qt::yellow, 2, Qt::DashLine));
            QPointF p1 = imageToWidget(m_drawStart);
            QPointF p2 = imageToWidget(m_drawEnd);
            painter.drawRect(QRectF(p1, p2).normalized());
        }

        // 裁剪区域预览（琥珀色多边形）与框选中的橡皮筋
        painter.save();
        painter.setClipRect(imageRectInWidget());
        if (!m_regionPolygons.isEmpty()) {
            painter.setPen(QPen(QColor("#F59E0B"), 2));
            painter.setBrush(QColor(245, 158, 11, 40));
            for (const QPolygonF& polygon : m_regionPolygons) {
                if (polygon.size() < 3)
                    continue;
                const QPolygonF widgetPolygon = m_transform.map(polygon);
                painter.drawPolygon(widgetPolygon);
                if (m_regionSelectMode) {
                    painter.setBrush(QColor("#FFF7ED"));
                    painter.setPen(QPen(QColor("#B45309"), 1));
                    for (const QPointF& vertex : widgetPolygon)
                        painter.drawRect(QRectF(vertex - QPointF(3, 3), QSizeF(6, 6)));
                    painter.setBrush(QColor(245, 158, 11, 40));
                    painter.setPen(QPen(QColor("#F59E0B"), 2));
                }
            }
        }
        if (m_regionSelecting) {
            painter.setPen(QPen(QColor("#F59E0B"), 1, Qt::DashLine));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(QRectF(imageToWidget(m_regionStart), imageToWidget(m_regionEnd)).normalized());
        } else if (m_regionAwaitingSecondClick) {
            const QPointF marker = imageToWidget(m_regionStart);
            painter.setPen(QPen(QColor("#F59E0B"), 2));
            painter.setBrush(QColor(245, 158, 11, 60));
            painter.drawEllipse(marker, 5.0, 5.0);
            painter.drawLine(marker - QPointF(10, 0), marker + QPointF(10, 0));
            painter.drawLine(marker - QPointF(0, 10), marker + QPointF(0, 10));
        }
        painter.restore();

        if (!m_measurementLines.isEmpty() || !m_measurementPoints.isEmpty()) {
            QPen linePen(QColor("#06B6D4"), 2.0);
            linePen.setCosmetic(true);
            painter.setPen(linePen);
            painter.setBrush(Qt::NoBrush);
            for (const MeasurementOverlayLine& line : m_measurementLines) {
                const QPointF p1 = imageToWidget(line.p1);
                const QPointF p2 = imageToWidget(line.p2);
                painter.drawLine(p1, p2);
                if (!line.label.isEmpty()) {
                    const QPointF mid = (p1 + p2) / 2.0;
                    QPointF dir = p2 - p1;
                    qreal len = sqrt(dir.x() * dir.x() + dir.y() * dir.y());
                    QPointF normal(-dir.y(), dir.x());
                    if (len > 1.0) {
                        normal /= len;
                    } else {
                        normal = QPointF(0, -1);
                    }
                    const QPointF labelPos = mid + normal * 14;

                    QFont font = painter.font();
                    font.setBold(true);
                    font.setPointSize(9);
                    painter.setFont(font);
                    const QRectF textRect = painter.boundingRect(QRectF(), Qt::AlignCenter, line.label);
                    const QRectF bgRect = textRect.translated(labelPos - textRect.center()).adjusted(-5, -3, 5, 3);

                    painter.setBrush(QColor(15, 23, 42, 200));
                    painter.setPen(QPen(QColor("#06B6D4"), 1));
                    painter.drawRoundedRect(bgRect, 4, 4);

                    painter.setPen(QColor("#E0F2FE"));
                    painter.drawText(bgRect, Qt::AlignCenter, line.label);
                    painter.setPen(linePen);
                    painter.setBrush(Qt::NoBrush);
                }
            }

            QFont labelFont = painter.font();
            labelFont.setBold(true);
            labelFont.setPointSize(9);
            painter.setFont(labelFont);
            for (const MeasurementOverlayPoint& point : m_measurementPoints) {
                const QPointF widgetPoint = imageToWidget(point.pos);
                painter.setPen(QPen(QColor("#111827"), 2));
                painter.setBrush(QColor("#F59E0B"));
                painter.drawEllipse(widgetPoint, 5.5, 5.5);
                if (!point.label.isEmpty()) {
                    const QPointF textPos = widgetPoint + QPointF(9, -6);
                    painter.setPen(QColor(0, 0, 0, 200));
                    painter.drawText(textPos + QPointF(1, 1), point.label);
                    painter.setPen(QColor("#FEF3C7"));
                    painter.drawText(textPos, point.label);
                }
            }
        }

        return;
    }

    const QColor background = palette().color(QPalette::Window);
    const bool isLight = background.lightness() > 128;
    const QColor primary = isLight ? QColor("#4b5563") : QColor("#d1d5db");
    const QColor secondary = isLight ? QColor("#6b7280") : QColor("#9ca3af");

    QFont titleFont = painter.font();
    titleFont.setPointSize(rect().width() < 360 ? qMax(9, titleFont.pointSize()) : qMax(10, titleFont.pointSize() + 1));
    titleFont.setBold(true);

    QRect titleRect = rect().adjusted(24, 0, -24, 0);
    titleRect.setHeight(rect().width() < 360 ? 56 : 34);
    titleRect.moveCenter(QPoint(rect().center().x(), rect().center().y() - 14));

    painter.setPen(primary);
    painter.setFont(titleFont);
    painter.drawText(titleRect, Qt::AlignCenter | Qt::TextWordWrap, tr("拖入图像或点云，或运行流程后显示结果"));

    QFont hintFont = painter.font();
    hintFont.setBold(false);
    hintFont.setPointSize(qMax(9, hintFont.pointSize() - 1));
    painter.setFont(hintFont);
    painter.setPen(secondary);
    QRect hintRect = titleRect.translated(0, rect().width() < 360 ? 54 : 30);
    hintRect.setHeight(48);
    painter.drawText(hintRect, Qt::AlignCenter | Qt::TextWordWrap, tr("支持图片、PLY/TIFF 点云和流程模块输出"));
}

void HImageWidget::resizeEvent(QResizeEvent* event) {
    Q_UNUSED(event)
    if (m_hasImage) {
        fitToWindow();
    }
}

void HImageWidget::mousePressEvent(QMouseEvent* event) {
    // 框选模式优先接管左键：不进入 ROI 绘制，也不触发点击拾取
    if (m_regionSelectMode && m_hasImage && event->button() == Qt::LeftButton) {
        if (!imageRectInWidget().contains(event->pos()))
            return;
        const QPointF imagePoint = clampedToImage(widgetToImage(event->pos()));
        if (m_regionAwaitingSecondClick) {
            // 两次单击定矩形：第一角已在 m_regionStart，第二角即当前点。
            const QRectF region = QRectF(m_regionStart, imagePoint).normalized();
            m_regionAwaitingSecondClick = false;
            m_regionSelecting = false;
            update();
            if (region.width() >= 1.0 && region.height() >= 1.0)
                emit regionSelected(region);
            return;
        }
        const RegionHit hit = hitTestRegion(event->pos());
        if (hit.polygonIndex >= 0) {
            m_regionEditIndex = hit.polygonIndex;
            m_regionEditVertex = hit.vertexIndex;
            m_regionEditStart = imagePoint;
            m_regionEditOriginal = m_regionPolygons.at(hit.polygonIndex);
            updateRegionCursor(event->pos());
            return;
        }
        m_regionSelecting = true;
        m_regionAwaitingSecondClick = false;
        m_regionPressPos = event->pos();
        m_regionStart = imagePoint;
        m_regionEnd = m_regionStart;
        update();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        m_clickPressPos = event->pos();
        m_clickIsLeftButton = m_hasImage && imageRectInWidget().contains(event->pos());
    }

    if (event->button() == Qt::LeftButton && m_roiMode != RoiType::None && m_hasImage) {
        if (!imageRectInWidget().contains(event->pos()))
            return;
        m_isDrawing = true;
        m_drawStart = widgetToImage(event->pos());
        m_drawEnd = m_drawStart;
    } else if (event->button() == Qt::MiddleButton) {
        m_isPanning = true;
        m_panStart = event->pos();
        setCursor(Qt::ClosedHandCursor);
    }
}

void HImageWidget::mouseMoveEvent(QMouseEvent* event) {
    if (m_hasImage) {
        QPointF imgPos = widgetToImage(event->pos());
        emit mouseMoved(imgPos);
    }

    if (m_regionEditIndex >= 0 && m_regionEditIndex < m_regionPolygons.size()) {
        QPolygonF edited;
        if (m_regionEditVertex >= 0) {
            edited = resizedRegionPolygon(m_regionEditOriginal, m_regionEditVertex, widgetToImage(event->pos()));
        } else {
            QPointF delta = widgetToImage(event->pos()) - m_regionEditStart;
            const QRectF bounds = m_regionEditOriginal.boundingRect();
            const qreal minDx = -bounds.left();
            const qreal maxDx = m_imageWidth - bounds.right();
            const qreal minDy = -bounds.top();
            const qreal maxDy = m_imageHeight - bounds.bottom();
            delta.setX(minDx <= maxDx ? qBound(minDx, delta.x(), maxDx) : 0.0);
            delta.setY(minDy <= maxDy ? qBound(minDy, delta.y(), maxDy) : 0.0);
            edited = m_regionEditOriginal.translated(delta);
        }
        m_regionPolygons[m_regionEditIndex] = edited;
        update();
        return;
    }

    if (m_regionSelecting) {
        m_regionEnd = clampedToImage(widgetToImage(event->pos()));
        update();
        return;
    }

    if (m_isDrawing) {
        m_drawEnd = widgetToImage(event->pos());
        update();
    } else if (m_isPanning) {
        QPointF delta = event->pos() - m_panStart;
        m_offset += delta;
        m_panStart = event->pos();
        updateTransform();
        update();
    } else if (m_regionSelectMode && !(event->buttons() & (Qt::LeftButton | Qt::RightButton | Qt::MiddleButton))) {
        updateRegionCursor(event->pos());
    }
}

void HImageWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && m_regionEditIndex >= 0) {
        const int editedIndex = m_regionEditIndex;
        const QPolygonF edited = editedIndex < m_regionPolygons.size() ? m_regionPolygons.at(editedIndex) : QPolygonF();
        const bool changed = edited.size() >= 3 && edited != m_regionEditOriginal;
        resetRegionEdit();
        setCursor(Qt::CrossCursor);
        update();
        if (changed)
            emit regionEdited(editedIndex, edited);
        return;
    }

    if (event->button() == Qt::LeftButton && m_regionSelecting) {
        m_regionSelecting = false;
        const QRectF region = QRectF(m_regionStart, m_regionEnd).normalized();
        const QPointF delta = event->pos() - m_regionPressPos;
        if (std::hypot(delta.x(), delta.y()) < 6.0) {
            // 短按当作"拾取第一个角点"，等待第二次单击；仍留在框选会话中。
            m_regionAwaitingSecondClick = true;
            m_regionStart = clampedToImage(widgetToImage(event->pos()));
            update();
            return;
        }
        update();
        // 小于 1×1 像素的拖动视为误触，不产生裁剪框
        if (region.width() >= 1.0 && region.height() >= 1.0)
            emit regionSelected(region);
        return;
    }

    if (event->button() == Qt::LeftButton) {
        if (m_clickIsLeftButton) {
            QPointF delta = event->pos() - m_clickPressPos;
            double dist = std::sqrt(delta.x() * delta.x() + delta.y() * delta.y());
            if (dist < 5.0 && m_hasImage && m_roiMode == RoiType::None && imageRectInWidget().contains(event->pos())) {
                QPointF imgPos = widgetToImage(event->pos());
                emit imageClicked(imgPos);
            }
        }
        m_clickIsLeftButton = false;
    }

    if (event->button() == Qt::LeftButton && m_isDrawing) {
        m_isDrawing = false;
        const QPointF end = widgetToImage(event->pos());
        m_drawEnd = QPointF(qBound(0.0, end.x(), static_cast<double>(m_imageWidth - 1)),
                            qBound(0.0, end.y(), static_cast<double>(m_imageHeight - 1)));
        const bool degenerateRectangle =
            (m_roiMode == RoiType::Rectangle1 || m_roiMode == RoiType::Rectangle2) &&
            (qFuzzyIsNull(m_drawEnd.x() - m_drawStart.x()) || qFuzzyIsNull(m_drawEnd.y() - m_drawStart.y()));
        if (QLineF(m_drawStart, m_drawEnd).length() <= 0.0 || degenerateRectangle) {
            update();
            return;
        }

        RoiData roi;
        roi.type = m_roiMode;
        roi.x1 = m_drawStart.x();
        roi.y1 = m_drawStart.y();
        roi.x2 = m_drawEnd.x();
        roi.y2 = m_drawEnd.y();

        m_rois.append(roi);
        emit roiCreated(roi);
        update();
    } else if (event->button() == Qt::MiddleButton) {
        m_isPanning = false;
        unsetCursor();
    }
}

void HImageWidget::wheelEvent(QWheelEvent* event) {
    if (!m_hasImage)
        return;

    double delta = event->angleDelta().y() / 120.0;
    double factor = 1.0 + delta * 0.1;

    QPointF mousePos = event->position();
    QPointF imgPos = widgetToImage(mousePos);

    setZoom(m_zoom * factor);

    // 保持鼠标位置不变
    QPointF newWidgetPos = imageToWidget(imgPos);
    m_offset += mousePos - newWidgetPos;
    updateTransform();
    update();
}

} // namespace DeepLux

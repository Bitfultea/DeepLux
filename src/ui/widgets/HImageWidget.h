#pragma once

#include "core/model/ImageData.h"

#include <QImage>
#include <QList>
#include <QPixmap>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QString>
#include <QTransform>
#include <QWidget>

namespace DeepLux {

enum class RoiType { None, Rectangle1, Rectangle2, Circle, Line, Point };

struct RoiData {
    RoiType type = RoiType::None;
    QString name;
    double x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};

struct MeasurementOverlayPoint {
    QPointF pos;
    QString label;
};

struct MeasurementOverlayLine {
    QPointF p1;
    QPointF p2;
    QString label;
};

class HImageWidget : public QWidget {
    Q_OBJECT

public:
    explicit HImageWidget(QWidget* parent = nullptr);
    ~HImageWidget() override;

    /**
     * @brief 设置显示图像
     * @param preserveView true 表示后台/周期刷新：保留用户缩放、平移与 ROI/叠加，
     *        不重新适配窗口；首次显示、控件 resize、用户显式“适配”、点击模块选择传 false。
     */
    void setImage(const QImage& image, bool preserveView = false);
    void setImage(const QImage& image, const ImageCoordinateProvenance& provenance, bool preserveView = false);
    void clearImage();
    void cancelPendingPointerInput(bool preservePan = false);
    bool hasImage() const {
        return m_hasImage;
    }
    QImage currentImage() const {
        return m_image;
    }
    ImageCoordinateProvenance coordinateProvenance() const {
        return m_coordinateProvenance;
    }

    int imageWidth() const {
        return m_imageWidth;
    }
    int imageHeight() const {
        return m_imageHeight;
    }

    void setZoom(double factor);
    double zoom() const {
        return m_zoom;
    }
    void fitToWindow();
    void actualSize();

    void setRoiMode(RoiType type);
    RoiType roiMode() const {
        return m_roiMode;
    }
    void clearRois();
    QList<RoiData> rois() const {
        return m_rois;
    }
    void setMeasurementOverlay(const QList<MeasurementOverlayPoint>& points,
                               const QList<MeasurementOverlayLine>& lines);
    void clearMeasurementOverlay();
    QList<MeasurementOverlayPoint> measurementPoints() const {
        return m_measurementPoints;
    }
    QList<MeasurementOverlayLine> measurementLines() const {
        return m_measurementLines;
    }

    // 栅格框选：左键在图像上拖出矩形，松开后发出 regionSelected（图像局部像素坐标，
    // 已夹取到图像范围）；2D 视图下的裁剪矩形输入走这里，不与 ROI/点击拾取混用。
    void setRegionSelectMode(bool enabled);
    bool regionSelectMode() const {
        return m_regionSelectMode;
    }
    // 图像局部像素坐标的多边形叠加（裁剪矩形预览）；与测量叠加是独立通道。
    void setRegionPolygons(const QList<QPolygonF>& polygons);
    QList<QPolygonF> regionPolygons() const {
        return m_regionPolygons;
    }

    QPointF widgetToImage(const QPointF& widgetPoint) const;
    QPointF imageToWidget(const QPointF& imagePoint) const;

signals:
    void imageLoaded(const QImage& image);
    void imageCleared();
    void zoomChanged(double factor);
    void roiCreated(const RoiData& roi);
    void mouseMoved(const QPointF& imagePoint);
    void imageClicked(const QPointF& imagePoint);
    void regionSelected(const QRectF& imageRect);
    void regionEdited(int index, const QPolygonF& imagePolygon);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

private:
    void updateTransform();
    QRectF imageRectInWidget() const;
    QPointF clampedToImage(const QPointF& imagePoint) const;
    struct RegionHit {
        int polygonIndex = -1;
        int vertexIndex = -1;
    };
    RegionHit hitTestRegion(const QPointF& widgetPoint) const;
    void updateRegionCursor(const QPointF& widgetPoint);
    QPolygonF resizedRegionPolygon(const QPolygonF& polygon, int vertexIndex, const QPointF& imagePoint) const;
    void resetRegionEdit();

    QImage m_image;
    QPixmap m_cachedPixmap;
    ImageCoordinateProvenance m_coordinateProvenance;
    bool m_hasImage = false;
    int m_imageWidth = 0;
    int m_imageHeight = 0;

    double m_zoom = 1.0;
    QPointF m_offset;
    QTransform m_transform;
    QTransform m_inverseTransform;

    RoiType m_roiMode = RoiType::None;
    QList<RoiData> m_rois;
    QList<MeasurementOverlayPoint> m_measurementPoints;
    QList<MeasurementOverlayLine> m_measurementLines;

    bool m_isDrawing = false;
    QPointF m_drawStart;
    QPointF m_drawEnd;

    bool m_isPanning = false;
    QPointF m_panStart;

    bool m_regionSelectMode = false;
    bool m_regionSelecting = false;
    bool m_regionAwaitingSecondClick = false; // 单击定第一角后等待第二角
    QPointF m_regionStart;
    QPointF m_regionEnd;
    QPointF m_regionPressPos; // 用于区分单击与拖动（控件坐标）
    QList<QPolygonF> m_regionPolygons;
    int m_regionEditIndex = -1;
    int m_regionEditVertex = -1;
    QPointF m_regionEditStart;
    QPolygonF m_regionEditOriginal;

    // Click detection for coordinate picking
    QPointF m_clickPressPos;
    bool m_clickIsLeftButton = false;
};

} // namespace DeepLux

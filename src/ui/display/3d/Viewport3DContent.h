#pragma once

#include "../IViewportContent.h"
#include "CameraController.h"
#include "IPointCloudRenderer.h"
#include "MeasurementOverlayPainter.h"
#include "PointCloudRendererOpenGL.h"

#include <Eigen/Core>
#include <QList>
#include <QMatrix4x4>
#include <QOpenGLWidget>
#include <QPointer>
#include <QRectF>
#include <QString>
#include <QTimer>
#include <QVector3D>
#include <optional>
#include <vector>

namespace DeepLux {

/**
 * @brief 3D 视口内容 Widget
 *
 * 基于 QOpenGLWidget 实现 3D 点云渲染
 * 实现 IViewportContent 接口
 */
class Viewport3DContent : public QOpenGLWidget, public IViewportContent {
    Q_OBJECT

public:
    explicit Viewport3DContent(QWidget* parent = nullptr);
    ~Viewport3DContent() override;

    // IViewportContent
    void displayData(const DisplayData& data) override;
    void clearDisplay() override;
    QWidget* toolbarExtension() override {
        return nullptr;
    }
    QWidget* widget() override {
        return this;
    }

    // 渲染模式
    ColorMode renderMode() const {
        return m_renderMode;
    }
    void setRenderMode(ColorMode mode);
    void setPointSize(float size);
    float pointSize() const {
        return m_pointSize;
    }
    void setMeasurementOverlay(const QList<MeasurementOverlayPoint3D>& points,
                               const QList<MeasurementOverlayLine3D>& lines,
                               const QList<MeasurementOverlayFace3D>& faces = {});
    void clearMeasurementOverlay();
    QList<MeasurementOverlayPoint3D> measurementPoints3D() const {
        return m_measurementPoints;
    }
    QList<MeasurementOverlayLine3D> measurementLines3D() const {
        return m_measurementLines;
    }
    QList<MeasurementOverlayFace3D> measurementFaces3D() const {
        return m_measurementFaces;
    }
    QStringList measurementInfoPanel() const {
        return m_infoPanelLines;
    }
    // 测量结果信息面板（视口右上角固定位置）
    void setMeasurementInfoPanel(const QStringList& lines);
    void clearMeasurementInfoPanel();

    // 当前点云的世界 XY 包围盒（用于让拟合平面网格随点云范围变化）
    bool hasCloudBounds() const {
        return m_hasBbox;
    }
    std::optional<QRectF> cloudBounds() const {
        if (!m_hasBbox)
            return std::nullopt;
        return QRectF(m_bboxMin.x(), m_bboxMin.y(), m_bboxMax.x() - m_bboxMin.x(), m_bboxMax.y() - m_bboxMin.y());
    }

    OverlayProjectionState overlayProjectionState() const;
    void refreshOverlayMatrices();

    void setPickMode(bool enabled) {
        m_pickMode = enabled;
        if (!enabled)
            m_hasPendingLeftPress = false;
    }

    // 世界点 → 本控件坐标；相机矩阵取最近一次绘制用的值（调用前可先 refreshOverlayMatrices）。
    bool projectToScreen(const Eigen::Vector3d& worldPos, QPointF* screenPos) const;

    // 栅格框选：框选模式下左键拖出屏幕矩形而不旋转相机，松开后发出 screenRegionSelected
    // （本控件坐标）。3D 视图下的裁剪矩形输入走这里，由 ViewportWidget 换算为像素范围。
    void setRegionSelectMode(bool enabled);
    bool regionSelectMode() const {
        return m_regionSelectMode;
    }
    std::optional<QRectF> regionRubberBand() const; // 仅拖动期间有值

    // 世界坐标折线叠加（裁剪矩形贴在栅格点云表面）；与测量叠加是独立通道，
    // 测量叠加的清除/刷新不会影响它。
    void setRegionPolylines(const QList<std::vector<Eigen::Vector3d>>& polylines);
    QList<std::vector<Eigen::Vector3d>> regionPolylines() const {
        return m_regionPolylines;
    }

public slots:
    void resetCamera();

    // LOD 控制
    void setLODEnabled(bool enabled);
    bool isLODEnabled() const;
    int currentLODLevel() const {
        return m_renderer ? m_renderer->currentLODLevel() : 0;
    }
    void applyTheme(bool isDark);

signals:
    void pointClicked(int index, const QVector3D& point);
    void point3DClicked(const QVector3D& worldPos);
    void point3DWorldClicked(double x, double y, double z);
    void screenRegionSelected(const QRectF& widgetRect);
    void overlayStateChanged();

protected:
    // QOpenGLWidget
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;

    // 鼠标事件
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

private:
    void updateMatrices();
    void beginInteraction();
    void endInteraction();
    void flushPendingInteraction();
    bool projectToScreen(const QVector3D& worldPos, QPointF* screenPos) const;
    void drawMeasurementOverlay();

    std::unique_ptr<PointCloudRendererOpenGL> m_renderer;
    PointCloudGPUBuffer m_gpuBuffer;
    CameraController m_camera;
    ColorMode m_renderMode = ColorMode::BlinnPhong;
    float m_pointSize = 2.0f;

    QMatrix4x4 m_projectionMatrix;
    QMatrix4x4 m_viewMatrix;

    bool m_needsUpdate = true;
    QPoint m_lastMousePos;
    QPoint m_pendingMouseDelta;
    Qt::MouseButtons m_pendingMouseButtons = Qt::NoButton;
    QTimer m_interactionTimer;
    bool m_isInteracting = false;
    bool m_lodEnabled = true;

    QVector3D m_bboxMin;
    QVector3D m_bboxMax;
    bool m_hasBbox = false;
    bool m_isDarkTheme = true;

    // 最近显示的3D点（用于 Ctrl+Click 坐标拾取）
    std::vector<QVector3D> m_lastPoints;
    std::vector<Eigen::Vector3d> m_lastWorldPoints;
    QList<MeasurementOverlayPoint3D> m_measurementPoints;
    QList<MeasurementOverlayLine3D> m_measurementLines;
    QList<MeasurementOverlayFace3D> m_measurementFaces;
    QStringList m_infoPanelLines;
    bool m_pickMode = false;
    bool m_hasPendingLeftPress = false;
    QPoint m_pickPressPos;

    bool m_regionSelectMode = false;
    bool m_regionSelecting = false;
    bool m_regionAwaitingSecondClick = false;
    QPoint m_regionStart;
    QPoint m_regionCurrent;
    QList<std::vector<Eigen::Vector3d>> m_regionPolylines;
    mutable QPointer<QWidget> m_cachedToolbarParent;
    mutable QPointer<QWidget> m_cachedViewportToolbar;
};

} // namespace DeepLux

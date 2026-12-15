#include "Viewport3DContent.h"

#include "PointCloudGPUBuffer.h"

#include <QDebug>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QPainter>
#include <QToolBar>
#include <algorithm>
#include <cmath>

namespace DeepLux {

Viewport3DContent::Viewport3DContent(QWidget* parent)
    : QOpenGLWidget(parent), m_renderer(nullptr), m_needsUpdate(true), m_lodEnabled(true) {
    // 显式设置 format — 有些系统需要 widget-level format，并启用 4x MSAA 改善 3D 边缘质量
    QSurfaceFormat fmt;
    fmt.setDepthBufferSize(24);
    fmt.setStencilBufferSize(8);
    fmt.setSamples(4);
    setFormat(fmt);

    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setContextMenuPolicy(Qt::NoContextMenu);

    m_interactionTimer.setSingleShot(true);
    m_interactionTimer.setInterval(16);
    connect(&m_interactionTimer, &QTimer::timeout, this, &Viewport3DContent::flushPendingInteraction);
}

Viewport3DContent::~Viewport3DContent() {
    if (context() && context()->isValid()) {
        makeCurrent();
        if (QOpenGLContext::currentContext()) {
            m_renderer.reset(); // 清理渲染器资源
            doneCurrent();
            return;
        }
        doneCurrent();
    }
    m_renderer.reset();
}

void Viewport3DContent::initializeGL() {
    if (!m_renderer) {
        m_renderer = std::make_unique<PointCloudRendererOpenGL>();
    }
    // 监听 OpenGL 上下文销毁（例如 dock 浮动/重新挂接导致重建），提前释放旧 VBO/Shader 并重置状态。
    if (QOpenGLContext* ctx = context()) {
        connect(
            ctx, &QOpenGLContext::aboutToBeDestroyed, this,
            [this]() {
                if (!m_renderer)
                    return;
                makeCurrent();
                m_renderer->releaseGLResources();
                doneCurrent();
            },
            Qt::UniqueConnection);
    }
    m_renderer->setPointSize(m_pointSize * static_cast<float>(devicePixelRatioF()));
    m_renderer->setBackgroundColor(m_isDarkTheme ? QColor("#12151a") : QColor("#f0f0f0"));
    m_renderer->setUniformColor(m_isDarkTheme ? QColor("#E2E8F0") : QColor("#334155"));
    m_renderer->initializeGL();

    if (m_hasBbox) {
        m_camera.frameData(m_bboxMin, m_bboxMax);
    } else {
        m_camera.reset();
    }
    updateMatrices();
    emit overlayStateChanged();
}

void Viewport3DContent::resizeGL(int w, int h) {
    if (h == 0)
        h = 1;
    glViewport(0, 0, w, h);
    if (m_renderer) {
        m_renderer->setPointSize(m_pointSize * static_cast<float>(devicePixelRatioF()));
    }
    updateMatrices();
    m_needsUpdate = true;
}

void Viewport3DContent::paintGL() {
    if (!m_renderer)
        return;

    // 更新矩阵
    if (m_needsUpdate) {
        updateMatrices();
        m_needsUpdate = false;
    }

    // 更新 LOD（基于相机距离）
    if (m_lodEnabled) {
        float distance = m_camera.distance();
        m_renderer->updateLODForDistance(distance);
    }

    // 渲染
    m_renderer->render(m_viewMatrix, m_projectionMatrix);
}

void Viewport3DContent::displayData(const DisplayData& data) {
    m_hasPendingLeftPress = false;
    const auto* pcData = data.pointCloudData();
    if (!pcData || pcData->isEmpty()) {
        clearDisplay();
        return;
    }

    // initializeGL 可能尚未运行（QOpenGLWidget 首次 show 时触发）
    if (!m_renderer) {
        m_renderer = std::make_unique<PointCloudRendererOpenGL>();
    }

    // 转换为 GPU 缓冲区
    m_gpuBuffer.fromPointCloudData(*pcData);

    if (!pcData->points.empty()) {
        auto& pts = pcData->points;
        Eigen::Vector3d mn = pts[0], mx = pts[0];
        m_lastPoints.clear();
        m_lastWorldPoints.clear();
        m_lastPoints.reserve(pts.size());
        m_lastWorldPoints.reserve(pts.size());
        for (size_t i = 0; i < pts.size(); ++i) {
            if (i > 0) {
                mn = mn.cwiseMin(pts[i]);
                mx = mx.cwiseMax(pts[i]);
            }
            m_lastPoints.push_back(QVector3D(static_cast<float>(pts[i].x()), static_cast<float>(pts[i].y()),
                                             static_cast<float>(pts[i].z())));
            m_lastWorldPoints.push_back(pts[i]);
        }
        m_bboxMin = QVector3D(static_cast<float>(mn.x()), static_cast<float>(mn.y()), static_cast<float>(mn.z()));
        m_bboxMax = QVector3D(static_cast<float>(mx.x()), static_cast<float>(mx.y()), static_cast<float>(mx.z()));
        m_hasBbox = true;
        m_camera.frameData(m_bboxMin, m_bboxMax);
    } else {
        m_hasBbox = false;
        m_lastPoints.clear();
        m_lastWorldPoints.clear();
    }

    if (m_renderer) {
        m_renderer->setPointCloud(m_gpuBuffer, m_lodEnabled);
        m_renderer->setLODEnabled(m_lodEnabled);
        m_renderer->setColorMode(m_renderMode);
    }

    m_needsUpdate = true;
    // frameData 改写了相机取景；overlay 收到 overlayStateChanged 会立即重绘，
    // 而矩阵原本只在 paintGL 更新，会先用旧取景投影 → 拟合平面与点云错位。
    // 这里先同步矩阵，保证叠加层与点云始终同一投影。
    updateMatrices();
    update();
    emit overlayStateChanged();
}

void Viewport3DContent::setRenderMode(ColorMode mode) {
    if (m_renderMode != mode) {
        m_renderMode = mode;
        if (m_renderer) {
            m_renderer->setColorMode(mode);
            m_needsUpdate = true;
            update();
        }
    }
}

void Viewport3DContent::setPointSize(float size) {
    const float clampedSize = std::clamp(size, 1.0f, 8.0f);
    if (m_pointSize == clampedSize) {
        return;
    }
    m_pointSize = clampedSize;
    if (m_renderer) {
        m_renderer->setPointSize(m_pointSize * static_cast<float>(devicePixelRatioF()));
        update();
    }
}

void Viewport3DContent::clearDisplay() {
    m_hasPendingLeftPress = false;
    m_lastPoints.clear();
    m_lastWorldPoints.clear();
    m_hasBbox = false;
    m_gpuBuffer.clear();
    if (m_renderer) {
        if (context()) {
            makeCurrent();
            m_renderer->clear();
            doneCurrent();
        } else {
            m_renderer->clear();
        }
    }
    clearMeasurementOverlay();
    m_needsUpdate = true;
    update();
}

void Viewport3DContent::setMeasurementOverlay(const QList<MeasurementOverlayPoint3D>& points,
                                              const QList<MeasurementOverlayLine3D>& lines,
                                              const QList<MeasurementOverlayFace3D>& faces) {
    m_measurementPoints = points;
    m_measurementLines = lines;
    m_measurementFaces = faces;
    update();
    emit overlayStateChanged();
}

void Viewport3DContent::clearMeasurementOverlay() {
    if (m_measurementPoints.isEmpty() && m_measurementLines.isEmpty() && m_measurementFaces.isEmpty() &&
        m_infoPanelLines.isEmpty()) {
        return;
    }
    m_measurementPoints.clear();
    m_measurementLines.clear();
    m_measurementFaces.clear();
    m_infoPanelLines.clear();
    update();
    emit overlayStateChanged();
}

void Viewport3DContent::setMeasurementInfoPanel(const QStringList& lines) {
    m_infoPanelLines = lines;
    update();
    emit overlayStateChanged();
}

void Viewport3DContent::clearMeasurementInfoPanel() {
    if (m_infoPanelLines.isEmpty()) {
        return;
    }
    m_infoPanelLines.clear();
    update();
    emit overlayStateChanged();
}

void Viewport3DContent::resetCamera() {
    if (m_hasBbox) {
        m_camera.frameData(m_bboxMin, m_bboxMax);
    } else {
        m_camera.reset();
    }
    updateMatrices();
    m_needsUpdate = true;
    update();
    emit overlayStateChanged();
}

void Viewport3DContent::applyTheme(bool isDark) {
    m_isDarkTheme = isDark;
    if (m_renderer) {
        m_renderer->setBackgroundColor(isDark ? QColor("#12151a") : QColor("#f0f0f0"));
        m_renderer->setUniformColor(isDark ? QColor("#E2E8F0") : QColor("#334155"));
    }
    update();
    emit overlayStateChanged();
}

void Viewport3DContent::setLODEnabled(bool enabled) {
    if (m_lodEnabled != enabled) {
        m_lodEnabled = enabled;
        if (m_renderer) {
            m_renderer->setLODEnabled(enabled);
        }
    }
}

bool Viewport3DContent::isLODEnabled() const {
    return m_lodEnabled;
}

void Viewport3DContent::updateMatrices() {
    float aspect = static_cast<float>(width()) / static_cast<float>(height());
    if (height() == 0)
        aspect = 1.0f;

    m_projectionMatrix = m_camera.projectionMatrix(aspect);
    m_viewMatrix = m_camera.viewMatrix();
}

OverlayProjectionState Viewport3DContent::overlayProjectionState() const {
    OverlayProjectionState state;
    state.view = m_viewMatrix;
    state.projection = m_projectionMatrix;
    state.viewport = size();
    state.darkTheme = m_isDarkTheme;

    // ViewportWidget 的浮动工具栏是父控件的直接子对象；换算到本控件坐标后留出下方空间（缓存查找结果，避免每帧
    // findChild）。
    QWidget* directParent = parentWidget();
    if (directParent != m_cachedToolbarParent) {
        m_cachedToolbarParent = directParent;
        m_cachedViewportToolbar.clear();
        for (QWidget* parent = directParent; parent; parent = parent->parentWidget()) {
            if (QToolBar* toolbar =
                    parent->findChild<QToolBar*>(QStringLiteral("ViewportToolBar"), Qt::FindDirectChildrenOnly)) {
                m_cachedViewportToolbar = toolbar;
                break;
            }
        }
    }
    if (QWidget* toolbar = m_cachedViewportToolbar.data(); toolbar && toolbar->isVisible()) {
        if (QWidget* toolbarParent = toolbar->parentWidget()) {
            const QPoint toolbarBottom = toolbar->mapTo(toolbarParent, QPoint(0, toolbar->height()));
            const QPoint contentTop = mapTo(toolbarParent, QPoint(0, 0));
            state.topInset = qMax(0, toolbarBottom.y() - contentTop.y()) + 6;
        }
    }
    return state;
}

void Viewport3DContent::refreshOverlayMatrices() {
    updateMatrices();
    m_needsUpdate = true;
    emit overlayStateChanged();
}

bool Viewport3DContent::projectToScreen(const Eigen::Vector3d& worldPos, QPointF* screenPos) const {
    if (!screenPos || width() <= 0 || height() <= 0) {
        return false;
    }

    QRect viewport(0, 0, width(), height());
    const QVector3D projected =
        QVector3D(static_cast<float>(worldPos.x()), static_cast<float>(worldPos.y()), static_cast<float>(worldPos.z()))
            .project(m_viewMatrix, m_projectionMatrix, viewport);
    if (!std::isfinite(projected.x()) || !std::isfinite(projected.y()) || !std::isfinite(projected.z()) ||
        projected.z() < 0.0f || projected.z() > 1.0f) {
        return false;
    }

    // QVector3D::project 返回 OpenGL 视口坐标，Qt 鼠标/绘制坐标需要翻转 Y。
    *screenPos = QPointF(projected.x(), height() - projected.y());
    return true;
}

bool Viewport3DContent::projectToScreen(const QVector3D& worldPos, QPointF* screenPos) const {
    return projectToScreen(Eigen::Vector3d(worldPos.x(), worldPos.y(), worldPos.z()), screenPos);
}

void Viewport3DContent::drawMeasurementOverlay() {
    if (m_measurementPoints.isEmpty() && m_measurementLines.isEmpty() && m_infoPanelLines.isEmpty()) {
        return;
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    QPen linePen(QColor("#06B6D4"), 2.0);
    linePen.setCapStyle(Qt::RoundCap);
    linePen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(linePen);

    for (const MeasurementOverlayLine3D& line : m_measurementLines) {
        QPointF p1;
        QPointF p2;
        if (!projectToScreen(line.p1, &p1) || !projectToScreen(line.p2, &p2)) {
            continue;
        }
        painter.drawLine(p1, p2);

        if (!line.label.isEmpty()) {
            const QPointF mid = (p1 + p2) * 0.5;
            const QRect textRect = painter.fontMetrics()
                                       .boundingRect(line.label)
                                       .adjusted(-4, -2, 4, 2)
                                       .translated(mid.toPoint() + QPoint(8, -8));
            painter.fillRect(textRect, QColor(17, 24, 39, 190));
            painter.setPen(QColor("#F8FAFC"));
            painter.drawText(textRect, Qt::AlignCenter, line.label);
            painter.setPen(linePen);
        }
    }

    QPen pointPen(QColor("#FFF7ED"), 1.5);
    QBrush pointBrush(QColor("#F59E0B"));
    QFont font = painter.font();
    font.setPointSize(10);
    font.setBold(true);
    painter.setFont(font);

    for (const MeasurementOverlayPoint3D& point : m_measurementPoints) {
        QPointF screen;
        if (!projectToScreen(point.pos, &screen)) {
            continue;
        }

        painter.setPen(pointPen);
        painter.setBrush(pointBrush);
        painter.drawEllipse(screen, 5.0, 5.0);

        if (!point.label.isEmpty()) {
            const QRect textRect = painter.fontMetrics()
                                       .boundingRect(point.label)
                                       .adjusted(-4, -2, 4, 2)
                                       .translated(screen.toPoint() + QPoint(8, -14));
            painter.fillRect(textRect, QColor(17, 24, 39, 190));
            painter.setPen(QColor("#F8FAFC"));
            painter.drawText(textRect, Qt::AlignCenter, point.label);
        }
    }

    // ===== 测量结果信息面板（视口右上角固定位置）=====
    if (!m_infoPanelLines.isEmpty()) {
        QFont baseFont = painter.font();
        baseFont.setPointSize(10);
        QFont boldFont = baseFont;
        boldFont.setBold(true);

        const QFontMetrics fm(baseFont);
        const QFontMetrics fmBold(boldFont);
        const int lineH = fm.height() + 4;
        const int padX = 10;
        const int padY = 8;

        // 计算面板尺寸（最后一行加粗，可能更宽）
        int maxW = 0;
        for (int i = 0; i < m_infoPanelLines.size(); ++i) {
            const QFontMetrics& m = (i == m_infoPanelLines.size() - 1) ? fmBold : fm;
            maxW = qMax(maxW, m.horizontalAdvance(m_infoPanelLines[i]));
        }
        const int panelW = maxW + padX * 2;
        const int panelH = m_infoPanelLines.size() * lineH + padY * 2;

        // 右上角定位
        const int margin = 12;
        const QRect panelRect(width() - margin - panelW, margin, panelW, panelH);

        // 面板配色随主题切换
        const QColor panelBg = m_isDarkTheme ? QColor(17, 24, 39, 215) : QColor(255, 255, 255, 230);
        const QColor panelBorder(6, 182, 212, 140);
        const QColor textNormal = m_isDarkTheme ? QColor("#E2E8F0") : QColor("#1E293B");
        const QColor textHighlight = m_isDarkTheme ? QColor("#22D3EE") : QColor("#0891B2");

        // 面板背景 + 边框
        painter.setPen(QPen(panelBorder, 1));
        painter.setBrush(panelBg);
        painter.drawRoundedRect(panelRect, 6, 6);

        // 逐行绘制文本，最后一行（总距离）加粗高亮
        int y = panelRect.top() + padY;
        for (int i = 0; i < m_infoPanelLines.size(); ++i) {
            const bool isLast = (i == m_infoPanelLines.size() - 1);
            painter.setFont(isLast ? boldFont : baseFont);
            painter.setPen(isLast ? textHighlight : textNormal);
            const QRect lineRect(panelRect.left() + padX, y, panelW - padX * 2, lineH);
            painter.drawText(lineRect, Qt::AlignLeft | Qt::AlignVCenter, m_infoPanelLines[i]);
            y += lineH;
        }
        painter.setFont(baseFont);
    }
}

void Viewport3DContent::beginInteraction() {
    if (m_isInteracting) {
        return;
    }
    m_isInteracting = true;
    if (m_renderer) {
        m_renderer->setInteractionActive(true);
    }
}

void Viewport3DContent::endInteraction() {
    if (!m_isInteracting) {
        return;
    }
    flushPendingInteraction();
    m_isInteracting = false;
    if (m_renderer) {
        m_renderer->setInteractionActive(false);
        m_renderer->updateLODForDistance(m_camera.distance());
    }
    m_needsUpdate = true;
    update();
}

void Viewport3DContent::flushPendingInteraction() {
    const QPoint delta = m_pendingMouseDelta;
    const Qt::MouseButtons buttons = m_pendingMouseButtons;
    m_pendingMouseDelta = QPoint();
    m_pendingMouseButtons = Qt::NoButton;

    if (delta.isNull()) {
        return;
    }

    constexpr float orbitSens = 0.005f;
    constexpr float zoomSens = 0.05f;
    float d = std::max(m_camera.distance(), 1.0f);
    float moveScale = d * 0.002f;

    if (buttons & Qt::LeftButton) {
        m_camera.orbit(delta.x() * orbitSens, -delta.y() * orbitSens);
    } else if (buttons & Qt::RightButton) {
        m_camera.pan(-delta.x() * moveScale, delta.y() * moveScale);
    } else if (buttons & Qt::MiddleButton) {
        // zoom() 本身是指数相对缩放，使用固定像素灵敏度避免随距离二次放大导致一步飞出视锥
        m_camera.zoom(delta.y() * zoomSens);
    }

    m_needsUpdate = true;
    // 旋转/平移/缩放同样改写了相机；立即同步矩阵，避免叠加层与点云错位。
    updateMatrices();
    update();
    emit overlayStateChanged();
}

void Viewport3DContent::setRegionSelectMode(bool enabled) {
    m_regionSelectMode = enabled;
    m_regionSelecting = false;
    m_regionAwaitingSecondClick = false;
    if (enabled)
        m_hasPendingLeftPress = false;
}

std::optional<QRectF> Viewport3DContent::regionRubberBand() const {
    if (m_regionSelecting)
        return QRectF(m_regionStart, m_regionCurrent).normalized();
    // 单击定第一角后返回一个零尺寸矩形，绘制层据此画十字标记。
    if (m_regionAwaitingSecondClick)
        return QRectF(m_regionStart, m_regionStart);
    return std::nullopt;
}

void Viewport3DContent::setRegionPolylines(const QList<std::vector<Eigen::Vector3d>>& polylines) {
    m_regionPolylines = polylines;
    emit overlayStateChanged();
}

void Viewport3DContent::mousePressEvent(QMouseEvent* event) {
    m_lastMousePos = event->pos();
    // 框选模式：左键只用于拖出屏幕矩形，不拾取、不旋转相机
    if (m_regionSelectMode && event->button() == Qt::LeftButton) {
        m_hasPendingLeftPress = false;
        if (m_regionAwaitingSecondClick) {
            const QRectF region = QRectF(m_regionStart, event->pos()).normalized();
            m_regionAwaitingSecondClick = false;
            emit overlayStateChanged();
            if (region.width() >= 3.0 && region.height() >= 3.0)
                emit screenRegionSelected(region);
            return;
        }
        m_regionSelecting = true;
        m_regionStart = event->pos();
        m_regionCurrent = event->pos();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        m_pickPressPos = event->pos();
        m_hasPendingLeftPress = true;
    }
}

void Viewport3DContent::mouseMoveEvent(QMouseEvent* event) {
    if (m_regionSelecting) {
        if (!(event->buttons() & Qt::LeftButton)) {
            // 在控件外松开左键：放弃这次拖动
            m_regionSelecting = false;
        } else {
            m_regionCurrent = event->pos();
        }
        emit overlayStateChanged();
        return;
    }

    const Qt::MouseButtons buttons = event->buttons() & (Qt::LeftButton | Qt::RightButton | Qt::MiddleButton);
    const QPoint delta = event->pos() - m_lastMousePos;
    m_lastMousePos = event->pos();

    if (!buttons || delta.isNull()) {
        return;
    }

    beginInteraction();
    m_pendingMouseDelta += delta;
    m_pendingMouseButtons = buttons;
    if (!m_interactionTimer.isActive()) {
        m_interactionTimer.start();
    }
}

void Viewport3DContent::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && m_regionSelecting) {
        m_regionSelecting = false;
        const QRectF region = QRectF(m_regionStart, event->pos()).normalized();
        if (region.width() < 3.0 && region.height() < 3.0) {
            // 短按 = 拾取第一角，等待第二角
            m_regionAwaitingSecondClick = true;
            m_regionStart = event->pos();
            emit overlayStateChanged();
            return;
        }
        emit overlayStateChanged();
        if (region.width() >= 3.0 && region.height() >= 3.0)
            emit screenRegionSelected(region);
        return;
    }

    if (!(event->buttons() & (Qt::LeftButton | Qt::RightButton | Qt::MiddleButton))) {
        endInteraction();
    }

    // 拾取模式：左键短点击（非拖拽）拾取最近的 3D 点
    // 非拾取模式：需要 Ctrl+左键
    const bool hadPendingLeftPress = event->button() == Qt::LeftButton && m_hasPendingLeftPress;
    if (event->button() == Qt::LeftButton)
        m_hasPendingLeftPress = false;
    const bool isPickClick = hadPendingLeftPress && (m_pickMode || event->modifiers() == Qt::ControlModifier);

    if (isPickClick) {
        // 判断是否为点击（移动距离小于阈值）而非拖拽
        if (m_pickMode) {
            const QPoint delta = event->pos() - m_pickPressPos;
            const int distSq = delta.x() * delta.x() + delta.y() * delta.y();
            if (distSq > 25) { // 5px threshold squared
                return;        // 是拖拽，不拾取
            }
        }

        if (m_lastPoints.empty() || width() <= 0 || height() <= 0)
            return;

        // Update matrices for current viewport dimensions
        updateMatrices();

        const float clickX = static_cast<float>(event->pos().x());
        const float clickY = static_cast<float>(event->pos().y());
        const float wF = static_cast<float>(width());
        const float hF = static_cast<float>(height());
        const QMatrix4x4 mvp = m_projectionMatrix * m_viewMatrix;
        const float* m = mvp.constData();
        const float m0 = m[0], m1 = m[1], m2 = m[2], m3 = m[3];
        const float m4 = m[4], m5 = m[5], m6 = m[6], m7 = m[7];
        const float m8 = m[8], m9 = m[9], m10 = m[10], m11 = m[11];
        const float m12 = m[12], m13 = m[13], m14 = m[14], m15 = m[15];

        float bestDist = 144.0f; // 12px squared
        int bestIdx = -1;

        for (size_t i = 0; i < m_lastPoints.size(); ++i) {
            const QVector3D& pt = m_lastPoints[i];
            const float px = pt.x();
            const float py = pt.y();
            const float pz = pt.z();
            const float clipW = m3 * px + m7 * py + m11 * pz + m15;
            if (clipW <= 0.0f || !std::isfinite(clipW))
                continue;
            const float invW = 1.0f / clipW;
            const float ndcZ = (m2 * px + m6 * py + m10 * pz + m14) * invW;
            if (ndcZ < -1.0f || ndcZ > 1.0f || !std::isfinite(ndcZ))
                continue;
            const float ndcX = (m0 * px + m4 * py + m8 * pz + m12) * invW;
            const float ndcY = (m1 * px + m5 * py + m9 * pz + m13) * invW;
            if (!std::isfinite(ndcX) || !std::isfinite(ndcY))
                continue;
            const float dx = (ndcX * 0.5f + 0.5f) * wF - clickX;
            const float dy = (0.5f - ndcY * 0.5f) * hF - clickY;
            const float dist = dx * dx + dy * dy;
            if (dist < bestDist) {
                bestDist = dist;
                bestIdx = static_cast<int>(i);
            }
        }

        if (bestIdx >= 0) {
            const QVector3D displayPoint = m_lastPoints[bestIdx];
            const Eigen::Vector3d world = m_lastWorldPoints[bestIdx];
            emit point3DClicked(displayPoint);
            emit point3DWorldClicked(world.x(), world.y(), world.z());
        }
    }
}

void Viewport3DContent::wheelEvent(QWheelEvent* event) {
    float steps = event->angleDelta().y() / 120.0f;
    m_camera.zoom(steps * 0.15f);
    m_needsUpdate = true;
    // 缩放后相机距离变了；立即同步矩阵，避免 overlay 用旧矩阵重绘导致平面滞后错位。
    updateMatrices();
    update();
    emit overlayStateChanged();
}

} // namespace DeepLux

#include "TopArcDecoration.h"

#include <QPainter>
#include <QPainterPath>
#include <QRectF>
#include <QTransform>

namespace DeepLux {

TopArcDecoration::TopArcDecoration(QWidget* parent) : QWidget(parent) {
    // 覆盖层不能吃掉 splitter 拖拽与工具栏按钮点击。
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAutoFillBackground(false);
    setAttribute(Qt::WA_OpaquePaintEvent, false);
}

void TopArcDecoration::setTheme(const ThemeTokens& tokens, const LayoutMetrics& metrics) {
    m_panelColor = QColor(tokens.panel);
    m_arc = metrics.arcRadius;
    m_spacing = metrics.baseSpacing;
    update();
}

void TopArcDecoration::placeAt(int bottomY, int left, int width) {
    setGeometry(left, bottomY, width, m_arc + 1);
    raise();
    update();
}

void TopArcDecoration::setMode(ArcMode mode) {
    if (m_mode == mode) {
        return;
    }
    m_mode = mode;
    update();
}

QPainterPath TopArcDecoration::leftFootPath() const {
    // 8x8 方块内，圆心在右下 (r,r)：弧从 (r,0) 逆时针到 (0,r)，
    // 取方块左上角月牙区域，与下方 8px 圆角面板同曲率、弧线平行。
    QPainterPath path;
    path.moveTo(0, 0);
    path.lineTo(m_arc, 0);
    path.arcTo(QRectF(0, 0, 2 * m_arc, 2 * m_arc), -90, -90);
    path.lineTo(0, 0);
    path.closeSubpath();
    return path;
}

QPainterPath TopArcDecoration::rightFootPath() const {
    QTransform mirror;
    mirror.translate(width(), 0).scale(-1, 1);
    return mirror.map(leftFootPath());
}

void TopArcDecoration::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    if (m_mode == ArcMode::Off || !m_panelColor.isValid() || m_arc <= 0 || width() <= 0) {
        return;
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(m_panelColor);

    if (m_mode == ArcMode::Round) {
        // 正弧降级形态：由覆盖层自身画一条下圆角带，无卷脚。
        QPainterPath roundPath;
        roundPath.addRoundedRect(QRectF(0, 0, width(), m_arc), m_spacing, m_spacing);
        painter.fillPath(roundPath, m_panelColor);
        return;
    }

    painter.fillPath(leftFootPath(), m_panelColor);
    painter.fillPath(rightFootPath(), m_panelColor);
}

} // namespace DeepLux

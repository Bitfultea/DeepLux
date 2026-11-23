#include "TopArcDecoration.h"

#include <QPainter>
#include <QPainterPath>
#include <QRectF>

namespace DeepLux {

TopArcDecoration::TopArcDecoration(QWidget* parent) : QWidget(parent) {
    // 覆盖层不能吃掉 splitter 拖拽与工具栏按钮点击。
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAutoFillBackground(false);
    setAttribute(Qt::WA_OpaquePaintEvent, false);
    // 纯覆盖层：不擦背景、只画两只弧脚，其余像素透出下面的工具栏/主区。
    // 不声明这一条时，QWidget::render()（离屏渲染/截图路径）会先按调色板刷一遍底色，
    // 把「两脚之间本应透明」的区域填实 —— 屏幕上看不出来，但渲染结果与形状不符。
    setAttribute(Qt::WA_NoSystemBackground, true);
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
    // 设计稿 .topframe::before 的口径：半径 r 的方块内，圆心在右下 (r,r)，
    // 取「圆外」那一小块 —— 也就是贴着左上角的月牙，弧线从 (r,0) 鼓向 (0,0) 再落到 (0,r)。
    //
    // 这里用三次贝塞尔直接描这段 1/4 圆，不走 arcTo：arcTo 的起止角在
    // y 轴向下的坐标系里与直觉相反，早先写成 arcTo(..., -90, -90) 得到的是
    // 整块 r×r 实心方块（底边两端各挂一个硬台阶），而不是外卷弧。
    // k = 0.5522847 是 1/4 圆的标准贝塞尔控制点系数，误差 < 0.02%。
    const qreal r = m_arc;
    const qreal k = 0.5522847498 * r;
    QPainterPath path;
    path.moveTo(0, 0);
    path.lineTo(r, 0);
    path.cubicTo(QPointF(r - k, 0), QPointF(0, r - k), QPointF(0, r));
    path.closeSubpath();
    return path;
}

QPainterPath TopArcDecoration::rightFootPath() const {
    // 右脚的镜像直接写坐标，不用 QTransform 镜像：map(QPainterPath) 在
    // translate+scale 组合下把整条路径映射到了控件右边界之外（实测整只脚消失）。
    const qreal r = m_arc;
    const qreal k = 0.5522847498 * r;
    const qreal edge = width();
    QPainterPath path;
    path.moveTo(edge, 0);
    path.lineTo(edge - r, 0);
    path.cubicTo(QPointF(edge - r + k, 0), QPointF(edge, r - k), QPointF(edge, r));
    path.closeSubpath();
    return path;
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

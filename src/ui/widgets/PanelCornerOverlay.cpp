#include "PanelCornerOverlay.h"

#include <QEvent>
#include <QPainter>
#include <QPainterPath>

namespace DeepLux {

PanelCornerOverlay::PanelCornerOverlay(QWidget* host, int radius)
    : QWidget(host), m_radius(radius), m_panel(Qt::transparent), m_border(Qt::transparent), m_outside(Qt::transparent) {
    // 纯装饰：不吃鼠标、不画背景、不参与布局。
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setFocusPolicy(Qt::NoFocus);
    if (host) {
        host->installEventFilter(this);
    }
    syncToHost();
}

void PanelCornerOverlay::setAppearance(const QColor& panel, const QColor& border, const QColor& outside, int radius) {
    m_panel = panel;
    m_border = border;
    m_outside = outside;
    m_radius = radius;
    update();
}

void PanelCornerOverlay::syncToHost() {
    if (QWidget* host = parentWidget()) {
        setGeometry(host->rect());
        raise();
    }
}

bool PanelCornerOverlay::eventFilter(QObject* watched, QEvent* event) {
    if (watched == parentWidget()) {
        switch (event->type()) {
        case QEvent::Resize:
        case QEvent::Show:
            syncToHost();
            break;
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void PanelCornerOverlay::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    if (m_radius <= 0 || !m_panel.isValid() || !m_outside.isValid()) {
        return;
    }
    // 面板比两个圆角还窄/矮时不画，否则圆角会互相吃掉、把整条边啃掉。
    if (width() <= 2 * m_radius || height() <= 2 * m_radius) {
        return;
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, false);

    // 只改四个角：中间的直边由面板自己的 QSS 边框负责，重复描边会加粗。
    QPainterPath cornerClip;
    const qreal w = width();
    const qreal h = height();
    const qreal r = m_radius;
    cornerClip.addRect(QRectF(0, 0, r, r));
    cornerClip.addRect(QRectF(w - r, 0, r, r));
    cornerClip.addRect(QRectF(0, h - r, r, r));
    cornerClip.addRect(QRectF(w - r, h - r, r, r));
    painter.setClipPath(cornerClip);

    // 0.5px 内缩：1px 画笔正好落在像素中心，圆角边不会糊成 2px。
    QPainterPath rounded;
    rounded.addRoundedRect(QRectF(0.5, 0.5, w - 1.0, h - 1.0), r - 0.5, r - 0.5);

    painter.setPen(Qt::NoPen);
    painter.fillRect(rect(), m_outside); // 角上先铺「面板外」的底色
    painter.fillPath(rounded, m_panel);  // 圆角内侧还原成面板色
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(m_border, 1.0));
    painter.drawPath(rounded); // 只描到角上的弧（clip 已限位）
}

} // namespace DeepLux

#include "MeasurementOverlay3DWidget.h"

#include "MeasurementOverlayPainter.h"
#include "Viewport3DContent.h"

#include <QPaintEvent>
#include <QPainter>

namespace DeepLux {

MeasurementOverlay3DWidget::MeasurementOverlay3DWidget(Viewport3DContent* content, QWidget* parent)
    : QWidget(parent), m_content(content) {
    setObjectName(QStringLiteral("MeasurementOverlay3DWidget"));
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAutoFillBackground(false);
    if (m_content) {
        connect(m_content, &Viewport3DContent::overlayStateChanged, this, [this]() { update(); });
    }
}

void MeasurementOverlay3DWidget::paintEvent(QPaintEvent* event) {
    QWidget::paintEvent(event);
    if (!m_content || !m_content->isVisible()) {
        return;
    }

    OverlayProjectionState state = m_content->overlayProjectionState();
    state.viewport = size();
    QPainter painter(this);
    paintFilledFaceOverlay(&painter, state, m_content->measurementFaces3D());
    paintMeasurementOverlay(&painter, state, m_content->measurementPoints3D(), m_content->measurementLines3D(),
                            m_content->measurementInfoPanel());
    // 内容与叠加层同网格同尺寸，橡皮筋可直接使用内容控件的局部坐标。
    paintRegionOverlay(&painter, state, m_content->regionPolylines(), m_content->regionRubberBand());
}

} // namespace DeepLux

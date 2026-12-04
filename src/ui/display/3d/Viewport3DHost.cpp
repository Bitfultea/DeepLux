#include "Viewport3DHost.h"

#include "MeasurementOverlay3DWidget.h"
#include "MeasurementOverlayPainter.h"
#include "Viewport3DContent.h"

#include <QGridLayout>
#include <QPainter>
#include <QResizeEvent>

namespace DeepLux {

Viewport3DHost::Viewport3DHost(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("Viewport3DHost"));

    m_content = new Viewport3DContent(this);
    m_overlay = new MeasurementOverlay3DWidget(m_content, this);
    m_overlay->raise();

    QGridLayout* layout = new QGridLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_content, 0, 0);
    layout->addWidget(m_overlay, 0, 0);
}

QImage Viewport3DHost::composeSnapshot() const {
    if (!m_content || !m_content->isValid()) {
        return QImage();
    }
    QImage image = m_content->grabFramebuffer();
    if (image.isNull()) {
        return image;
    }
    composeOverlayInto(image);
    return image;
}

void Viewport3DHost::composeOverlayInto(QImage& image) const {
    if (!m_content || image.isNull()) {
        return;
    }

    QImage overlay(m_content->size(), QImage::Format_ARGB32);
    overlay.fill(Qt::transparent);
    QPainter painter(&overlay);
    OverlayProjectionState state = m_content->overlayProjectionState();
    state.viewport = m_content->size();
    paintFilledFaceOverlay(&painter, state, m_content->measurementFaces3D());
    paintMeasurementOverlay(&painter, state, m_content->measurementPoints3D(), m_content->measurementLines3D(),
                            m_content->measurementInfoPanel());
    paintRegionOverlay(&painter, state, m_content->regionPolylines(), std::nullopt);
    painter.end();

    if (overlay.size() != image.size()) {
        overlay = overlay.scaled(image.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    QPainter target(&image);
    target.drawImage(0, 0, overlay);
    target.end();
}

void Viewport3DHost::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (m_content) {
        m_content->refreshOverlayMatrices();
    }
}

} // namespace DeepLux

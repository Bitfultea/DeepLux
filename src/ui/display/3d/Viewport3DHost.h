#pragma once

#include <QImage>
#include <QWidget>

namespace DeepLux {

class MeasurementOverlay3DWidget;
class Viewport3DContent;

class Viewport3DHost : public QWidget {
    Q_OBJECT

public:
    explicit Viewport3DHost(QWidget* parent = nullptr);

    Viewport3DContent* content3D() const {
        return m_content;
    }
    MeasurementOverlay3DWidget* overlayWidget() const {
        return m_overlay;
    }

    QImage composeSnapshot() const;
    void composeOverlayInto(QImage& image) const;

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    Viewport3DContent* m_content = nullptr;
    MeasurementOverlay3DWidget* m_overlay = nullptr;
};

} // namespace DeepLux

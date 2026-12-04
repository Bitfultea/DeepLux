#pragma once

#include <QPointer>
#include <QWidget>

namespace DeepLux {

class Viewport3DContent;

class MeasurementOverlay3DWidget : public QWidget {
    Q_OBJECT

public:
    explicit MeasurementOverlay3DWidget(Viewport3DContent* content, QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QPointer<Viewport3DContent> m_content;
};

} // namespace DeepLux

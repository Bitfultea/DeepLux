#include <QPainter>
#include <QtTest/QtTest>
#include <ui/display/3d/MeasurementOverlay3DWidget.h>
#include <ui/display/3d/MeasurementOverlayPainter.h>
#include <ui/display/3d/Viewport3DContent.h>
#include <ui/display/3d/Viewport3DHost.h>

using namespace DeepLux;

namespace {

int countOpaquePixels(const QImage& image) {
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(image.pixel(x, y)) > 0) {
                ++count;
            }
        }
    }
    return count;
}

QList<MeasurementOverlayPoint3D> samplePoints() {
    MeasurementOverlayPoint3D point;
    point.pos = Eigen::Vector3d(0.0, 0.0, 0.0);
    point.label = QStringLiteral("A");
    return QList<MeasurementOverlayPoint3D>{point};
}

QList<MeasurementOverlayLine3D> sampleLines() {
    MeasurementOverlayLine3D line;
    line.p1 = Eigen::Vector3d(-1.0, 0.0, 0.0);
    line.p2 = Eigen::Vector3d(1.0, 0.0, 0.0);
    line.label = QStringLiteral("L");
    return QList<MeasurementOverlayLine3D>{line};
}

} // namespace

class TestMeasurementOverlay : public QObject {
    Q_OBJECT

private slots:
    void testPainterProducesVisibleOverlay();
    void testOverlayWidgetPaintsWithoutGL();
    void testInfoPanelAvoidsViewportToolbarArea();
    void testOverlaySurvivesContentWidgetDeletion();
    void testOverlayDoesNotMapHiddenContentDuringRubberBand();
};

void TestMeasurementOverlay::testPainterProducesVisibleOverlay() {
    QImage image(200, 120, QImage::Format_ARGB32);
    image.fill(Qt::transparent);

    OverlayProjectionState state;
    state.viewport = image.size();
    state.darkTheme = true;

    QPainter painter(&image);
    paintMeasurementOverlay(&painter, state, samplePoints(), sampleLines(), QStringList{QStringLiteral("fit")});
    painter.end();

    QVERIFY2(countOpaquePixels(image) > 20, "painter should emit visible point/line pixels");
}

void TestMeasurementOverlay::testOverlayWidgetPaintsWithoutGL() {
    Viewport3DHost host;
    host.resize(240, 160);
    host.content3D()->setMeasurementOverlay(samplePoints(), sampleLines());
    host.content3D()->setMeasurementInfoPanel(QStringList{QStringLiteral("fit")});
    host.show();
    QApplication::processEvents();

    const QImage image = host.overlayWidget()->grab().toImage();
    QVERIFY2(!image.isNull(), "overlay grab should produce an image");
    QVERIFY2(countOpaquePixels(image) > 20, "overlay widget should paint without an OpenGL context");
}

void TestMeasurementOverlay::testInfoPanelAvoidsViewportToolbarArea() {
    // 视口右上角是浮动工具栏；结果面板不得与其重叠。
    QImage image(320, 420, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    OverlayProjectionState state;
    state.viewport = image.size();
    state.topInset = 56;
    state.darkTheme = true;

    QStringList lines;
    for (int i = 0; i < 9; ++i)
        lines.append(QStringLiteral("结果 %1").arg(i));
    QPainter painter(&image);
    paintMeasurementOverlay(&painter, state, {}, {}, lines);
    painter.end();

    int panelTop = image.height();
    int opaque = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = image.width() / 2; x < image.width(); ++x) {
            if (qAlpha(image.pixel(x, y)) == 0)
                continue;
            panelTop = qMin(panelTop, y);
            ++opaque;
        }
    }
    QVERIFY2(panelTop >= 48, "info panel must start below the floating toolbar");
    QVERIFY2(panelTop < 100, "info panel must sit directly below the toolbar, not at the bottom");
    QVERIFY2(opaque > 20, "info panel must still be visible");
}

void TestMeasurementOverlay::testOverlaySurvivesContentWidgetDeletion() {
    Viewport3DHost host;
    host.resize(240, 160);
    host.show();
    QApplication::processEvents();

    MeasurementOverlay3DWidget* overlay = host.overlayWidget();
    QVERIFY(overlay);
    delete host.content3D();
    QApplication::processEvents();

    const QImage image = overlay->grab().toImage();
    QVERIFY(!image.isNull());
}

void TestMeasurementOverlay::testOverlayDoesNotMapHiddenContentDuringRubberBand() {
    Viewport3DHost host;
    host.resize(240, 160);
    host.show();
    QApplication::processEvents();

    Viewport3DContent* content = host.content3D();
    MeasurementOverlay3DWidget* overlay = host.overlayWidget();
    QVERIFY(content);
    QVERIFY(overlay);
    content->setRegionSelectMode(true);
    QTest::mousePress(content, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
    QMouseEvent move(QEvent::MouseMove, QPointF(120, 90), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(content, &move);
    QVERIFY(content->regionRubberBand().has_value());

    host.hide();
    QApplication::processEvents();
    QVERIFY(!overlay->grab().isNull());
}

QTEST_MAIN(TestMeasurementOverlay)
#include "test_measurementoverlay.moc"

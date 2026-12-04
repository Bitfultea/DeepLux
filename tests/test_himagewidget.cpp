#include <QApplication>
#include <QLineF>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QWheelEvent>
#include <QtTest/QtTest>
#include <cmath>
#include <ui/widgets/HImageWidget.h>

using namespace DeepLux;

class TestHImageWidget : public QObject {
    Q_OBJECT

private slots:
    void testEmptyStatePaintsReadableCenteredHint();
    void testEmptyStateUsesDarkStyledBackground();
    void testCurrentImageReturnsOriginalImage();
    void testClicksOutsideImageAreIgnoredAndRoiIsClipped();
    void testClickCoordinatesRoundTripAcrossDisplayTransforms();
    void testCancelPendingPanStopsLateMoves();
    void testBackgroundRefreshPreservesPan();
    void testRegionSelectDragEmitsImageRectAndSuppressesRoi();
    void testRegionSelectTwoClicksEmitsImageRect();
    void testRegionSelectMovesAndResizesExistingRegion();
    void testRegionSelectResizePreservesRotation();
    void testRegionSelectCursorMatchesCornerDirection();
};

void TestHImageWidget::testEmptyStatePaintsReadableCenteredHint() {
    HImageWidget widget;
    widget.resize(360, 220);
    widget.setStyleSheet("HImageWidget { background-color: #ffffff; }");
    widget.show();
    QCoreApplication::processEvents();

    QImage image = widget.grab().toImage().convertToFormat(QImage::Format_RGB32);
    QVERIFY(!image.isNull());

    const QRect centerBand(40, image.height() / 2 - 24, image.width() - 80, 56);
    int darkPixels = 0;
    for (int y = centerBand.top(); y <= centerBand.bottom(); ++y) {
        for (int x = centerBand.left(); x <= centerBand.right(); ++x) {
            const QColor color = image.pixelColor(x, y);
            if (color.red() < 160 && color.green() < 160 && color.blue() < 160) {
                ++darkPixels;
            }
        }
    }

    QVERIFY2(darkPixels > 80,
             qPrintable(QString("Expected centered empty-state text, dark pixels=%1").arg(darkPixels)));
}

void TestHImageWidget::testEmptyStateUsesDarkStyledBackground() {
    HImageWidget widget;
    widget.resize(360, 220);
    QPalette palette = widget.palette();
    palette.setColor(QPalette::Window, QColor("#1a1a1a"));
    widget.setPalette(palette);
    widget.show();
    QCoreApplication::processEvents();

    QImage image = widget.grab().toImage().convertToFormat(QImage::Format_RGB32);
    QVERIFY(!image.isNull());

    const QColor background = image.pixelColor(24, 24);
    QVERIFY2(background.lightness() < 80,
             qPrintable(QString("Expected dark empty-state background, got %1").arg(background.name())));
}

void TestHImageWidget::testCurrentImageReturnsOriginalImage() {
    HImageWidget widget;
    QImage source(123, 45, QImage::Format_RGB32);
    source.fill(QColor("#22c55e"));

    widget.setImage(source);

    QImage current = widget.currentImage();
    QCOMPARE(current.size(), source.size());
    QCOMPARE(current.pixelColor(10, 10), QColor("#22c55e"));
}

void TestHImageWidget::testClicksOutsideImageAreIgnoredAndRoiIsClipped() {
    HImageWidget widget;
    widget.resize(240, 180);
    widget.setImage(QImage(80, 60, QImage::Format_RGB32));
    widget.show();
    QCoreApplication::processEvents();

    QSignalSpy clickSpy(&widget, &HImageWidget::imageClicked);
    QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(1, 1));
    QCOMPARE(clickSpy.count(), 0);
    QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, widget.imageToWidget(QPointF(20, 20)).toPoint());
    QCOMPARE(clickSpy.count(), 1);
    QVERIFY(clickSpy.first().first().toPointF().x() >= 0.0);
    QVERIFY(clickSpy.first().first().toPointF().y() >= 0.0);

    widget.setRoiMode(RoiType::Rectangle1);
    int roiCount = 0;
    RoiData capturedRoi;
    connect(&widget, &HImageWidget::roiCreated, &widget, [&](const RoiData& roi) {
        ++roiCount;
        capturedRoi = roi;
    });
    QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(1, 1));
    QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
    QCOMPARE(roiCount, 0);
    QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, widget.imageToWidget(QPointF(10, 10)).toPoint());
    QTest::mouseMove(&widget, QPoint(239, 179));
    QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(239, 179));
    QCOMPARE(roiCount, 1);
    QVERIFY(capturedRoi.x2 >= 0.0 && capturedRoi.x2 < widget.imageWidth());
    QVERIFY(capturedRoi.y2 >= 0.0 && capturedRoi.y2 < widget.imageHeight());
    QVERIFY(capturedRoi.x1 != capturedRoi.x2 || capturedRoi.y1 != capturedRoi.y2);

    const QPoint samePoint = widget.imageToWidget(QPointF(12, 12)).toPoint();
    QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, samePoint);
    QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, samePoint);
    QCOMPARE(roiCount, 1);

    const QPoint lineStart = widget.imageToWidget(QPointF(12, 14)).toPoint();
    const QPoint lineEnd = widget.imageToWidget(QPointF(30, 14)).toPoint();
    QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, lineStart);
    QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, lineEnd);
    QCOMPARE(roiCount, 1);
}

void TestHImageWidget::testClickCoordinatesRoundTripAcrossDisplayTransforms() {
    HImageWidget widget;
    widget.resize(512, 384);
    QImage image(160, 100, QImage::Format_RGB32);
    image.fill(Qt::white);
    widget.setImage(image);
    widget.show();
    QCoreApplication::processEvents();

    QSignalSpy clickSpy(&widget, &HImageWidget::imageClicked);
    const QList<QPointF> testPoints{QPointF(1.0, 1.0), QPointF(37.0, 21.0), QPointF(97.0, 65.0), QPointF(158.0, 98.0)};
    auto verifyClicks = [&]() {
        QVERIFY(widget.zoom() >= 2.0 / 3.0);
        for (const QPointF& expected : testPoints) {
            const QPoint eventPosition = widget.imageToWidget(expected).toPoint();
            const int previousCount = clickSpy.count();
            QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, eventPosition);
            QCOMPARE(clickSpy.count(), previousCount + 1);
            const QPointF actual = clickSpy.last().first().toPointF();
            QVERIFY(std::abs(actual.x() - expected.x()) <= 0.75);
            QVERIFY(std::abs(actual.y() - expected.y()) <= 0.75);
        }
    };

    verifyClicks(); // Initial fit-to-window.

    widget.setZoom(1.4);
    verifyClicks(); // Programmatic zoom.

    const QPointF wheelAnchor(256.0, 192.0);
    const QPointF imageAtAnchor = widget.widgetToImage(wheelAnchor);
    const double zoomBeforeWheel = widget.zoom();
    QWheelEvent wheelEvent(wheelAnchor, widget.mapToGlobal(wheelAnchor.toPoint()), QPoint(), QPoint(0, 120),
                           Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&widget, &wheelEvent);
    QVERIFY(widget.zoom() > zoomBeforeWheel);
    QVERIFY(QLineF(widget.imageToWidget(imageAtAnchor), wheelAnchor).length() <= 0.01);
    verifyClicks(); // Mouse-wheel zoom anchored under the pointer.

    const QPoint panStart = widget.imageToWidget(QPointF(60.0, 50.0)).toPoint();
    QTest::mousePress(&widget, Qt::MiddleButton, Qt::NoModifier, panStart);
    const QPoint panEnd = panStart + QPoint(18, -10);
    QMouseEvent panMove(QEvent::MouseMove, QPointF(panEnd), Qt::NoButton, Qt::MiddleButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &panMove);
    QTest::mouseRelease(&widget, Qt::MiddleButton, Qt::NoModifier, panEnd);
    verifyClicks(); // Middle-button pan.

    widget.resize(620, 430);
    QCoreApplication::processEvents();
    verifyClicks(); // Resize refits the image without changing local coordinates.
}

void TestHImageWidget::testCancelPendingPanStopsLateMoves() {
    HImageWidget widget;
    widget.resize(320, 240);
    widget.setImage(QImage(160, 100, QImage::Format_RGB32));
    widget.show();
    QCoreApplication::processEvents();

    const QPoint start(160, 120);
    QTest::mousePress(&widget, Qt::MiddleButton, Qt::NoModifier, start);
    QCOMPARE(widget.cursor().shape(), Qt::ClosedHandCursor);

    const QPoint initialMove = start + QPoint(12, 8);
    QMouseEvent firstMove(QEvent::MouseMove, QPointF(initialMove), Qt::NoButton, Qt::MiddleButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &firstMove);
    widget.cancelPendingPointerInput();
    QVERIFY(widget.cursor().shape() != Qt::ClosedHandCursor);

    const QPointF imagePoint(40.0, 30.0);
    const QPointF mappingAfterCancel = widget.imageToWidget(imagePoint);
    const QPoint lateMove = initialMove + QPoint(40, 30);
    QMouseEvent lateMoveEvent(QEvent::MouseMove, QPointF(lateMove), Qt::NoButton, Qt::MiddleButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &lateMoveEvent);
    QCOMPARE(widget.imageToWidget(imagePoint), mappingAfterCancel);

    QTest::mouseRelease(&widget, Qt::MiddleButton, Qt::NoModifier, lateMove);
    QCOMPARE(widget.imageToWidget(imagePoint), mappingAfterCancel);
}

void TestHImageWidget::testBackgroundRefreshPreservesPan() {
    HImageWidget widget;
    widget.resize(320, 240);
    QImage image(160, 100, QImage::Format_RGB32);
    image.fill(Qt::black);
    widget.setImage(image);
    widget.show();
    QCoreApplication::processEvents();
    const QPoint start(160, 120);
    QTest::mousePress(&widget, Qt::MiddleButton, Qt::NoModifier, start);
    const QPointF before = widget.imageToWidget(QPointF(40, 30));
    image.fill(Qt::white);
    widget.setImage(image, true);
    const QPoint delta(24, 16);
    QMouseEvent move(QEvent::MouseMove, QPointF(start + delta), Qt::NoButton, Qt::MiddleButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &move);
    QCOMPARE(widget.imageToWidget(QPointF(40, 30)), before + QPointF(delta));
    QTest::mouseRelease(&widget, Qt::MiddleButton, Qt::NoModifier, start + delta);
}

void TestHImageWidget::testRegionSelectDragEmitsImageRectAndSuppressesRoi() {
    HImageWidget widget;
    widget.resize(240, 180);
    widget.setImage(QImage(80, 60, QImage::Format_RGB32));
    widget.setRoiMode(RoiType::Rectangle1);
    widget.setRegionSelectMode(true);
    widget.show();
    QCoreApplication::processEvents();

    QSignalSpy regionSpy(&widget, &HImageWidget::regionSelected);
    QSignalSpy clickSpy(&widget, &HImageWidget::imageClicked);
    int roiCount = 0;
    connect(&widget, &HImageWidget::roiCreated, &widget, [&](const RoiData&) { ++roiCount; });

    const QPoint start = widget.imageToWidget(QPointF(10, 12)).toPoint();
    const QPoint end = widget.imageToWidget(QPointF(30, 24)).toPoint();
    QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, start);
    // offscreen 下 QTest::mouseMove 不保证把拖动事件投递给鼠标抓取者；
    // 显式发送带按下状态的 MouseMove，确定性地走真实 mouseMoveEvent 路径。
    QMouseEvent move(QEvent::MouseMove, QPointF(end), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &move);
    QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, end);

    QCOMPARE(regionSpy.count(), 1);
    const QRectF rect = regionSpy.first().first().toRectF();
    QVERIFY(qAbs(rect.left() - 10.0) < 1.5);
    QVERIFY(qAbs(rect.top() - 12.0) < 1.5);
    QVERIFY(qAbs(rect.right() - 30.0) < 1.5);
    QVERIFY(qAbs(rect.bottom() - 24.0) < 1.5);
    QCOMPARE(clickSpy.count(), 0);
    QCOMPARE(roiCount, 0);
}

void TestHImageWidget::testRegionSelectTwoClicksEmitsImageRect() {
    HImageWidget widget;
    widget.resize(240, 180);
    widget.setImage(QImage(80, 60, QImage::Format_RGB32));
    widget.setRegionSelectMode(true);
    widget.show();
    QCoreApplication::processEvents();

    QSignalSpy regionSpy(&widget, &HImageWidget::regionSelected);
    const QPoint first = widget.imageToWidget(QPointF(12, 14)).toPoint();
    const QPoint second = widget.imageToWidget(QPointF(34, 28)).toPoint();

    // 第一次单击只拾取第一角，不应产生矩形；第二次单击才提交。
    QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, first);
    QCOMPARE(regionSpy.count(), 0);
    QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, second);

    QCOMPARE(regionSpy.count(), 1);
    const QRectF rect = regionSpy.first().first().toRectF();
    QVERIFY(qAbs(rect.left() - 12.0) < 1.5);
    QVERIFY(qAbs(rect.top() - 14.0) < 1.5);
    QVERIFY(qAbs(rect.right() - 34.0) < 1.5);
    QVERIFY(qAbs(rect.bottom() - 28.0) < 1.5);
}

void TestHImageWidget::testRegionSelectMovesAndResizesExistingRegion() {
    HImageWidget widget;
    widget.resize(480, 360);
    widget.setImage(QImage(160, 120, QImage::Format_RGB32));
    widget.setRegionSelectMode(true);
    QPolygonF initialPolygon;
    initialPolygon << QPointF(20, 20) << QPointF(60, 20) << QPointF(60, 50) << QPointF(20, 50);
    widget.setRegionPolygons({initialPolygon});
    widget.show();
    QCoreApplication::processEvents();

    QSignalSpy selectedSpy(&widget, &HImageWidget::regionSelected);
    QSignalSpy editedSpy(&widget, &HImageWidget::regionEdited);

    const QPoint moveStart = widget.imageToWidget(QPointF(40, 35)).toPoint();
    const QPoint moveEnd = widget.imageToWidget(QPointF(50, 45)).toPoint();
    QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, moveStart);
    QMouseEvent moveEvent(QEvent::MouseMove, QPointF(moveEnd), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &moveEvent);
    QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, moveEnd);

    QCOMPARE(editedSpy.count(), 1);
    QCOMPARE(selectedSpy.count(), 0);
    QCOMPARE(editedSpy.at(0).at(0).toInt(), 0);
    QPolygonF movedPolygon = editedSpy.at(0).at(1).value<QPolygonF>();
    QVERIFY(qAbs(movedPolygon.boundingRect().center().x() - 50.0) < 1.5);
    QVERIFY(qAbs(movedPolygon.boundingRect().center().y() - 45.0) < 1.5);

    const QPoint resizeStart = widget.imageToWidget(movedPolygon.at(1)).toPoint();
    const QPoint resizeEnd = widget.imageToWidget(QPointF(100, 10)).toPoint();
    QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, resizeStart);
    QMouseEvent resizeEvent(QEvent::MouseMove, QPointF(resizeEnd), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &resizeEvent);
    QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, resizeEnd);

    QCOMPARE(editedSpy.count(), 2);
    QCOMPARE(selectedSpy.count(), 0);
    QPolygonF resizedPolygon = editedSpy.at(1).at(1).value<QPolygonF>();
    QVERIFY(qAbs(resizedPolygon.boundingRect().width() - 70.0) < 2.0);
    QVERIFY(qAbs(resizedPolygon.boundingRect().height() - 50.0) < 2.0);
}

void TestHImageWidget::testRegionSelectResizePreservesRotation() {
    HImageWidget widget;
    widget.resize(480, 360);
    widget.setImage(QImage(160, 120, QImage::Format_RGB32));
    widget.setRegionSelectMode(true);

    const double radians = qDegreesToRadians(30.0);
    const QPointF u(std::cos(radians), std::sin(radians));
    const QPointF v(-std::sin(radians), std::cos(radians));
    const QPointF center(80, 60);
    QPolygonF rotated;
    rotated << center - 20.0 * u - 10.0 * v << center + 20.0 * u - 10.0 * v << center + 20.0 * u + 10.0 * v
            << center - 20.0 * u + 10.0 * v;
    widget.setRegionPolygons({rotated});
    widget.show();
    QCoreApplication::processEvents();

    QSignalSpy editedSpy(&widget, &HImageWidget::regionEdited);
    const QPoint start = widget.imageToWidget(rotated.at(1)).toPoint();
    const QPoint end = widget.imageToWidget(rotated.at(1) + QPointF(15, 10)).toPoint();
    QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, start);
    QMouseEvent moveEvent(QEvent::MouseMove, QPointF(end), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &moveEvent);
    QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, end);

    QCOMPARE(editedSpy.count(), 1);
    const QPolygonF edited = editedSpy.first().at(1).value<QPolygonF>();
    const QPointF editedU = edited.at(1) - edited.at(0);
    const double degrees = qRadiansToDegrees(std::atan2(editedU.y(), editedU.x()));
    QVERIFY(qAbs(degrees - 30.0) < 1.0);
}

void TestHImageWidget::testRegionSelectCursorMatchesCornerDirection() {
    HImageWidget widget;
    widget.resize(480, 360);
    widget.setImage(QImage(160, 120, QImage::Format_RGB32));
    widget.setRegionSelectMode(true);
    QPolygonF polygon;
    polygon << QPointF(30, 30) << QPointF(70, 30) << QPointF(70, 60) << QPointF(30, 60);
    widget.setRegionPolygons({polygon});
    widget.show();
    QCoreApplication::processEvents();

    const QList<Qt::CursorShape> expected{Qt::SizeFDiagCursor, Qt::SizeBDiagCursor, Qt::SizeFDiagCursor,
                                          Qt::SizeBDiagCursor};
    for (int index = 0; index < polygon.size(); ++index) {
        const QPoint point = widget.imageToWidget(polygon.at(index)).toPoint();
        QMouseEvent move(QEvent::MouseMove, QPointF(point), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&widget, &move);
        QCOMPARE(widget.cursor().shape(), expected.at(index));
    }
}

QTEST_MAIN(TestHImageWidget)
#include "test_himagewidget.moc"

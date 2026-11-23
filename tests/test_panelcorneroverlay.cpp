#include <QColor>
#include <QCoreApplication>
#include <QImage>
#include <QPainter>
#include <QWidget>
#include <QtTest/QtTest>
#include <ui/widgets/PanelCornerOverlay.h>

using namespace DeepLux;

namespace {

const QColor kPanel("#1a1e25");
const QColor kBorder("#252c37");
const QColor kOutside("#14161b");
// 用洋红标出「覆盖层完全没碰过」的位置：覆盖层只应改四个角，其余像素必须原样保留。
const QColor kUntouched("#ff00ff");

QImage renderOverlay(PanelCornerOverlay& overlay, const QSize& size) {
    QImage surface(size, QImage::Format_ARGB32_Premultiplied);
    surface.fill(kUntouched);
    QPainter painter(&surface);
    overlay.render(&painter);
    painter.end();
    return surface;
}

int colorDistance(const QColor& a, const QColor& b) {
    return qAbs(a.red() - b.red()) + qAbs(a.green() - b.green()) + qAbs(a.blue() - b.blue());
}

} // namespace

class TestPanelCornerOverlay : public QObject {
    Q_OBJECT

private slots:
    void testCornersAreRoundedAndInteriorStaysPanel() {
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kPanel, kBorder, kOutside, 8);
        const QImage surface = renderOverlay(overlay, host.size());

        const QColor topLeft = surface.pixelColor(0, 0);
        const QColor inner = surface.pixelColor(1, 1);
        const QColor restored = surface.pixelColor(4, 4);
        QVERIFY2(colorDistance(topLeft, kOutside) < 12,
                 qPrintable(QString("corner tip must be the color behind the panel, got %1").arg(topLeft.name())));
        QVERIFY2(
            colorDistance(inner, kOutside) < 12,
            qPrintable(QString("pixel just inside the corner must still be outside color, got %1").arg(inner.name())));
        QVERIFY2(
            colorDistance(restored, kPanel) < 12,
            qPrintable(
                QString("inside the rounded corner must be restored to panel color, got %1").arg(restored.name())));
    }

    void testOnlyCornersAreTouched() {
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kPanel, kBorder, kOutside, 8);
        const QImage surface = renderOverlay(overlay, host.size());

        // 直边与中心必须原样保留：面板自己的 QSS 边框已经在那里，重复描边会加粗。
        const QPoint untouched[] = {QPoint(60, 0), QPoint(60, 40), QPoint(60, 79), QPoint(0, 40), QPoint(119, 40)};
        for (const QPoint& point : untouched) {
            const QColor got = surface.pixelColor(point);
            QVERIFY2(colorDistance(got, kUntouched) < 4, qPrintable(QString("overlay must not paint at (%1,%2), got %3")
                                                                        .arg(point.x())
                                                                        .arg(point.y())
                                                                        .arg(got.name())));
        }
    }

    void testCornerSquareIsPartiallyPainted() {
        // 「只把角刷成外部色」与「按圆角还原内部」的差别就在于角块既不是纯外部色、
        // 也不是纯面板色。这条断言能区分「圆角」与「把 8x8 角落整块涂掉」两种实现。
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kPanel, kBorder, kOutside, 8);
        const QImage surface = renderOverlay(overlay, host.size());

        int outsidePixels = 0;
        int panelPixels = 0;
        int borderPixels = 0;
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const QColor color = surface.pixelColor(x, y);
                outsidePixels += colorDistance(color, kOutside) < 12;
                panelPixels += colorDistance(color, kPanel) < 12;
                borderPixels += colorDistance(color, kBorder) < 12;
            }
        }
        QVERIFY2(outsidePixels > 0, "corner must expose the color behind the panel");
        QVERIFY2(panelPixels > 0, "corner must restore panel color inside the arc");
        QVERIFY2(outsidePixels + panelPixels < 64, "corner must not be a flat block");
        QVERIFY2(borderPixels > 0, "rounded border stroke is missing");
    }

    void testAllFourCornersRounded() {
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kPanel, kBorder, kOutside, 8);
        const QImage surface = renderOverlay(overlay, host.size());

        const QPoint corners[] = {QPoint(0, 0), QPoint(119, 0), QPoint(0, 79), QPoint(119, 79)};
        for (const QPoint& corner : corners) {
            QVERIFY2(colorDistance(surface.pixelColor(corner), kOutside) < 12,
                     qPrintable(QString("corner (%1,%2) is not rounded").arg(corner.x()).arg(corner.y())));
        }
    }

    void testZeroRadiusDrawsNothing() {
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kPanel, kBorder, kOutside, 0);
        const QImage surface = renderOverlay(overlay, host.size());
        QCOMPARE(surface.pixelColor(0, 0), kUntouched);
        QCOMPARE(surface.pixelColor(119, 79), kUntouched);
    }

    void testOverlayIsMouseTransparentAndFollowsHost() {
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        QVERIFY(overlay.testAttribute(Qt::WA_TransparentForMouseEvents));
        // 隐藏的控件 resize 不会派发 QResizeEvent（Qt 推迟到 show），
        // 所以必须先 show 再验证跟随；这也是面板真实的使用路径。
        host.show();
        QCoreApplication::processEvents();
        QCOMPARE(overlay.geometry(), host.rect());

        host.resize(200, 140);
        QCoreApplication::processEvents();
        QCOMPARE(overlay.geometry(), host.rect());
    }
};

QTEST_MAIN(TestPanelCornerOverlay)
#include "test_panelcorneroverlay.moc"

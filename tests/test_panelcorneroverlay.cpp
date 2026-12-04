#include <QColor>
#include <QCoreApplication>
#include <QImage>
#include <QPainter>
#include <QWidget>
#include <QtTest/QtTest>
#include <ui/widgets/PanelCornerOverlay.h>

using namespace DeepLux;

namespace {

const QColor kBorder("#252c37");
// cornerFill 显式指定时使用的面板色（日志 Dock 原生角落需要补回这一层）。
const QColor kPanel("#1a1e25");
const QColor kOutside("#14161b");
// 用洋红标出「覆盖层完全没碰过」的位置：覆盖层只应改四个角，其余像素必须原样保留。
const QColor kUntouched("#ff00ff");
// 模拟「伸进角里的不透明子控件」（页签条、标题条）：覆盖层不许把它擦掉。
const QColor kChild("#2e7d32");

QImage renderOverlay(PanelCornerOverlay& overlay, const QSize& size, const QColor& background) {
    QImage surface(size, QImage::Format_ARGB32_Premultiplied);
    surface.fill(background);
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
    void testCornerTipIsCutAwayToOutsideColor() {
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kBorder, kOutside, 8);
        const QImage surface = renderOverlay(overlay, host.size(), kUntouched);

        // 角尖在圆外，必须让出「面板外」的底色 —— 圆角就是这么来的。
        const QColor topLeft = surface.pixelColor(0, 0);
        const QColor inner = surface.pixelColor(1, 1);
        QVERIFY2(colorDistance(topLeft, kOutside) < 12,
                 qPrintable(QString("corner tip must be the color behind the panel, got %1").arg(topLeft.name())));
        QVERIFY2(
            colorDistance(inner, kOutside) < 12,
            qPrintable(QString("pixel just inside the corner must still be outside color, got %1").arg(inner.name())));
    }

    void testInsideTheArcIsNeverRepainted() {
        // 这是「页签左上角缺像素」的回归用例：面板的左上角里坐着页签条，
        // 覆盖层只该清掉圆角之外的缺口，圆角以内一个像素都不许动。
        // 早先的实现会先刷整块外部色、再按圆角路径刷回面板色，
        // 于是页签的描边被面板色盖掉，看起来就是「角上少了几个像素」。
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kBorder, kOutside, 8);
        const QImage surface = renderOverlay(overlay, host.size(), kChild);

        const QPoint inside[] = {QPoint(4, 4), QPoint(6, 3), QPoint(3, 6), QPoint(5, 5)};
        for (const QPoint& point : inside) {
            const QColor got = surface.pixelColor(point);
            QVERIFY2(colorDistance(got, kChild) < 12,
                     qPrintable(QString("overlay must not repaint inside the arc at (%1,%2), got %3 (expected %4)")
                                    .arg(point.x())
                                    .arg(point.y())
                                    .arg(got.name(), kChild.name())));
        }
    }

    void testExplicitCornerFillOnlyPaintsInsideTheArc() {
        // cornerFill 是给「角内是原生透明子控件」的宿主（日志 Dock）用的可选项：
        // 缺口仍要露出 workspace，弧内才补面板色，弧外和四角之外都不能被波及。
        // 默认不传时继续走 testInsideTheArcIsNeverRepainted 的「一个像素不动」契约。
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kBorder, kOutside, 8, kPanel);
        const QImage surface = renderOverlay(overlay, host.size(), kChild);

        // 缺口（圆外）不能被角内填充吃掉。
        const QPoint outside[] = {QPoint(0, 0), QPoint(1, 1), QPoint(119, 0), QPoint(119, 79), QPoint(0, 79)};
        for (const QPoint& point : outside) {
            const QColor got = surface.pixelColor(point);
            QVERIFY2(colorDistance(got, kOutside) < 12,
                     qPrintable(QString("cornerFill must not cover the notch at (%1,%2), got %3")
                                    .arg(point.x())
                                    .arg(point.y())
                                    .arg(got.name())));
        }

        // 四个角的弧内必须被补成面板色 —— 这条是「漏出原生灰」的回归判据。
        const QPoint inside[] = {QPoint(4, 4), QPoint(115, 4), QPoint(4, 75), QPoint(115, 75)};
        for (const QPoint& point : inside) {
            const QColor got = surface.pixelColor(point);
            QVERIFY2(colorDistance(got, kPanel) < 12,
                     qPrintable(QString("cornerFill must cover the arc interior at (%1,%2), got %3 (expected %4)")
                                    .arg(point.x())
                                    .arg(point.y())
                                    .arg(got.name(), kPanel.name())));
        }

        // 角块之外仍是宿主自己的内容，不能被整块刷掉。
        const QPoint untouched[] = {QPoint(60, 0), QPoint(60, 40), QPoint(60, 79), QPoint(0, 40), QPoint(119, 40)};
        for (const QPoint& point : untouched) {
            const QColor got = surface.pixelColor(point);
            QVERIFY2(colorDistance(got, kChild) < 4,
                     qPrintable(QString("cornerFill must not spread outside corners at (%1,%2), got %3")
                                    .arg(point.x())
                                    .arg(point.y())
                                    .arg(got.name())));
        }
    }

    void testOnlyCornersAreTouched() {
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kBorder, kOutside, 8);
        const QImage surface = renderOverlay(overlay, host.size(), kUntouched);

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

    void testCornerSquareIsNotAFlatBlock() {
        // 「补缺口」与「把 8x8 角块整块涂掉」的差别：角块里必须同时存在
        // 缺口（外部色）、弧线描边，以及未被动过的内部像素。
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kBorder, kOutside, 8);
        const QImage surface = renderOverlay(overlay, host.size(), kUntouched);

        int outsidePixels = 0;
        int untouchedPixels = 0;
        int borderPixels = 0;
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const QColor color = surface.pixelColor(x, y);
                outsidePixels += colorDistance(color, kOutside) < 12;
                untouchedPixels += colorDistance(color, kUntouched) < 12;
                borderPixels += colorDistance(color, kBorder) < 12;
            }
        }
        QVERIFY2(outsidePixels > 0, "corner must expose the color behind the panel");
        QVERIFY2(untouchedPixels > 0, "corner interior must be left alone (no repaint inside the arc)");
        QVERIFY2(outsidePixels + untouchedPixels < 64, "corner must not be a flat block");
        QVERIFY2(borderPixels > 0, "rounded border stroke is missing");
    }

    void testAllFourCornersRounded() {
        QWidget host;
        host.resize(120, 80);
        PanelCornerOverlay overlay(&host);
        overlay.setAppearance(kBorder, kOutside, 8);
        const QImage surface = renderOverlay(overlay, host.size(), kUntouched);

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
        overlay.setAppearance(kBorder, kOutside, 0);
        const QImage surface = renderOverlay(overlay, host.size(), kUntouched);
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

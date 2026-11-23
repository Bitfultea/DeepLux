#include <QColor>
#include <QCoreApplication>
#include <QImage>
#include <QPainter>
#include <QRect>
#include <QtTest/QtTest>
#include <ui/widgets/TopArcDecoration.h>

using namespace DeepLux;

namespace {

void renderDecoration(TopArcDecoration& decoration, const QSize& size) {
    decoration.resize(size);
    QImage surface(size, QImage::Format_ARGB32_Premultiplied);
    surface.fill(Qt::transparent);
    QPainter painter(&surface);
    decoration.render(&painter);
}

} // namespace

class TestTopArcDecoration : public QObject {
    Q_OBJECT

private slots:
    void testDefaultMetricsAndMouseTransparency() {
        TopArcDecoration decoration;
        QCOMPARE(decoration.arcRadius(), 8);
        QCOMPARE(decoration.spacing(), 6);
        QCOMPARE(static_cast<int>(decoration.mode()), static_cast<int>(TopArcDecoration::ArcMode::Outward));
        QVERIFY(decoration.testAttribute(Qt::WA_TransparentForMouseEvents));
    }

    void testModeSwitchCanRenderAllModesOffscreen() {
        TopArcDecoration decoration;
        decoration.setTheme(ThemeManager::tokens(true), ThemeManager::layoutMetrics());
        decoration.setMode(TopArcDecoration::ArcMode::Outward);
        QCOMPARE(static_cast<int>(decoration.mode()), static_cast<int>(TopArcDecoration::ArcMode::Outward));
        renderDecoration(decoration, QSize(320, 9));

        decoration.setMode(TopArcDecoration::ArcMode::Round);
        QCOMPARE(static_cast<int>(decoration.mode()), static_cast<int>(TopArcDecoration::ArcMode::Round));
        renderDecoration(decoration, QSize(320, 9));

        decoration.setMode(TopArcDecoration::ArcMode::Off);
        QCOMPARE(static_cast<int>(decoration.mode()), static_cast<int>(TopArcDecoration::ArcMode::Off));
        renderDecoration(decoration, QSize(320, 9));
    }

    void testThemeInjectionUsesPanelToken() {
        TopArcDecoration decoration;
        const LayoutMetrics metrics = ThemeManager::layoutMetrics();
        const ThemeTokens dark = ThemeManager::tokens(true);
        const ThemeTokens light = ThemeManager::tokens(false);

        decoration.setTheme(dark, metrics);
        QCOMPARE(decoration.panelColor(), QColor(dark.panel));
        QCOMPARE(decoration.arcRadius(), metrics.arcRadius);
        QCOMPARE(decoration.spacing(), metrics.baseSpacing);

        decoration.setTheme(light, metrics);
        QCOMPARE(decoration.panelColor(), QColor(light.panel));
    }

    void testPlaceAtUsesToolbarBottomGeometry() {
        TopArcDecoration decoration;
        decoration.placeAt(104, 3, 640);
        QCOMPARE(decoration.geometry(), QRect(3, 104, 640, decoration.arcRadius() + 1));
    }

    // 外卷弧脚必须是「贴着角尖的月牙」，不是整块 r×r 实心方块。
    // 判别点取 r×r 方块内、圆心 (r,r) 距离 < r 的像素：月牙方案那里是空的，
    // 早先的实心方块方案会把它填满（底边两端各挂一个硬台阶）。
    void testOutwardModePaintsCornerCrescentInsteadOfSolidBlock() {
        TopArcDecoration decoration;
        decoration.setTheme(ThemeManager::tokens(true), ThemeManager::layoutMetrics());
        decoration.setMode(TopArcDecoration::ArcMode::Outward);

        const QSize size(64, decoration.arcRadius() + 1);
        // 必须先按渲染尺寸 resize：右脚坐标依赖控件宽度，若沿用默认宽度，
        // 右脚会落在画布之外，看上去像「右侧没画」。
        decoration.resize(size);
        QImage surface(size, QImage::Format_ARGB32_Premultiplied);
        surface.fill(Qt::transparent);
        {
            QPainter painter(&surface);
            decoration.render(&painter);
        }

        const int r = decoration.arcRadius();
        const auto alphaAt = [&surface](int x, int y) { return qAlpha(surface.pixel(x, y)); };

        // 角尖侧（圆外）必须被填满 —— 弧脚的颜色来自面板色，不透明。
        QVERIFY2(alphaAt(0, 0) > 200, "arc foot must cover the corner tip");
        QVERIFY2(alphaAt(1, 1) > 200, "arc foot must cover the area outside the arc near the corner");
        QVERIFY2(alphaAt(size.width() - 1, 0) > 200, "right arc foot must mirror the left one");

        // 圆内必须留空：这里正是月牙与实心方块的分界。
        QVERIFY2(alphaAt(r / 2, r / 2) == 0, "inside the corner arc must stay transparent (crescent, not a block)");
        QVERIFY2(alphaAt(r - 1, r - 1) == 0, "inner corner of the arc box must stay transparent");
        QVERIFY2(alphaAt(r - 1, 1) == 0, "just inside the arc must stay transparent");
        QVERIFY2(alphaAt(size.width() - (r / 2), r / 2) == 0, "right arc foot must not fill the arc interior");

        // 两脚之间与 r×r 方块之外不画任何东西。
        QVERIFY2(alphaAt(size.width() / 2, 0) == 0, "nothing may be painted between the two feet");
        QVERIFY2(alphaAt(2 * r, 0) == 0, "arc foot must not extend past the arc box");
    }
};

QTEST_MAIN(TestTopArcDecoration)
#include "test_toparcdecoration.moc"

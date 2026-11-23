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
};

QTEST_MAIN(TestTopArcDecoration)
#include "test_toparcdecoration.moc"

#include <QAbstractItemView>
#include <QAction>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QHash>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QtTest/QtTest>
#include <core/base/ModuleBase.h>
#include <core/geometry/MeasurementData.h>
#include <core/manager/PluginManager.h>
#include <core/model/ImageData.h>
#include <ui/ThemeManager.h>
#include <ui/widgets/ModuleInspectorPanel.h>

using namespace DeepLux;

namespace {

// 结果页已从两列 QTableWidget 改为「分组卡片 + 大号结果卡」，字段名挂在 fieldLabel
// 动态属性上。以下三个辅助函数保持原有断言的等价强度：仍然逐字段校验真实文本，
// 只是不再依赖表格行号。
QString inspectorFieldValue(ModuleInspectorPanel& panel, const QString& label) {
    const QList<QLabel*> labels = panel.findChildren<QLabel*>();
    for (QLabel* candidate : labels) {
        if (candidate->property("fieldLabel").toString() == label) {
            return candidate->text();
        }
    }
    return QString();
}

QLabel* inspectorFieldLabel(ModuleInspectorPanel& panel, const QString& label) {
    const QList<QLabel*> labels = panel.findChildren<QLabel*>();
    for (QLabel* candidate : labels) {
        if (candidate->property("fieldLabel").toString() == label) {
            return candidate;
        }
    }
    return nullptr;
}

int inspectorFieldCount(ModuleInspectorPanel& panel) {
    int count = 0;
    const QList<QLabel*> labels = panel.findChildren<QLabel*>();
    for (QLabel* candidate : labels) {
        if (!candidate->property("fieldLabel").toString().isEmpty()) {
            ++count;
        }
    }
    return count;
}

/// 标题实际画出来的墨迹，必须与「同字体、同画笔、同对齐方式」画出的 expected 一致。
/// 只比几何（标签宽度、省略串有多长）发现不了「根本没画省略号、只是被右边界裁掉」这类回归。
/// 返回空串表示一致；否则返回差异计数，供 QVERIFY2 打印。
QString labelInkMismatch(QLabel* widget, const QString& expected) {
    const QImage grabbed = widget->grab().toImage().convertToFormat(QImage::Format_ARGB32);
    QImage reference(grabbed.size(), QImage::Format_ARGB32_Premultiplied);
    reference.fill(Qt::transparent);
    const QColor pen = widget->palette().color(widget->foregroundRole());
    const QRect contents = widget->contentsRect();
    {
        QPainter painter(&reference);
        painter.setFont(widget->font());
        painter.setPen(pen);
        painter.drawText(contents, widget->alignment(), expected);
    }

    // 控件底色取抓图里出现最多的颜色，不假设它是哪种主题色。
    QHash<QRgb, int> histogram;
    for (int y = 0; y < grabbed.height(); ++y)
        for (int x = 0; x < grabbed.width(); ++x)
            ++histogram[grabbed.pixel(x, y)];
    QRgb background = 0;
    int backgroundHits = -1;
    for (auto it = histogram.cbegin(); it != histogram.cend(); ++it) {
        if (it.value() > backgroundHits) {
            backgroundHits = it.value();
            background = it.key();
        }
    }

    int expectedInk = 0;
    int missing = 0;
    int extra = 0;
    for (int y = 0; y < grabbed.height(); ++y) {
        for (int x = 0; x < grabbed.width(); ++x) {
            const bool wanted = qAlpha(reference.pixel(x, y)) >= 8;
            const bool painted = grabbed.pixel(x, y) != background;
            if (wanted)
                ++expectedInk;
            if (wanted && !painted)
                ++missing;
            if (!wanted && painted)
                ++extra;
        }
    }
    // 参考图里 alpha<8 的抗锯齿边缘在底色上四舍五入后可能消失，不参与比对；
    // 容忍 5% 以内的缺墨——「标题完整绘出、无裁切/省略」是本检查的核心断言，保持严格。
    // 多出的墨迹容忍放宽到 25%：跨环境字体版本/字形光栅化差异会产生 9-16% 的边缘墨迹
    // （CI ubuntu-24.04 与 Qt6 runner 实测，本地开发机为零）；而「画了参考图里没有的字」
    // 会产生 ~100% 的多出墨迹、且同时触发上面严格的缺墨检查——25% 完全捕获该失效模式。
    if (expectedInk > 0 && missing * 20 <= expectedInk && extra * 4 <= expectedInk)
        return QString();
    return QStringLiteral("expected ink px=%1, not painted=%2, painted outside=%3, pen=%4, background=%5")
        .arg(expectedInk)
        .arg(missing)
        .arg(extra)
        .arg(pen.name())
        .arg(QColor(background).name());
}

} // namespace

class InspectorTestModule : public ModuleBase {
    Q_OBJECT

public:
    explicit InspectorTestModule(const QString& id = "inspector-test") {
        m_moduleId = id;
        m_name = QStringLiteral("Inspector Test Module");
        m_category = QStringLiteral("test");
        m_params = QJsonObject{
            {"param1", 1.5},
            {"param2", QStringLiteral("hello")},
        };
        m_defaultParams = m_params;
    }

    bool process(const ImageData& input, ImageData& output) override {
        Q_UNUSED(input)
        QImage img(8, 8, QImage::Format_RGB32);
        img.fill(Qt::green);
        output = ImageData(img);
        output.setData(QStringLiteral("area"), 42.5);
        output.setData(QStringLiteral("count"), 7);
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

/// 使用真实插件契约形状的参数/输出：specUpperLimit（参数）+ is_pass（布尔输出）。
class ToleranceTestModule : public ModuleBase {
    Q_OBJECT

public:
    explicit ToleranceTestModule(bool pass) : m_pass(pass) {
        m_moduleId = QStringLiteral("com.deeplux.plugin.gapmeasure3d");
        m_name = QStringLiteral("Tolerance Test Module");
        m_params = QJsonObject{{QStringLiteral("specUpperLimit"), 10.0}};
        m_defaultParams = m_params;
    }

    bool process(const ImageData& input, ImageData& output) override {
        Q_UNUSED(input)
        output = ImageData(QImage(8, 8, QImage::Format_RGB32));
        output.setData(QStringLiteral("gap_width"), 9.5);
        output.setData(QStringLiteral("is_pass"), m_pass);
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    bool m_pass = true;
};

/// 插件名十几个字：最小宽度 280px 下标题栏不可能完整放下。
class LongNameModule : public ModuleBase {
    Q_OBJECT

public:
    LongNameModule() {
        m_moduleId = QStringLiteral("com.deeplux.plugin.longname");
        m_name = QStringLiteral("超高精度三维点云拼接与配准模块");
    }

    bool process(const ImageData& input, ImageData& output) override {
        Q_UNUSED(input)
        output = ImageData(QImage(8, 8, QImage::Format_RGB32));
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

/// 四个字的常规插件名：最小宽度下要完整显示，靠的是插件图标让位。
class ShortNameModule : public InspectorTestModule {
    Q_OBJECT
public:
    ShortNameModule() {
        m_name = QStringLiteral("图像采集");
    }
};

class TestModuleInspectorPanel : public QObject {
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    void testEmptyStateWhenNoSelection();
    void testSetModuleShowsNameAndIcon();
    void testSetOutputShowsResultsData();
    void testToleranceAndOkNgShownFromRealResultData();
    void testGrabImageResultsShowImageAndPointCloudInfo();
    void testFailureWithoutImageShowsReadableError();
    void testSetDirtyShowsRerunHint();
    void testSetModuleClearsDirtyState();
    void testCollapsedEmptyStateStaysHidden();
    void testSetPinnedPreventsSelectionSwitch();
    void testThemeSwitchDoesNotCrash();
    void testCloseSignalEmitted();
    void testPrimaryAndOverflowActions();
    void testBottomBarStaysSingleRowAtMinimumWidth();
    void testBottomBarKeepsActionsInsideWhenTheyDoNotFit();
    void testNoteEditorOpensOnDemandAndCommits();
    void testRejectedNoteKeepsDraft();
    void testLongResultValuesStayVisibleAtMinimumWidth();
    void testWrappedValuePaintsEveryLine();
    void testLongModuleNameElidesWithoutSqueezingHeaderControls();
    void testShortModuleNameStaysReadableAtMinimumWidth();
    void testSetModuleFollowedBySetOutputUpdatesStatusBadge();
    void testInputSourceComboRealPopupClickDoesNotCrash();
};

void TestModuleInspectorPanel::init() {}
void TestModuleInspectorPanel::cleanup() {}

void TestModuleInspectorPanel::testEmptyStateWhenNoSelection() {
    ModuleInspectorPanel panel;
    panel.show();
    QVERIFY(panel.currentInstanceId().isEmpty());
    QVERIFY(!panel.isPinned());

    // The empty state widget should exist and be visible
    QWidget* emptyState = panel.findChild<QWidget*>("InspectorEmptyState");
    QVERIFY(emptyState != nullptr);
    QVERIFY2(emptyState->isVisibleTo(&panel), "Empty state should be visible when no module is selected");
}

void TestModuleInspectorPanel::testSetModuleShowsNameAndIcon() {
    ModuleInspectorPanel panel;
    InspectorTestModule module;

    PluginInfo info;
    panel.setModule(&module, QStringLiteral("inst_1"), info);

    QCOMPARE(panel.currentInstanceId(), QString("inst_1"));

    // The module name should be displayed in the header
    QLabel* nameLabel = panel.findChild<QLabel*>("InspectorModuleName");
    QVERIFY(nameLabel != nullptr);
    QCOMPARE(nameLabel->text(), module.name());

    // Empty state should be hidden
    QWidget* emptyState = panel.findChild<QWidget*>("InspectorEmptyState");
    QVERIFY(emptyState != nullptr);
    QVERIFY(!emptyState->isVisible());

    QLabel* redundantTitle = panel.findChild<QLabel*>("PropertyPanelTitle");
    QVERIFY2(redundantTitle == nullptr, "Inspector header should be the single module title");
    QToolButton* infoToggle = panel.findChild<QToolButton*>("ModuleInfoToggle");
    QWidget* infoContent = panel.findChild<QWidget*>("ModuleInfoContent");
    QVERIFY(infoToggle != nullptr);
    QVERIFY(infoContent != nullptr);
    QVERIFY2(infoContent->isHidden(), "Technical module metadata should be collapsed by default");
    infoToggle->setChecked(true);
    QVERIFY2(!infoContent->isHidden(), "Technical module metadata should remain available on demand");
}

void TestModuleInspectorPanel::testSetOutputShowsResultsData() {
    ModuleInspectorPanel panel;
    InspectorTestModule module;

    PluginInfo info;
    // Build ui.results metadata
    QJsonObject resultsMeta;
    QJsonObject areaMeta;
    areaMeta["label"] = QStringLiteral("面积");
    areaMeta["unit"] = QStringLiteral("px");
    areaMeta["order"] = 1;
    resultsMeta["area"] = areaMeta;
    QJsonObject countMeta;
    countMeta["label"] = QStringLiteral("数量");
    countMeta["order"] = 2;
    resultsMeta["count"] = countMeta;
    QJsonObject uiObj;
    uiObj["results"] = resultsMeta;
    info.ui = uiObj;

    panel.setModule(&module, QStringLiteral("inst_1"), info);

    // Process the module to generate output
    ImageData input, output;
    module.process(input, output);
    QVERIFY(output.isValid());

    panel.setOutput(output, true, 15);

    // The result cards should contain real output data
    QVERIFY2(inspectorFieldCount(panel) >= 2, "Result cards should contain at least 2 fields of output data");

    // Check status label shows success
    QLabel* statusLabel = panel.findChild<QLabel*>("InspectorStatus");
    QVERIFY(statusLabel != nullptr);
    QVERIFY(statusLabel->text().contains(QStringLiteral("成功")));
}

void TestModuleInspectorPanel::testToleranceAndOkNgShownFromRealResultData() {
    PluginInfo info;
    QJsonObject parameters;
    QJsonObject specMeta;
    specMeta[QStringLiteral("label")] = QStringLiteral("规格上限(mm)");
    parameters[QStringLiteral("specUpperLimit")] = specMeta;
    QJsonObject results;
    QJsonObject gapMeta;
    gapMeta[QStringLiteral("label")] = QStringLiteral("间隙宽度");
    gapMeta[QStringLiteral("unit")] = QStringLiteral("mm");
    gapMeta[QStringLiteral("precision")] = 3;
    results[QStringLiteral("gap_width")] = gapMeta;
    QJsonObject uiObj;
    uiObj[QStringLiteral("parameters")] = parameters;
    uiObj[QStringLiteral("results")] = results;
    info.ui = uiObj;

    ModuleInspectorPanel panel;
    ToleranceTestModule passModule(true);
    panel.setModule(&passModule, QStringLiteral("gap_1"), info);
    ImageData output;
    QVERIFY(passModule.process(ImageData(), output));
    panel.setOutput(output, true, 12);

    const QString toleranceText = inspectorFieldValue(panel, QStringLiteral("公差"));
    QVERIFY2(toleranceText.contains(QStringLiteral("10.000")),
             "Tolerance must come from the module's real specUpperLimit parameter");
    QVERIFY2(toleranceText.contains(QStringLiteral("mm")), "Tolerance must keep the real unit");

    QLabel* okBadge = inspectorFieldLabel(panel, QStringLiteral("判定"));
    QVERIFY2(okBadge != nullptr, "Result verdict must be shown beside the measurement");
    QCOMPARE(okBadge->text(), QStringLiteral("OK"));
    QCOMPARE(okBadge->property("verdictColor").toString(), ThemeManager::tokens(false).green);
    QVERIFY2(okBadge->property("verdictPass").toBool(), "OK verdict must be flagged as passing");
    QVERIFY2(okBadge->styleSheet().contains(ThemeManager::tokens(false).green),
             "Verdict badge must be drawn in the passing colour");

    ToleranceTestModule failModule(false);
    ModuleInspectorPanel failPanel;
    failPanel.setModule(&failModule, QStringLiteral("gap_2"), info);
    ImageData failOutput;
    QVERIFY(failModule.process(ImageData(), failOutput));
    failPanel.setOutput(failOutput, true, 12);
    QLabel* ngBadge = inspectorFieldLabel(failPanel, QStringLiteral("判定"));
    QVERIFY2(ngBadge != nullptr, "Failed verdict must also be shown");
    QCOMPARE(ngBadge->text(), QStringLiteral("NG"));
    QCOMPARE(ngBadge->property("verdictColor").toString(), ThemeManager::tokens(false).red);
    QVERIFY2(!ngBadge->property("verdictPass").toBool(), "NG verdict must be flagged as failing");
    QVERIFY2(ngBadge->styleSheet().contains(ThemeManager::tokens(false).red),
             "NG badge must be drawn in the failing colour");
}

void TestModuleInspectorPanel::testGrabImageResultsShowImageAndPointCloudInfo() {
    ModuleInspectorPanel panel;
    InspectorTestModule module(QStringLiteral("com.deeplux.plugin.grabimage"));
    PluginInfo info;
    info.id = module.moduleId();
    panel.setModule(&module, QStringLiteral("grab_1"), info);

    ImageData output(QImage(640, 480, QImage::Format_RGB888));
    panel.setOutput(output, true, 15);

    const auto valueFor = [&panel](const QString& label) { return inspectorFieldValue(panel, label); };
    QCOMPARE(valueFor(QStringLiteral("图像尺寸")), QStringLiteral("640 × 480"));
    QCOMPARE(valueFor(QStringLiteral("通道数")), QStringLiteral("3"));

    PointCloudData cloud;
    cloud.points = {Eigen::Vector3d(-1.0, 2.0, 0.0), Eigen::Vector3d(3.0, -4.0, 5.0), Eigen::Vector3d(0.0, 1.0, -2.0)};
    MeasurementData::setPointCloud(output, cloud);
    panel.setOutput(output, true, 15);
    QCOMPARE(valueFor(QStringLiteral("3D 点数")), QStringLiteral("3"));
    QCOMPARE(valueFor(QStringLiteral("3D AABB 最小值")), QStringLiteral("(-1, -4, -2)"));
    QCOMPARE(valueFor(QStringLiteral("3D AABB 最大值")), QStringLiteral("(3, 2, 5)"));
}

void TestModuleInspectorPanel::testFailureWithoutImageShowsReadableError() {
    ModuleInspectorPanel panel;
    InspectorTestModule module;
    panel.setModule(&module, QStringLiteral("inst_1"), PluginInfo{});

    panel.setOutput(ImageData(), false, 7);

    auto* statusLabel = panel.findChild<QLabel*>("InspectorStatus");
    QVERIFY(statusLabel != nullptr);
    QVERIFY(statusLabel->text().contains(QStringLiteral("失败")));
    QCOMPARE(inspectorFieldCount(panel), 1);
    QLabel* errorLabel = inspectorFieldLabel(panel, QStringLiteral("错误"));
    QVERIFY2(errorLabel != nullptr, "Failure must render a readable error field");
    QVERIFY(!errorLabel->text().isEmpty());
    QVERIFY2(errorLabel->wordWrap(), "Long error text must wrap inside the result card");
    QCOMPARE(errorLabel->toolTip(), errorLabel->text());
}

void TestModuleInspectorPanel::testSetDirtyShowsRerunHint() {
    ModuleInspectorPanel panel;
    InspectorTestModule module;

    PluginInfo info;
    panel.setModule(&module, QStringLiteral("inst_1"), info);

    // First set some output
    ImageData input, output;
    module.process(input, output);
    panel.setOutput(output, true, 10);

    // Mark dirty
    panel.setDirty(true);

    // Dirty state 应通过标题栏小色点指示（而非文字）
    QLabel* dirtyDot = panel.findChild<QLabel*>("InspectorDirtyDot");
    QVERIFY2(dirtyDot != nullptr, "Dirty state should expose a small color dot in the header");
    QVERIFY2(dirtyDot->isVisibleTo(&panel), "Dirty state dot should be visible when module is dirty");

    // 结果卡片不应重复提示「重新运行」（标题栏色点已经承担该语义）
    QCOMPARE(inspectorFieldCount(panel), 0);

    bool foundHint = false;
    const QList<QLabel*> resultLabels = panel.findChildren<QLabel*>();
    for (QLabel* label : resultLabels) {
        if (label->text().contains(QStringLiteral("重新运行"))) {
            foundHint = true;
            break;
        }
    }
    QVERIFY2(!foundHint, "Dirty state should not duplicate hint in result cards");

    // Clear dirty state should hide the dot
    panel.setDirty(false);
    QVERIFY2(!dirtyDot->isVisibleTo(&panel), "Dirty state dot should be hidden when module is not dirty");
}

void TestModuleInspectorPanel::testSetModuleClearsDirtyState() {
    ModuleInspectorPanel panel;
    InspectorTestModule first(QStringLiteral("first"));
    InspectorTestModule second(QStringLiteral("second"));
    auto* dirtyDot = panel.findChild<QLabel*>("InspectorDirtyDot");
    QVERIFY(dirtyDot != nullptr);

    panel.setModule(&first, QStringLiteral("first_1"), PluginInfo{});
    panel.setDirty(true);
    QVERIFY(!dirtyDot->isHidden());

    panel.setModule(&second, QStringLiteral("second_1"), PluginInfo{});
    QVERIFY(dirtyDot->isHidden());
}

void TestModuleInspectorPanel::testCollapsedEmptyStateStaysHidden() {
    ModuleInspectorPanel panel;
    auto* emptyState = panel.findChild<QWidget*>("InspectorEmptyState");
    QVERIFY(emptyState != nullptr);

    panel.clear();
    panel.setLayoutMode(ModuleInspectorPanel::LayoutMode::Collapsed);
    QVERIFY(emptyState->isHidden());

    panel.setLayoutMode(ModuleInspectorPanel::LayoutMode::Docked);
    QVERIFY(!emptyState->isHidden());
}

void TestModuleInspectorPanel::testSetPinnedPreventsSelectionSwitch() {
    ModuleInspectorPanel panel;
    InspectorTestModule module;

    PluginInfo info;
    panel.setModule(&module, QStringLiteral("inst_1"), info);

    // Pin the inspector
    panel.setPinned(true);
    QVERIFY(panel.isPinned());

    // The pin button should reflect the pinned state
    QToolButton* pinBtn = panel.findChild<QToolButton*>("InspectorPinBtn");
    QVERIFY(pinBtn != nullptr);
    QVERIFY(pinBtn->isChecked());
}

void TestModuleInspectorPanel::testThemeSwitchDoesNotCrash() {
    ModuleInspectorPanel panel;
    InspectorTestModule module;

    PluginInfo info;
    panel.setModule(&module, QStringLiteral("inst_1"), info);

    // Switch to dark theme
    panel.applyTheme(true);
    // Switch to light theme
    panel.applyTheme(false);
    // Should not crash
    QVERIFY(true);
}

void TestModuleInspectorPanel::testCloseSignalEmitted() {
    ModuleInspectorPanel panel;
    QSignalSpy spy(&panel, &ModuleInspectorPanel::closeRequested);

    QToolButton* closeBtn = panel.findChild<QToolButton*>("InspectorCloseBtn");
    QVERIFY(closeBtn != nullptr);

    QTest::mouseClick(closeBtn, Qt::LeftButton);

    QCOMPARE(spy.count(), 1);
}

void TestModuleInspectorPanel::testPrimaryAndOverflowActions() {
    ModuleInspectorPanel panel;
    InspectorTestModule module;
    panel.setModule(&module, QStringLiteral("inst_1"), PluginInfo{});

    auto* rerunButton = panel.findChild<QPushButton*>("InspectorRerunBtn");
    auto* moreButton = panel.findChild<QToolButton*>("InspectorMoreBtn");
    QAction* advancedAction = panel.findChild<QAction*>("InspectorAdvancedAction");
    QAction* resetAction = panel.findChild<QAction*>("InspectorResetAction");
    QVERIFY2(rerunButton != nullptr, "Rerun should remain the inspector's visible primary action");
    QVERIFY2(moreButton != nullptr && moreButton->menu() != nullptr,
             "Secondary inspector actions should live in one overflow menu");
    QVERIFY(advancedAction != nullptr);
    QVERIFY(resetAction != nullptr);

    QSignalSpy advancedSpy(&panel, &ModuleInspectorPanel::advancedConfigRequested);
    QSignalSpy resetSpy(&panel, &ModuleInspectorPanel::resetDefaultsRequested);
    advancedAction->trigger();
    resetAction->trigger();
    QCOMPARE(advancedSpy.count(), 1);
    QCOMPARE(resetSpy.count(), 1);
}

namespace {

// 底栏控件分属两行容器，比较位置前统一换算到面板坐标。
QRect rectInPanel(QWidget* widget, QWidget* panel) {
    return QRect(widget->mapTo(panel, QPoint(0, 0)), widget->size());
}

// 把控件矩形换算到结果页滚动视口的坐标，用于判断值是否真的落在可视区内。
QRect rectInResultsViewport(QWidget* widget, const QScrollArea* scroll) {
    return QRect(widget->mapTo(scroll->viewport(), QPoint(0, 0)), widget->size());
}

} // namespace

void TestModuleInspectorPanel::testBottomBarStaysSingleRowAtMinimumWidth() {
    ModuleInspectorPanel panel;
    panel.setStyleSheet(ThemeManager::styleSheet(false));
    panel.setLayoutMode(ModuleInspectorPanel::LayoutMode::Floating);
    panel.resize(ThemeManager::layoutMetrics().inspectorMinWidth, 500);
    InspectorTestModule module;
    panel.setModule(&module, QStringLiteral("single-row"), PluginInfo{});
    panel.show();
    QCoreApplication::processEvents();

    auto* rerunButton = panel.findChild<QPushButton*>("InspectorRerunBtn");
    auto* enabledCheck = panel.findChild<QCheckBox*>("InspectorEnabledCheck");
    auto* breakpointButton = panel.findChild<QToolButton*>("InspectorBreakpointBtn");
    auto* noteButton = panel.findChild<QToolButton*>("InspectorNoteBtn");
    auto* moreButton = panel.findChild<QToolButton*>("InspectorMoreBtn");
    QWidget* bottomBar = panel.findChild<QWidget*>("InspectorBottomBar");
    QWidget* noteRow = panel.findChild<QWidget*>("InspectorNoteRow");
    QVERIFY(rerunButton && enabledCheck && breakpointButton && noteButton && moreButton && bottomBar && noteRow);

    const QList<QWidget*> controls{rerunButton, enabledCheck, breakpointButton, noteButton, moreButton};
    const int rerunCenter = rerunButton->geometry().center().y();
    for (QWidget* control : controls) {
        QVERIFY2(control->isVisible(), "All five inspector actions must stay on screen at the minimum width");
        QVERIFY2(qAbs(control->geometry().center().y() - rerunCenter) <= 2,
                 qPrintable(QStringLiteral("%1 centre y=%2, rerun centre y=%3")
                                .arg(control->objectName())
                                .arg(control->geometry().center().y())
                                .arg(rerunCenter)));
        QVERIFY2(control->geometry().right() <= bottomBar->contentsRect().right(),
                 qPrintable(QStringLiteral("%1 is pushed outside the bottom bar").arg(control->objectName())));
    }
    // 只有一行：操作栏高度 = 主按钮高度 + 上下边距（+1px 顶边框）。
    QVERIFY2(bottomBar->height() <= rerunButton->height() + 13,
             qPrintable(QStringLiteral("bottom bar is %1px tall").arg(bottomBar->height())));
    QVERIFY(noteRow->isHidden());
    QVERIFY(panel.findChild<QWidget*>("InspectorStateRow")->isHidden());
    QVERIFY(!breakpointButton->icon().isNull());
    QVERIFY(!noteButton->icon().isNull());
}

void TestModuleInspectorPanel::testBottomBarKeepsActionsInsideWhenTheyDoNotFit() {
    ModuleInspectorPanel panel;
    panel.setStyleSheet(ThemeManager::styleSheet(false));
    panel.setLayoutMode(ModuleInspectorPanel::LayoutMode::Floating);
    panel.resize(285, 500);
    InspectorTestModule module;
    panel.setModule(&module, QStringLiteral("scaled-text"), PluginInfo{});
    panel.show();

    auto* rerunButton = panel.findChild<QPushButton*>("InspectorRerunBtn");
    QVERIFY(rerunButton != nullptr);
    auto* enabledCheck = panel.findChild<QCheckBox*>("InspectorEnabledCheck");
    auto* moreButton = panel.findChild<QToolButton*>("InspectorMoreBtn");
    auto* breakpointButton = panel.findChild<QToolButton*>("InspectorBreakpointBtn");
    auto* noteButton = panel.findChild<QToolButton*>("InspectorNoteBtn");
    QWidget* stateRow = panel.findChild<QWidget*>("InspectorStateRow");
    QWidget* bottomBar = panel.findChild<QWidget*>("InspectorBottomBar");
    QVERIFY(enabledCheck && moreButton && breakpointButton && noteButton && stateRow && bottomBar);
    const QList<QWidget*> controls{rerunButton, enabledCheck, moreButton, breakpointButton, noteButton};

    // 字号变大：尺寸提示变了而面板宽度没变（不触发 resizeEvent），仍必须重新判断行数。
    QFont scaledFont = rerunButton->font();
    scaledFont.setPixelSize(24);
    rerunButton->setFont(scaledFont);
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    // 任何控件都不能被压到小于自己的最小尺寸。
    QVERIFY2(rerunButton->width() >= rerunButton->minimumSizeHint().width(),
             qPrintable(QStringLiteral("rerun button is squeezed to %1px, needs %2px")
                            .arg(rerunButton->width())
                            .arg(rerunButton->minimumSizeHint().width())));
    QVERIFY2(stateRow->isVisible(), "Controls that do not fit on one line must wrap onto a real second row");
    for (QWidget* control : controls) {
        QVERIFY(control->isVisible());
        QVERIFY2(rectInPanel(control, &panel).right() <= rectInPanel(bottomBar, &panel).right(),
                 qPrintable(QStringLiteral("%1 is pushed outside the bottom bar").arg(control->objectName())));
    }
    for (QWidget* child : bottomBar->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (child->isVisible())
            QVERIFY(rectInPanel(child, &panel).right() <= rectInPanel(bottomBar, &panel).right());
    }
    // 第一行：重新运行 / 更多；第二行：启用 / 断点 / 备注，顺序保持。
    const QRect rerunRect = rectInPanel(rerunButton, &panel);
    const QRect moreRect = rectInPanel(moreButton, &panel);
    const QRect enabledRect = rectInPanel(enabledCheck, &panel);
    const QRect breakpointRect = rectInPanel(breakpointButton, &panel);
    const QRect noteRect = rectInPanel(noteButton, &panel);
    QVERIFY(qAbs(moreRect.center().y() - rerunRect.center().y()) <= 2);
    QVERIFY(moreRect.right() <= rerunRect.left() || moreRect.left() >= rerunRect.right());
    QVERIFY(enabledRect.top() >= rerunRect.bottom());
    // 第二行的三个控件高度不同（复选框 26 / 图标按钮 30），同行以中心线为准。
    QVERIFY(qAbs(enabledRect.center().y() - breakpointRect.center().y()) <= 2);
    QVERIFY(qAbs(breakpointRect.center().y() - noteRect.center().y()) <= 2);
    QVERIFY(enabledRect.right() < breakpointRect.left());
    QVERIFY(breakpointRect.right() < noteRect.left());

    // 字号恢复后回到单行：五个控件重新同行且垂直居中。
    rerunButton->setFont(QFont());
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    QVERIFY2(stateRow->isHidden(), "The bar must fold back into a single row once the controls fit again");
    for (QWidget* control : controls) {
        QVERIFY(control->isVisible());
        const QRect rect = rectInPanel(control, &panel);
        QVERIFY2(
            qAbs(rect.center().y() - rectInPanel(rerunButton, &panel).center().y()) <= 2,
            qPrintable(QStringLiteral("%1 is not vertically centred after folding back").arg(control->objectName())));
    }
}

void TestModuleInspectorPanel::testNoteEditorOpensOnDemandAndCommits() {
    ModuleInspectorPanel panel;
    InspectorTestModule module;
    panel.setModule(&module, QStringLiteral("note_1"), PluginInfo{});
    panel.show();

    QWidget* noteRow = panel.findChild<QWidget*>("InspectorNoteRow");
    auto* noteButton = panel.findChild<QToolButton*>("InspectorNoteBtn");
    auto* noteEdit = panel.findChild<QLineEdit*>("InspectorNoteEdit");
    QVERIFY(noteRow && noteButton && noteEdit);
    QSignalSpy noteSpy(&panel, &ModuleInspectorPanel::noteChanged);
    QVERIFY2(noteRow->isHidden(), "The note editor must not occupy a row until the user asks for it");

    QTest::mouseClick(noteButton, Qt::LeftButton);
    QVERIFY(!noteRow->isHidden());
    noteEdit->setText(QStringLiteral("check fixture"));
    QVERIFY(QMetaObject::invokeMethod(noteEdit, "editingFinished", Qt::DirectConnection));
    QCOMPARE(noteSpy.count(), 1);
    QCOMPARE(noteSpy.first().at(1).toString(), QStringLiteral("check fixture"));
    QVERIFY2(noteRow->isHidden(), "Committing the note must fold the editor back into the single row");
    QVERIFY(noteButton->toolTip().contains(QStringLiteral("check fixture")));

    // Esc：放弃本次输入并收起，不发信号。
    QTest::mouseClick(noteButton, Qt::LeftButton);
    QVERIFY(!noteRow->isHidden());
    noteEdit->setText(QStringLiteral("abandoned"));
    QTest::keyClick(noteEdit, Qt::Key_Escape);
    QVERIFY(noteRow->isHidden());
    QCOMPARE(noteSpy.count(), 1);
    QCOMPARE(noteEdit->text(), QStringLiteral("check fixture"));

    // 再点一次「备注」收起，而不是提交后又被弹开。
    QTest::mouseClick(noteButton, Qt::LeftButton);
    QVERIFY(!noteRow->isHidden());
    noteEdit->setText(QStringLiteral("draft"));
    QTest::mouseClick(noteButton, Qt::LeftButton);
    QVERIFY(noteRow->isHidden());
    QCOMPARE(noteSpy.count(), 1);
}

void TestModuleInspectorPanel::testRejectedNoteKeepsDraft() {
    ModuleInspectorPanel panel;
    InspectorTestModule module;
    panel.setModule(&module, QStringLiteral("note_rejected"), PluginInfo{});
    auto* noteRow = panel.findChild<QWidget*>("InspectorNoteRow");
    auto* noteButton = panel.findChild<QToolButton*>("InspectorNoteBtn");
    auto* noteEdit = panel.findChild<QLineEdit*>("InspectorNoteEdit");
    QVERIFY(noteRow && noteButton && noteEdit);

    QSignalSpy noteSpy(&panel, &ModuleInspectorPanel::noteChanged);
    // 主窗口在运行/维护期间拒绝备注修改，并在信号处理里把检查器回同步到项目里的旧备注。
    // 回同步不许清掉用户刚输入的草稿（靠「编辑框仍处于已修改状态」保护）。
    int resyncs = 0;
    connect(&panel, &ModuleInspectorPanel::noteChanged, &panel, [&](const QString&, const QString&) {
        ++resyncs;
        panel.setNoteState(QString());
    });

    QTest::mouseClick(noteButton, Qt::LeftButton);
    QVERIFY(!noteRow->isHidden());
    noteEdit->setText(QStringLiteral("rejected note"));
    noteEdit->setModified(true);
    QTest::keyClick(noteEdit, Qt::Key_Return);
    QCOMPARE(noteSpy.count(), 1);
    QCOMPARE(resyncs, 1);
    QVERIFY2(noteEdit->text() == QStringLiteral("rejected note"),
             "a rejected note must not be wiped out by the rejection's state re-sync");

    // 草稿仍在：重新打开编辑器时原样可见，用户不必重输。
    QTest::mouseClick(noteButton, Qt::LeftButton);
    QVERIFY(!noteRow->isHidden());
    QCOMPARE(noteEdit->text(), QStringLiteral("rejected note"));

    // 被拒绝的修改不算「已提交」：原样重试必须再发一次信号，否则备注永远提交不上去。
    QTest::keyClick(noteEdit, Qt::Key_Return);
    QCOMPARE(noteSpy.count(), 2);
    QCOMPARE(resyncs, 2);
    QCOMPARE(noteEdit->text(), QStringLiteral("rejected note"));
}

void TestModuleInspectorPanel::testLongResultValuesStayVisibleAtMinimumWidth() {
    ModuleInspectorPanel panel;
    panel.setStyleSheet(ThemeManager::styleSheet(false));
    panel.setLayoutMode(ModuleInspectorPanel::LayoutMode::Floating);
    InspectorTestModule module(QStringLiteral("com.deeplux.plugin.grabimage"));
    PluginInfo info;
    info.id = module.moduleId();
    panel.setModule(&module, QStringLiteral("grab_long"), info);

    ImageData output(QImage(2592, 2048, QImage::Format_RGB888));
    PointCloudData cloud;
    cloud.points = {Eigen::Vector3d(-1.234567, 2.345678, 0.456789), Eigen::Vector3d(3.456789, -4.56789, 5.6789)};
    MeasurementData::setPointCloud(output, cloud);
    // 没有任何空格与可断开字符的长路径：曾经的根因是它把整块结果内容撑宽。
    const QString longPath = QStringLiteral("/home/charles/Data/20251202/CAM01_") + QString(60, QLatin1Char('x')) +
                             QStringLiteral("20251202_180520.tiff");
    output.setData(QStringLiteral("source_file_name"), QStringLiteral("20251202_180520"));
    output.setData(QStringLiteral("source_path"), longPath);
    panel.setOutput(output, true, 53);

    if (auto* tabs = panel.findChild<QTabWidget*>(QStringLiteral("InspectorTabs")))
        tabs->setCurrentIndex(1);
    // 最小宽度。高度取停靠检查器的常见高度：这里要校验的是「没有任何值被挤出可视区」，
    // 不能让窗口高度小到内容本就需要滚动，否则纵向断言失去意义。
    panel.resize(ThemeManager::layoutMetrics().inspectorMinWidth, 720);
    panel.show();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    auto* scroll = panel.findChild<QScrollArea*>(QStringLiteral("InspectorResultsScroll"));
    QWidget* content = panel.findChild<QWidget*>(QStringLiteral("InspectorResultsContent"));
    QVERIFY(scroll && content);
    // 结果内容不能被任何一个值撑得比滚动视口更宽（横向滚动条已关闭，撑宽即不可见）。
    QVERIFY2(content->width() <= scroll->viewport()->width(), "A long value must not widen the results content");

    const QStringList expected{QStringLiteral("图像尺寸"),       QStringLiteral("通道数"),
                               QStringLiteral("3D 点数"),        QStringLiteral("3D AABB 最小值"),
                               QStringLiteral("3D AABB 最大值"), QStringLiteral("source_file_name"),
                               QStringLiteral("source_path")};
    for (const QString& labelText : expected) {
        QLabel* label = inspectorFieldLabel(panel, labelText);
        QVERIFY2(label != nullptr, qPrintable(QStringLiteral("missing result field: ") + labelText));
        const QRect mapped = rectInResultsViewport(label, scroll);
        QVERIFY2(mapped.left() >= 0 && mapped.right() < scroll->viewport()->width(),
                 qPrintable(QStringLiteral("value of '%1' falls outside the visible area: %2x%3 at x=%4")
                                .arg(labelText)
                                .arg(mapped.width())
                                .arg(mapped.height())
                                .arg(mapped.left())));
        QVERIFY2(mapped.top() >= 0 && mapped.bottom() < scroll->viewport()->height(),
                 qPrintable(QStringLiteral("value of '%1' is scrolled or clipped vertically: %2")
                                .arg(labelText)
                                .arg(mapped.top())));
        QVERIFY(label->height() >= label->fontMetrics().height());
    }
    QCOMPARE(inspectorFieldValue(panel, QStringLiteral("source_path")), longPath);
    QCOMPARE(inspectorFieldValue(panel, QStringLiteral("图像尺寸")), QStringLiteral("2592 × 2048"));
}

void TestModuleInspectorPanel::testWrappedValuePaintsEveryLine() {
    ModuleInspectorPanel panel;
    panel.setStyleSheet(ThemeManager::styleSheet(false));
    panel.setLayoutMode(ModuleInspectorPanel::LayoutMode::Floating);
    InspectorTestModule module(QStringLiteral("com.deeplux.plugin.grabimage"));
    PluginInfo info;
    info.id = module.moduleId();
    panel.setModule(&module, QStringLiteral("wrap_paint"), info);

    ImageData output(QImage(16, 16, QImage::Format_RGB32));
    // 没有任何可断开位置的长串：必然折成多行。
    output.setData(QStringLiteral("source_path"), QString(120, QLatin1Char('W')));
    panel.setOutput(output, true, 1);
    if (auto* tabs = panel.findChild<QTabWidget*>(QStringLiteral("InspectorTabs")))
        tabs->setCurrentIndex(1);
    panel.resize(ThemeManager::layoutMetrics().inspectorMinWidth, 500);
    panel.show();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    QLabel* label = inspectorFieldLabel(panel, QStringLiteral("source_path"));
    QVERIFY(label);
    const int lineHeight = label->fontMetrics().height();
    QVERIFY2(label->height() >= 2 * lineHeight,
             qPrintable(QStringLiteral("a value wider than the label must occupy at least two lines, height=%1")
                            .arg(label->height())));

    // 几何正确不等于画对了：逐行扫描实际像素，第一行与最后一行都必须有墨迹。
    // 回归背景：折行后的每一行都停在同一点上，两行字叠在一起、下半部分空白。
    const QImage image = label->grab().toImage();
    QCOMPARE(image.size(), label->size());
    const QColor background = image.pixelColor(0, 0);
    auto inkRows = [&image, background](int from, int to) {
        int rows = 0;
        for (int y = qMax(0, from); y < qMin(image.height(), to); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                const QColor color = image.pixelColor(x, y);
                if (qAbs(color.red() - background.red()) > 24 || qAbs(color.green() - background.green()) > 24 ||
                    qAbs(color.blue() - background.blue()) > 24) {
                    ++rows;
                    break;
                }
            }
        }
        return rows;
    };
    QVERIFY2(inkRows(0, label->height() / 3) > 0, "the first wrapped line must be painted");
    QVERIFY2(inkRows(label->height() * 2 / 3, label->height()) > 0,
             "the last wrapped line must be painted below the first one, not on top of it");
}

void TestModuleInspectorPanel::testLongModuleNameElidesWithoutSqueezingHeaderControls() {
    ModuleInspectorPanel panel;
    panel.setStyleSheet(ThemeManager::styleSheet(false));
    panel.setLayoutMode(ModuleInspectorPanel::LayoutMode::Floating);
    LongNameModule module;

    auto* nameLabel = panel.findChild<QLabel*>("InspectorModuleName");
    auto* statusLabel = panel.findChild<QLabel*>("InspectorStatus");
    auto* elapsedLabel = panel.findChild<QLabel*>("InspectorElapsed");
    auto* closeButton = panel.findChild<QToolButton*>("InspectorCloseBtn");
    auto* iconLabel = panel.findChild<QLabel*>("InspectorIcon");
    QVERIFY(nameLabel && statusLabel && elapsedLabel && closeButton && iconLabel);
    panel.setModule(&module, QStringLiteral("long_name"), PluginInfo{});
    panel.setOutput(ImageData(), false, 128);
    panel.resize(ThemeManager::layoutMetrics().inspectorMinWidth, 500);
    panel.show();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    // 最小宽度放不下「图标 + 控件 + 名称」：装饰性的图标让位给名称。
    QVERIFY2(iconLabel->isHidden(), "the plugin icon must give way to the module name at minimum width");
    QVERIFY2(nameLabel->width() >= nameLabel->fontMetrics().horizontalAdvance(QStringLiteral("超超超") + QChar(0x2026)),
             "at least three characters plus an ellipsis must fit at minimum width");

    // text() 保留完整名称，省略只发生在绘制阶段；工具提示同样是完整名称。
    QCOMPARE(nameLabel->text(), module.name());
    QCOMPARE(nameLabel->toolTip(), module.name());
    QVERIFY(nameLabel->width() > 0);
    const QString shown = nameLabel->fontMetrics().elidedText(module.name(), Qt::ElideRight, nameLabel->width());
    QVERIFY(shown.endsWith(QChar(0x2026)));
    QVERIFY2(nameLabel->fontMetrics().horizontalAdvance(shown) <= nameLabel->width(),
             "the elided title must fit inside the label");
    // 控件真正画出来的是这条省略串。
    const QString inkDiff = labelInkMismatch(nameLabel, shown);
    QVERIFY2(inkDiff.isEmpty(), qPrintable(QStringLiteral("title does not paint the elided text: %1").arg(inkDiff)));
    // 长名称不许把面板的最小宽度撑大：面板仍能收到标称最小宽度。
    QVERIFY2(panel.minimumSizeHint().width() <= ThemeManager::layoutMetrics().inspectorMinWidth,
             qPrintable(QStringLiteral("a long module name raises the panel minimum width to %1px")
                            .arg(panel.minimumSizeHint().width())));

    // 标题让位，右侧控件一个都不能被挤窄或挤出面板。
    for (QLabel* control : {statusLabel, elapsedLabel})
        QVERIFY2(control->width() >= control->sizeHint().width(),
                 qPrintable(QStringLiteral("%1 is squeezed by the long module name: %2px, needs %3px")
                                .arg(control->objectName())
                                .arg(control->width())
                                .arg(control->sizeHint().width())));
    const QRect statusRect = rectInPanel(statusLabel, &panel);
    const QRect nameRect = rectInPanel(nameLabel, &panel);
    QVERIFY(statusRect.left() >= nameRect.right());
    QVERIFY(rectInPanel(closeButton, &panel).right() <= panel.rect().right());

    // 放得下时图标照常显示。
    panel.resize(480, 500);
    QCoreApplication::processEvents();
    QVERIFY2(!iconLabel->isHidden(), "the plugin icon must come back when the header is wide enough");
    QVERIFY(rectInPanel(nameLabel, &panel).right() <= rectInPanel(statusLabel, &panel).left());
}

void TestModuleInspectorPanel::testShortModuleNameStaysReadableAtMinimumWidth() {
    ModuleInspectorPanel panel;
    panel.setStyleSheet(ThemeManager::styleSheet(false));
    panel.setLayoutMode(ModuleInspectorPanel::LayoutMode::Floating);
    ShortNameModule module;

    auto* nameLabel = panel.findChild<QLabel*>("InspectorModuleName");
    auto* statusLabel = panel.findChild<QLabel*>("InspectorStatus");
    auto* closeButton = panel.findChild<QToolButton*>("InspectorCloseBtn");
    QVERIFY(nameLabel && statusLabel && closeButton);
    panel.setModule(&module, QStringLiteral("grab_1"), PluginInfo{});
    panel.setOutput(ImageData(), false, 128);
    panel.resize(ThemeManager::layoutMetrics().inspectorMinWidth, 500);
    panel.show();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    // 最小宽度下右侧控件占用近 200px：装饰性的插件图标让位，四个字的名称要完整显示，
    // 不能为了保住右侧控件而退化成只剩一两个字符。
    const int fullWidth = nameLabel->fontMetrics().horizontalAdvance(module.name());
    QVERIFY2(nameLabel->width() >= fullWidth,
             qPrintable(QStringLiteral("module name gets %1px at minimum width, needs %2px")
                            .arg(nameLabel->width())
                            .arg(fullWidth)));
    const QString inkDiff = labelInkMismatch(nameLabel, module.name());
    QVERIFY2(inkDiff.isEmpty(), qPrintable(QStringLiteral("title is not painted in full: %1").arg(inkDiff)));
    QVERIFY(statusLabel->width() >= statusLabel->sizeHint().width());
    QVERIFY(rectInPanel(closeButton, &panel).right() <= panel.rect().right());
}

void TestModuleInspectorPanel::testSetModuleFollowedBySetOutputUpdatesStatusBadge() {
    ModuleInspectorPanel panel;
    InspectorTestModule moduleA;
    InspectorTestModule moduleB;
    PluginInfo info;

    auto* statusLabel = panel.findChild<QLabel*>(QStringLiteral("InspectorStatus"));
    auto* elapsedLabel = panel.findChild<QLabel*>(QStringLiteral("InspectorElapsed"));
    QVERIFY(statusLabel != nullptr && elapsedLabel != nullptr);

    ImageData outputA, outputB;
    QVERIFY(moduleA.process(ImageData(), outputA));
    QVERIFY(moduleB.process(ImageData(), outputB));

    panel.setModule(&moduleA, QStringLiteral("inst_a"), info);
    panel.setOutput(outputA, true, 12);
    QCOMPARE(statusLabel->text(), QStringLiteral("成功"));
    QCOMPARE(elapsedLabel->text(), QStringLiteral("12 ms"));

    panel.setModule(&moduleB, QStringLiteral("inst_b"), info);
    QCOMPARE(statusLabel->text(), QStringLiteral("就绪"));

    panel.setOutput(outputB, true, 87);
    QCOMPARE(statusLabel->text(), QStringLiteral("成功"));
    QCOMPARE(elapsedLabel->text(), QStringLiteral("87 ms"));
}

void TestModuleInspectorPanel::testInputSourceComboRealPopupClickDoesNotCrash() {
    ModuleInspectorPanel panel;
    InspectorTestModule module;
    PluginInfo info;
    panel.resize(320, 600);
    panel.show();
    panel.setModule(&module, QStringLiteral("crop_1"), info);

    auto makeBindings = [](const QString& selectedFrom, const QString& selectedPort) {
        ModuleInspectorPanel::InputPortBindingInfo b;
        b.portId = QStringLiteral("image");
        b.portLabel = QStringLiteral("输入图像");
        b.currentFromModuleId = selectedFrom;
        b.currentFromPortId = selectedPort;
        b.options = {
            {QStringLiteral("图像采集"), QStringLiteral("grab_1"), QStringLiteral("image")},
            {QStringLiteral("区域 1"), QStringLiteral("crop_0"), QStringLiteral("region:rect_0")},
        };
        return QList<ModuleInspectorPanel::InputPortBindingInfo>{b};
    };

    QObject::connect(&panel, &ModuleInspectorPanel::inputSourceChanged, &panel,
                     [&](const QString&, const QString&, const QString& fromMod, const QString& fromPort) {
                         panel.setInputPortBindings(makeBindings(fromMod, fromPort));
                     });

    panel.setInputPortBindings(makeBindings(QString(), QString()));
    auto* combo = panel.findChild<QComboBox*>(QStringLiteral("InspectorInputSourceCombo_image"));
    QVERIFY(combo != nullptr);
    combo->showPopup();
    QCoreApplication::processEvents();
    QAbstractItemView* view = combo->view();
    QVERIFY(view != nullptr && view->isVisible());
    const QModelIndex targetIdx = view->model()->index(1, 0);
    QVERIFY(targetIdx.isValid());
    const QPoint clickPos = view->visualRect(targetIdx).center();
    QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, clickPos);
    QCoreApplication::processEvents();

    auto* updatedCombo = panel.findChild<QComboBox*>(QStringLiteral("InspectorInputSourceCombo_image"));
    QVERIFY(updatedCombo != nullptr);
    QCOMPARE(updatedCombo->currentIndex(), 1);
}

QTEST_MAIN(TestModuleInspectorPanel)
#include "test_moduleinspectorpanel.moc"

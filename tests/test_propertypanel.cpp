#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGroupBox>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtTest/QtTest>
#include <core/base/ModuleBase.h>
#include <core/manager/PluginManager.h>
#include <ui/ThemeManager.h>
#include <ui/widgets/PropertyPanel.h>

using namespace DeepLux;

class PropertyPanelTestModule : public ModuleBase {
    Q_OBJECT

public:
    PropertyPanelTestModule() {
        m_moduleId = "property-test";
        m_name = "Property Test";
        m_category = "test";
        m_params = QJsonObject{
            {"textParam", "initial"},
            {"numberParam", 1.5},
            {"boolParam", false},
        };
        m_defaultParams = m_params;
    }

    void addLongParamName() {
        m_params[QStringLiteral("rcornerCurvatureThreshold")] = 2.0;
        m_defaultParams = m_params;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        Q_UNUSED(input)
        Q_UNUSED(output)
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class PropertyPanelChoiceModule : public ModuleBase {
    Q_OBJECT

public:
    PropertyPanelChoiceModule() {
        m_moduleId = "choice-test";
        m_name = "Choice Test";
        m_category = "test";
        m_params = QJsonObject{
            {"mode", "Auto"},
            {"mode_options", QJsonArray{"Auto", "Manual"}},
        };
        m_defaultParams = m_params;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        Q_UNUSED(input)
        Q_UNUSED(output)
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class PropertyPanelNumericChoiceModule : public ModuleBase {
    Q_OBJECT

public:
    PropertyPanelNumericChoiceModule() {
        m_moduleId = "numeric-choice-test";
        m_name = "Numeric Choice Test";
        m_category = "test";
        m_params = QJsonObject{{"scriptType", 0}};
        m_defaultParams = m_params;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        Q_UNUSED(input)
        Q_UNUSED(output)
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class PropertyPanelValidatedChoiceModule : public ModuleBase {
    Q_OBJECT

public:
    PropertyPanelValidatedChoiceModule() {
        m_moduleId = "validated-choice-test";
        m_name = "Validated Choice Test";
        m_category = "test";
        m_params = QJsonObject{{"level", 0}};
        m_defaultParams = m_params;
    }

    bool validateParams(const QJsonObject& params, QString& error) const override {
        // level=1 被模型拒绝，用于验证面板校验失败后的回滚
        if (params.value("level").toDouble() == 1.0) {
            error = QStringLiteral("level=1 不被允许");
            return false;
        }
        return ModuleBase::validateParams(params, error);
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        Q_UNUSED(input)
        Q_UNUSED(output)
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

class PropertyPanelMetadataModule : public ModuleBase {
    Q_OBJECT

public:
    PropertyPanelMetadataModule() {
        m_moduleId = "metadata-test";
        m_name = "Metadata Test";
        m_category = "test";
        m_params = QJsonObject{
            {"length", 5.0},
            {"threshold", 0.5},
        };
        m_defaultParams = m_params;
    }

    void setMetadata(const PluginInfo& info) {
        m_info = info;
    }

    PluginInfo pluginInfo() const {
        return m_info;
    }

    bool validateParams(const QJsonObject& params, QString& error) const override {
        // length must be positive
        if (params.value("length").toDouble() <= 0) {
            error = QStringLiteral("length must be positive");
            return false;
        }
        return ModuleBase::validateParams(params, error);
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        Q_UNUSED(input)
        Q_UNUSED(output)
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    PluginInfo m_info;
};

class PropertyPanelMatrixModule : public ModuleBase {
    Q_OBJECT

public:
    PropertyPanelMatrixModule() {
        m_moduleId = QStringLiteral("matrix-test");
        m_name = QStringLiteral("Matrix Test");
        m_category = QStringLiteral("test");
        m_params = QJsonObject{{QStringLiteral("rectangles"), QJsonArray{QJsonArray{10.0, 20.0, 5.0, 6.0, 0.0}}}};
        m_defaultParams = m_params;
    }

    bool validateParams(const QJsonObject& params, QString& error) const override {
        if (params.value(QStringLiteral("rectangles")).toArray().size() > 2) {
            error = QStringLiteral("最多两行");
            return false;
        }
        return ModuleBase::validateParams(params, error);
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        Q_UNUSED(input)
        Q_UNUSED(output)
        return true;
    }
    QWidget* createConfigWidget() override {
        return nullptr;
    }
};

// Helper: trigger editingFinished on a widget that supports it
static void triggerEditingFinished(QWidget* widget) {
    if (auto* edit = qobject_cast<QLineEdit*>(widget)) {
        QMetaObject::invokeMethod(edit, "editingFinished", Qt::DirectConnection);
    } else if (auto* spin = qobject_cast<QDoubleSpinBox*>(widget)) {
        QMetaObject::invokeMethod(spin, "editingFinished", Qt::DirectConnection);
    }
}

class TestPropertyPanel : public QObject {
    Q_OBJECT

private slots:
    void testEditingTextParamUpdatesModuleAndEmitsSignal();
    void testEditingNumberParamUpdatesModuleAndEmitsSignal();
    void testEditingBoolParamUpdatesModuleAndEmitsSignal();
    void testStringParamWithOptionsUsesChoiceWidget();
    void testNumericParamWithOptionsUsesChoiceWidget();
    void testNumericChoiceValidationFailureRollsBackWidget();
    void testInstanceIdOverridesModuleIdInParamSignals();
    void testSettingModuleTwiceReplacesPreviousParamGroups();
    void testMetadataLabelDisplayed();
    void testLongFallbackLabelWrapsAboveField();
    void testRangeAndUnitAppliedToSpinBox();
    void testValidationFailureKeepsOldValue();
    void testEditingFinishedCommitsOnce();
    void testNumberMatrixEditsAndViewportPickSignal();
    void testLongLabelAndOptionsUseFullWidthRow();
    void testCompactInspectorInputsUnderMainWindowTheme();
    void testNumberMatrixFirstShowNoVerticalOverlapAndFullLastRow();
};

void TestPropertyPanel::testEditingTextParamUpdatesModuleAndEmitsSignal() {
    PropertyPanel panel;
    PropertyPanelTestModule module;
    QSignalSpy spy(&panel, &PropertyPanel::paramsChanged);

    panel.setModule(&module);
    QLineEdit* edit = panel.findChild<QLineEdit*>();
    QVERIFY(edit != nullptr);

    edit->setText("changed");
    triggerEditingFinished(edit);

    // PropertyPanel only emits signal, does not modify module directly
    QVERIFY(spy.count() >= 1);
    const QList<QVariant> lastSignal = spy.takeLast();
    QCOMPARE(lastSignal.at(0).toString(), QString("property-test"));
    QCOMPARE(lastSignal.at(1).toString(), QString("textParam"));
    QCOMPARE(lastSignal.at(2).toString(), QString("changed"));
}

void TestPropertyPanel::testEditingNumberParamUpdatesModuleAndEmitsSignal() {
    PropertyPanel panel;
    PropertyPanelTestModule module;
    QSignalSpy spy(&panel, &PropertyPanel::paramsChanged);

    panel.setModule(&module);
    QDoubleSpinBox* spin = panel.findChild<QDoubleSpinBox*>();
    QVERIFY(spin != nullptr);

    spin->setValue(42.25);
    triggerEditingFinished(spin);

    // PropertyPanel only emits signal, does not modify module directly
    QVERIFY(spy.count() >= 1);
    const QList<QVariant> lastSignal = spy.takeLast();
    QCOMPARE(lastSignal.at(0).toString(), QString("property-test"));
    QCOMPARE(lastSignal.at(1).toString(), QString("numberParam"));
    QCOMPARE(lastSignal.at(2).toDouble(), 42.25);
}

void TestPropertyPanel::testEditingBoolParamUpdatesModuleAndEmitsSignal() {
    PropertyPanel panel;
    PropertyPanelTestModule module;
    QSignalSpy spy(&panel, &PropertyPanel::paramsChanged);

    panel.setModule(&module);
    QCheckBox* check = panel.findChild<QCheckBox*>();
    QVERIFY(check != nullptr);

    check->setChecked(true);

    // PropertyPanel only emits signal, does not modify module directly
    QVERIFY(spy.count() >= 1);
    const QList<QVariant> lastSignal = spy.takeLast();
    QCOMPARE(lastSignal.at(0).toString(), QString("property-test"));
    QCOMPARE(lastSignal.at(1).toString(), QString("boolParam"));
    QCOMPARE(lastSignal.at(2).toBool(), true);
}

void TestPropertyPanel::testStringParamWithOptionsUsesChoiceWidget() {
    PropertyPanel panel;
    PropertyPanelChoiceModule module;
    QSignalSpy spy(&panel, &PropertyPanel::paramsChanged);

    panel.setModule(&module);

    QList<QComboBox*> combos = panel.findChildren<QComboBox*>();
    QCOMPARE(combos.size(), 1);
    QComboBox* combo = combos.first();
    QCOMPARE(combo->count(), 2);
    QCOMPARE(combo->itemData(0).toString(), QString("Auto"));
    QCOMPARE(combo->itemData(1).toString(), QString("Manual"));
    QCOMPARE(combo->currentData().toString(), QString("Auto"));

    QVERIFY(panel.findChildren<QLineEdit*>().isEmpty());

    combo->setCurrentIndex(1);

    // PropertyPanel only emits signal, does not modify module directly
    QVERIFY(spy.count() >= 1);
    const QList<QVariant> lastSignal = spy.takeLast();
    QCOMPARE(lastSignal.at(0).toString(), QString("choice-test"));
    QCOMPARE(lastSignal.at(1).toString(), QString("mode"));
    QCOMPARE(lastSignal.at(2).toString(), QString("Manual"));
}

void TestPropertyPanel::testNumericParamWithOptionsUsesChoiceWidget() {
    // 数值枚举（如 ImageScript scriptType 0–3）带 _options 时应渲染为组合框
    // 显示操作名称，而不是数字输入框；提交时保留数值类型。
    PropertyPanel panel;
    PropertyPanelNumericChoiceModule module;
    QSignalSpy spy(&panel, &PropertyPanel::paramsChanged);

    PluginInfo info;
    QJsonObject typeMeta;
    typeMeta["label"] = QStringLiteral("内置图像操作");
    typeMeta["order"] = 1;
    typeMeta["_options"] = QJsonArray{
        QJsonObject{{"label", QStringLiteral("图像反转")}, {"value", 0}},
        QJsonObject{{"label", QStringLiteral("转灰度")}, {"value", 1}},
    };
    QJsonObject paramsMeta;
    paramsMeta["scriptType"] = typeMeta;
    QJsonObject uiObj;
    uiObj["parameters"] = paramsMeta;
    info.ui = uiObj;

    panel.setPluginInfo(info);
    panel.setModule(&module);

    QList<QComboBox*> combos = panel.findChildren<QComboBox*>();
    QCOMPARE(combos.size(), 1);
    QVERIFY2(panel.findChildren<QDoubleSpinBox*>().isEmpty(), "numeric enum must not render as spin box");
    QComboBox* combo = combos.first();
    QCOMPARE(combo->count(), 2);
    QCOMPARE(combo->itemText(0), QStringLiteral("图像反转"));
    QCOMPARE(combo->itemText(1), QStringLiteral("转灰度"));
    QCOMPARE(combo->currentData().toInt(), 0);

    combo->setCurrentIndex(1);

    QVERIFY(spy.count() >= 1);
    const QList<QVariant> lastSignal = spy.takeLast();
    QCOMPARE(lastSignal.at(0).toString(), QString("numeric-choice-test"));
    QCOMPARE(lastSignal.at(1).toString(), QString("scriptType"));
    QCOMPARE(lastSignal.at(2).type(), QVariant::Double); // 提交为数值而非字符串
    QCOMPARE(lastSignal.at(2).toDouble(), 1.0);
}

void TestPropertyPanel::testNumericChoiceValidationFailureRollsBackWidget() {
    // 数值枚举校验失败：不发提交信号，控件必须按原始数值恢复到旧选项，
    // 不能停留在被拒绝的选择上。
    PropertyPanel panel;
    PropertyPanelValidatedChoiceModule module;
    QSignalSpy spy(&panel, &PropertyPanel::paramsChanged);

    PluginInfo info;
    QJsonObject levelMeta;
    levelMeta["label"] = QStringLiteral("级别");
    levelMeta["_options"] = QJsonArray{
        QJsonObject{{"label", QStringLiteral("级别 0")}, {"value", 0}},
        QJsonObject{{"label", QStringLiteral("级别 1")}, {"value", 1}},
    };
    QJsonObject paramsMeta;
    paramsMeta["level"] = levelMeta;
    QJsonObject uiObj;
    uiObj["parameters"] = paramsMeta;
    info.ui = uiObj;

    panel.setPluginInfo(info);
    panel.setModule(&module);

    QComboBox* combo = panel.findChild<QComboBox*>();
    QVERIFY(combo != nullptr);
    QCOMPARE(combo->currentData().toInt(), 0);

    combo->setCurrentIndex(1); // level=1 将被模型校验拒绝

    QCOMPARE(spy.count(), 0);           // 校验失败不得发出提交信号
    QCOMPARE(combo->currentIndex(), 0); // 回滚到旧选项
    QCOMPARE(combo->currentData().toInt(), 0);
    QCOMPARE(combo->toolTip(), QStringLiteral("level=1 不被允许")); // 错误标记
}

void TestPropertyPanel::testInstanceIdOverridesModuleIdInParamSignals() {
    PropertyPanel panel;
    PropertyPanelTestModule module;
    QSignalSpy spy(&panel, &PropertyPanel::paramsChanged);

    panel.setModule(&module, "module-instance-1");
    QLineEdit* edit = panel.findChild<QLineEdit*>();
    QVERIFY(edit != nullptr);

    edit->setText("instance scoped");
    triggerEditingFinished(edit);

    QVERIFY(spy.count() >= 1);
    const QList<QVariant> lastSignal = spy.takeLast();
    QCOMPARE(lastSignal.at(0).toString(), QString("module-instance-1"));
    QCOMPARE(lastSignal.at(1).toString(), QString("textParam"));
}

void TestPropertyPanel::testSettingModuleTwiceReplacesPreviousParamGroups() {
    PropertyPanel panel;
    PropertyPanelTestModule module;

    panel.setModule(&module);
    QCOMPARE(panel.findChildren<QGroupBox*>().size(), 1);
    QCOMPARE(panel.findChildren<QWidget*>(QStringLiteral("ModuleInfoContainer")).size(), 1);

    panel.setModule(&module);
    QCOMPARE(panel.findChildren<QGroupBox*>().size(), 1);
    QCOMPARE(panel.findChildren<QWidget*>(QStringLiteral("ModuleInfoContainer")).size(), 1);

    panel.clear();
    QCOMPARE(panel.findChildren<QGroupBox*>().size(), 0);
    QCOMPARE(panel.findChildren<QWidget*>(QStringLiteral("ModuleInfoContainer")).size(), 0);
    QVERIFY(panel.currentModuleId().isEmpty());
}

void TestPropertyPanel::testMetadataLabelDisplayed() {
    PropertyPanel panel;
    PropertyPanelMetadataModule module;

    // Build PluginInfo with ui.parameters metadata
    PluginInfo info;
    QJsonObject paramsMeta;
    QJsonObject lengthMeta;
    lengthMeta["label"] = QStringLiteral("长度");
    lengthMeta["unit"] = QStringLiteral("mm");
    lengthMeta["order"] = 1;
    QJsonObject thresholdMeta;
    thresholdMeta["label"] = QStringLiteral("阈值");
    thresholdMeta["order"] = 2;
    paramsMeta["length"] = lengthMeta;
    paramsMeta["threshold"] = thresholdMeta;
    QJsonObject uiObj;
    uiObj["parameters"] = paramsMeta;
    info.ui = uiObj;

    panel.setPluginInfo(info);
    panel.setModule(&module);

    // Find labels that contain "长度" and "阈值"
    QList<QLabel*> labels = panel.findChildren<QLabel*>();
    bool foundLength = false;
    bool foundThreshold = false;
    for (QLabel* label : labels) {
        if (label->text().contains(QStringLiteral("长度"))) {
            foundLength = true;
        }
        if (label->text().contains(QStringLiteral("阈值"))) {
            foundThreshold = true;
        }
    }
    QVERIFY2(foundLength, "Metadata label '长度' should be displayed");
    QVERIFY2(foundThreshold, "Metadata label '阈值' should be displayed");
}

void TestPropertyPanel::testLongFallbackLabelWrapsAboveField() {
    PropertyPanel panel;
    PropertyPanelTestModule module;
    module.addLongParamName();
    panel.setModule(&module);

    QLabel* longLabel = nullptr;
    for (QLabel* label : panel.findChildren<QLabel*>()) {
        if (label->toolTip() == QStringLiteral("rcornerCurvatureThreshold")) {
            longLabel = label;
            break;
        }
    }

    QVERIFY(longLabel != nullptr);
    // 窄检查器里长说明不再被省略号截断：整行显示 + 自动换行 + 完整文本。
    QVERIFY(longLabel->wordWrap());
    QCOMPARE(longLabel->text(), longLabel->toolTip());
    QVERIFY(longLabel->width() > 104);
}

void TestPropertyPanel::testRangeAndUnitAppliedToSpinBox() {
    PropertyPanel panel;
    PropertyPanelMetadataModule module;

    PluginInfo info;
    QJsonObject paramsMeta;
    QJsonObject lengthMeta;
    lengthMeta["label"] = QStringLiteral("长度");
    lengthMeta["unit"] = QStringLiteral("mm");
    lengthMeta["min"] = 0.0;
    lengthMeta["max"] = 100.0;
    lengthMeta["step"] = 1.0;
    paramsMeta["length"] = lengthMeta;
    QJsonObject uiObj;
    uiObj["parameters"] = paramsMeta;
    info.ui = uiObj;

    panel.setPluginInfo(info);
    panel.setModule(&module);

    QDoubleSpinBox* spin = panel.findChild<QDoubleSpinBox*>();
    QVERIFY(spin != nullptr);
    QCOMPARE(spin->minimum(), 0.0);
    QCOMPARE(spin->maximum(), 100.0);
    QCOMPARE(spin->singleStep(), 1.0);
    // 数字输入隐藏上下步进键（键盘 ↑/↓ 与滚轮仍可步进，范围钳制不变）。
    QVERIFY2(spin->buttonSymbols() == QAbstractSpinBox::NoButtons,
             "numeric input must hide spin buttons (keyboard/wheel stepping still works)");

    // Verify the unit is shown in the label
    QList<QLabel*> labels = panel.findChildren<QLabel*>();
    bool foundUnit = false;
    for (QLabel* label : labels) {
        if (label->text().contains(QStringLiteral("mm"))) {
            foundUnit = true;
            break;
        }
    }
    QVERIFY2(foundUnit, "Unit 'mm' should be displayed in the label");
}

void TestPropertyPanel::testValidationFailureKeepsOldValue() {
    PropertyPanel panel;
    PropertyPanelMetadataModule module;
    QSignalSpy spy(&panel, &PropertyPanel::paramsChanged);

    panel.setModule(&module);
    QDoubleSpinBox* spin = panel.findChild<QDoubleSpinBox*>();
    QVERIFY(spin != nullptr);

    // Current value should be 5.0 (length)
    QCOMPARE(spin->value(), 5.0);

    // Set to -1 (invalid: must be positive)
    spin->setValue(-1.0);
    triggerEditingFinished(spin);

    // Validation should fail, old value restored
    QCOMPARE(spin->value(), 5.0);
    // No signal should have been emitted since validation failed
    QCOMPARE(spy.count(), 0);
}

void TestPropertyPanel::testEditingFinishedCommitsOnce() {
    PropertyPanel panel;
    PropertyPanelTestModule module;
    QSignalSpy spy(&panel, &PropertyPanel::paramsChanged);

    panel.setModule(&module);
    QLineEdit* edit = panel.findChild<QLineEdit*>();
    QVERIFY(edit != nullptr);

    edit->setText(QStringLiteral("new_value"));
    triggerEditingFinished(edit);

    // Should emit exactly one signal (PropertyPanel does not modify module directly)
    QCOMPARE(spy.count(), 1);
    const QList<QVariant> lastSignal = spy.takeLast();
    QCOMPARE(lastSignal.at(1).toString(), QString("textParam"));
    QCOMPARE(lastSignal.at(2).toString(), QString("new_value"));
}

void TestPropertyPanel::testNumberMatrixEditsAndViewportPickSignal() {
    PropertyPanel panel;
    PropertyPanelMatrixModule module;
    QSignalSpy spy(&panel, &PropertyPanel::paramsChanged);
    QSignalSpy pickSpy(&panel, &PropertyPanel::viewportInputRequested);

    PluginInfo info;
    QJsonObject rectMeta;
    rectMeta[QStringLiteral("label")] = QStringLiteral("矩形数组");
    rectMeta[QStringLiteral("editor")] = QStringLiteral("numberMatrix");
    rectMeta[QStringLiteral("minItems")] = 1;
    rectMeta[QStringLiteral("maxItems")] = 3;
    rectMeta[QStringLiteral("columns")] = QJsonArray{
        QJsonObject{{QStringLiteral("label"), QStringLiteral("cx")},
                    {QStringLiteral("line"), 1},
                    {QStringLiteral("min"), -1000},
                    {QStringLiteral("max"), 1000}},
        QJsonObject{{QStringLiteral("label"), QStringLiteral("cy")},
                    {QStringLiteral("line"), 1},
                    {QStringLiteral("min"), -1000},
                    {QStringLiteral("max"), 1000}},
        QJsonObject{{QStringLiteral("label"), QStringLiteral("l1")}, {QStringLiteral("line"), 2}},
        QJsonObject{{QStringLiteral("label"), QStringLiteral("l2")}, {QStringLiteral("line"), 2}},
        QJsonObject{{QStringLiteral("label"), QStringLiteral("deg")}, {QStringLiteral("line"), 2}},
    };
    rectMeta[QStringLiteral("viewportPick")] =
        QJsonObject{{QStringLiteral("label"), QStringLiteral("在主视窗中框选添加矩形")},
                    {QStringLiteral("hint"), QStringLiteral("拖拽添加矩形")}};
    QJsonObject uiObj;
    uiObj[QStringLiteral("parameters")] = QJsonObject{{QStringLiteral("rectangles"), rectMeta}};
    info.ui = uiObj;

    panel.setPluginInfo(info);
    panel.setModule(&module, QStringLiteral("crop-instance-1"));

    auto* cell = panel.findChild<QDoubleSpinBox*>(QStringLiteral("NumberMatrixCell_0_0"));
    QVERIFY(cell != nullptr);
    QCOMPARE(cell->value(), 10.0);
    cell->setValue(33.0);
    triggerEditingFinished(cell);
    QVERIFY(spy.count() >= 1);
    const QList<QVariant> committed = spy.takeLast();
    QCOMPARE(committed.at(0).toString(), QStringLiteral("crop-instance-1"));
    QCOMPARE(committed.at(1).toString(), QStringLiteral("rectangles"));
    const QVariantList rows = committed.at(2).toList();
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().toList().size(), 5);
    QCOMPARE(rows.first().toList().first().toDouble(), 33.0);

    // 添加一行走同一提交入口。PropertyPanel 只发信号不改模型，因此把两行写回模块后
    // 再刷新面板；此时第三次添加会被 validateParams 拒绝，编辑器整表恢复。
    auto* addButton = panel.findChild<QPushButton*>(QStringLiteral("NumberMatrixAddButton"));
    QVERIFY(addButton != nullptr);
    addButton->click();
    QCOMPARE(spy.count(), 1);
    module.setParam(QStringLiteral("rectangles"),
                    QJsonArray{QJsonArray{33.0, 20.0, 5.0, 6.0, 0.0}, QJsonArray{33.0, 20.0, 5.0, 6.0, 0.0}});
    panel.setModule(&module, QStringLiteral("crop-instance-1"));
    addButton = panel.findChild<QPushButton*>(QStringLiteral("NumberMatrixAddButton"));
    QVERIFY(addButton != nullptr);
    addButton->click();
    QCOMPARE(spy.count(), 1); // 校验失败不发信号
    cell = panel.findChild<QDoubleSpinBox*>(QStringLiteral("NumberMatrixCell_0_0"));
    QVERIFY(cell != nullptr);
    QCOMPARE(cell->value(), 33.0);

    auto* pickButton = panel.findChild<QPushButton*>(QStringLiteral("ParamViewportPick_rectangles"));
    QVERIFY(pickButton != nullptr);
    QCOMPARE(pickButton->text(), QStringLiteral("在主视窗中框选添加矩形"));
    pickButton->click();
    QTRY_COMPARE_WITH_TIMEOUT(pickSpy.count(), 1, 1000);
    QCOMPARE(pickSpy.first().at(0).toString(), QStringLiteral("crop-instance-1"));
    QCOMPARE(pickSpy.first().at(1).toString(), QStringLiteral("rectangles"));
}

void TestPropertyPanel::testLongLabelAndOptionsUseFullWidthRow() {
    PropertyPanel panel;
    PropertyPanelChoiceModule module;
    panel.resize(280, 320);

    PluginInfo info;
    const QString longLabel = QStringLiteral("点云模式（自动按输入切换 2D/3D）");
    QJsonObject modeMeta;
    modeMeta[QStringLiteral("label")] = longLabel;
    modeMeta[QStringLiteral("options")] = QJsonArray{
        QJsonObject{{QStringLiteral("value"), QStringLiteral("Auto")},
                    {QStringLiteral("label"), QStringLiteral("AutomaticBilateralFilter")}},
        QJsonObject{{QStringLiteral("value"), QStringLiteral("Manual")},
                    {QStringLiteral("label"), QStringLiteral("ManualGaussianBlur")}},
    };
    QJsonObject uiObj;
    uiObj[QStringLiteral("parameters")] = QJsonObject{{QStringLiteral("mode"), modeMeta}};
    info.ui = uiObj;

    panel.setPluginInfo(info);
    panel.setModule(&module);
    panel.show();
    QCoreApplication::processEvents();

    QLabel* description = nullptr;
    for (QLabel* label : panel.findChildren<QLabel*>()) {
        if (label->text() == longLabel) {
            description = label;
            break;
        }
    }
    QVERIFY(description != nullptr);
    QVERIFY(description->wordWrap());
    QVERIFY(description->width() > 104);

    QComboBox* combo = panel.findChild<QComboBox*>();
    QVERIFY(combo != nullptr);
    QVERIFY2(combo->width() > 150,
             qPrintable(QStringLiteral("long-option combo needs full row width, got %1").arg(combo->width())));
}

void TestPropertyPanel::testCompactInspectorInputsUnderMainWindowTheme() {
    // 复现真实主窗口层级：MainWindow 全局 QSS 为常规输入框设置 min-height: 32px，
    // 检查器 PropertyPanel 必须覆写为紧凑高度，且不得让 QDoubleSpinBox 内嵌 QLineEdit 双重撑高。
    QWidget host;
    host.setStyleSheet(ThemeManager::styleSheet(false));
    auto* hostLayout = new QVBoxLayout(&host);
    hostLayout->setContentsMargins(0, 0, 0, 0);

    auto* panel = new PropertyPanel(&host);
    panel->applyTheme(false);
    hostLayout->addWidget(panel);

    PropertyPanelTestModule module;
    PluginInfo info;
    info.ui = QJsonObject{
        {QStringLiteral("parameters"),
         QJsonObject{
             {QStringLiteral("textParam"), QJsonObject{{QStringLiteral("label"), QStringLiteral("图像路径")},
                                                       {QStringLiteral("editor"), QStringLiteral("file")},
                                                       {QStringLiteral("order"), 1}}},
             {QStringLiteral("numberParam"),
              QJsonObject{{QStringLiteral("label"), QStringLiteral("曝光时间")}, {QStringLiteral("order"), 2}}},
             {QStringLiteral("boolParam"),
              QJsonObject{{QStringLiteral("label"), QStringLiteral("末尾循环")}, {QStringLiteral("order"), 3}}},
         }}};
    panel->setPluginInfo(info);
    panel->setModule(&module);

    host.resize(300, 420);
    host.show();
    QCoreApplication::processEvents();

    auto* lineEdit = panel->findChild<QLineEdit*>(QStringLiteral("ParamEditor_textParam"));
    auto* spinBox = panel->findChild<QDoubleSpinBox*>(QStringLiteral("ParamEditor_numberParam"));
    auto* checkBox = panel->findChild<QCheckBox*>(QStringLiteral("ParamEditor_boolParam"));
    QVERIFY(lineEdit != nullptr);
    QVERIFY(spinBox != nullptr);
    QVERIFY(checkBox != nullptr);

    QVERIFY2(lineEdit->height() >= 22 && lineEdit->height() <= 28,
             qPrintable(QStringLiteral("expected compact QLineEdit height 22..28, got %1").arg(lineEdit->height())));
    QVERIFY2(
        spinBox->height() >= 22 && spinBox->height() <= 28,
        qPrintable(QStringLiteral("expected compact QDoubleSpinBox height 22..28, got %1").arg(spinBox->height())));

    const int gap =
        spinBox->mapTo(&host, QPoint(0, 0)).y() - (lineEdit->mapTo(&host, QPoint(0, 0)).y() + lineEdit->height());
    QVERIFY2(gap >= 2 && gap <= 6,
             qPrintable(QStringLiteral("expected compact vertical gap 2..6px between rows, got %1").arg(gap)));

    PropertyPanelChoiceModule choiceModule;
    panel->setPluginInfo(PluginInfo{});
    panel->setModule(&choiceModule);
    QCoreApplication::processEvents();
    auto* combo = panel->findChild<QComboBox*>(QStringLiteral("ParamEditor_mode"));
    QVERIFY(combo != nullptr);
    QVERIFY2(combo->height() >= 22 && combo->height() <= 28,
             qPrintable(QStringLiteral("expected compact QComboBox height 22..28, got %1").arg(combo->height())));
}

void TestPropertyPanel::testNumberMatrixFirstShowNoVerticalOverlapAndFullLastRow() {
    class CropShapeModule : public ModuleBase {
    public:
        CropShapeModule() {
            m_moduleId = QStringLiteral("com.deeplux.plugin.cropimage");
            m_name = QStringLiteral("图像裁剪");
            m_category = QStringLiteral("image_processing");
            m_params = QJsonObject{
                {QStringLiteral("rectangles"), QJsonArray{QJsonArray{433.83, 200.18, 54.18, 30.20, 0.0},
                                                          QJsonArray{728.82, 198.25, 80.66, 104.51, 0.0}}},
                {QStringLiteral("mode"), QStringLiteral("auto")},
                {QStringLiteral("outputFirstAsImage"), true},
            };
            m_defaultParams = m_params;
        }

    protected:
        bool process(const ImageData&, ImageData&) override {
            return true;
        }
        QWidget* createConfigWidget() override {
            return nullptr;
        }
    };

    QWidget host;
    host.setStyleSheet(ThemeManager::styleSheet(false));
    auto* hostLayout = new QVBoxLayout(&host);
    hostLayout->setContentsMargins(0, 0, 0, 0);

    auto* tabs = new QTabWidget(&host);
    hostLayout->addWidget(tabs);

    auto* panel = new PropertyPanel(tabs);
    panel->applyTheme(false);
    tabs->addTab(panel, QStringLiteral("参数"));
    tabs->addTab(new QWidget(tabs), QStringLiteral("结果"));

    PropertyPanelTestModule smallModule;
    CropShapeModule cropModule;

    PluginInfo cropInfo;
    cropInfo.ui = QJsonObject{
        {QStringLiteral("parameters"),
         QJsonObject{
             {QStringLiteral("rectangles"),
              QJsonObject{
                  {QStringLiteral("order"), 10},
                  {QStringLiteral("label"),
                   QStringLiteral(
                       "矩形数组 [[cx,cy,l1,l2,deg],...]（当前输入图像局部像素中心；l1/l2 为像素半长；deg 为度）")},
                  {QStringLiteral("minItems"), 0},
                  {QStringLiteral("maxItems"), 64},
                  {QStringLiteral("editor"), QStringLiteral("numberMatrix")},
                  {QStringLiteral("columns"),
                   QJsonArray{
                       QJsonObject{{QStringLiteral("label"), QStringLiteral("X")}, {QStringLiteral("line"), 1}},
                       QJsonObject{{QStringLiteral("label"), QStringLiteral("Y")}, {QStringLiteral("line"), 1}},
                       QJsonObject{{QStringLiteral("label"), QStringLiteral("半长1")}, {QStringLiteral("line"), 2}},
                       QJsonObject{{QStringLiteral("label"), QStringLiteral("半长2")}, {QStringLiteral("line"), 2}},
                       QJsonObject{{QStringLiteral("label"), QStringLiteral("角度°")}, {QStringLiteral("line"), 2}},
                   }},
                  {QStringLiteral("viewportPick"),
                   QJsonObject{{QStringLiteral("label"), QStringLiteral("在主视窗框选添加矩形")}}},
              }},
             {QStringLiteral("mode"),
              QJsonObject{
                  {QStringLiteral("order"), 15},
                  {QStringLiteral("label"), QStringLiteral("点云模式")},
                  {QStringLiteral("_options"),
                   QJsonArray{
                       QJsonObject{{QStringLiteral("value"), QStringLiteral("auto")},
                                   {QStringLiteral("label"), QStringLiteral("自动（按输入切换）")}},
                       QJsonObject{{QStringLiteral("value"), QStringLiteral("2d")},
                                   {QStringLiteral("label"), QStringLiteral("2D（仅图像）")}},
                   }},
              }},
             {QStringLiteral("outputFirstAsImage"),
              QJsonObject{{QStringLiteral("order"), 20}, {QStringLiteral("label"), QStringLiteral("输出首裁剪图")}}},
         }}};

    host.resize(290, 420);
    host.show();
    panel->setPluginInfo(PluginInfo{});
    panel->setModule(&smallModule, QStringLiteral("small_1"));
    QCoreApplication::processEvents();

    auto assertCardsValid = [&](const char* phase) {
        const QList<QFrame*> cards = panel->findChildren<QFrame*>(QStringLiteral("NumberMatrixCard"));
        QCOMPARE(cards.size(), 2);
        for (int r = 0; r < cards.size(); ++r) {
            QFrame* card = cards.at(r);
            auto* c0 = card->findChild<QDoubleSpinBox*>(QStringLiteral("NumberMatrixCell_%1_0").arg(r));
            auto* c2 = card->findChild<QDoubleSpinBox*>(QStringLiteral("NumberMatrixCell_%1_2").arg(r));
            auto* c4 = card->findChild<QDoubleSpinBox*>(QStringLiteral("NumberMatrixCell_%1_4").arg(r));
            QVERIFY(c0 != nullptr && c2 != nullptr && c4 != nullptr);
            QVERIFY2(c2->y() >= c0->y() + c0->height(),
                     qPrintable(QStringLiteral("%1 row %2: row1 y=%3 overlaps row0 bottom=%4")
                                    .arg(QLatin1String(phase))
                                    .arg(r)
                                    .arg(c2->y())
                                    .arg(c0->y() + c0->height())));
            QVERIFY2(c4->y() >= c2->y() + c2->height(),
                     qPrintable(QStringLiteral("%1 row %2: row2 y=%3 overlaps row1 bottom=%4")
                                    .arg(QLatin1String(phase))
                                    .arg(r)
                                    .arg(c4->y())
                                    .arg(c2->y() + c2->height())));
            QVERIFY2(c4->y() + c4->height() <= card->height(),
                     qPrintable(QStringLiteral("%1 row %2: row2 bottom=%3 clipped by card height=%4")
                                    .arg(QLatin1String(phase))
                                    .arg(r)
                                    .arg(c4->y() + c4->height())
                                    .arg(card->height())));
            QVERIFY2(
                c4->width() > c0->width() + 20,
                qPrintable(QStringLiteral("%1 row %2: angle spin width=%3 did not span full width (x spin width=%4)")
                               .arg(QLatin1String(phase))
                               .arg(r)
                               .arg(c4->width())
                               .arg(c0->width())));
        }
        auto* scrollArea = panel->findChild<QScrollArea*>();
        QVERIFY(scrollArea != nullptr);
        QVERIFY2(
            scrollArea->verticalScrollBar()->isVisible(),
            qPrintable(
                QStringLiteral("%1: expected vertical scrollbar visible at 420px height").arg(QLatin1String(phase))));
    };

    // 1) Directly load CropImage on active Params tab
    panel->setPluginInfo(cropInfo);
    panel->setModule(&cropModule, QStringLiteral("crop_1"));
    QCoreApplication::processEvents();
    assertCardsValid("direct-show");

    // 2) Switch to Results tab, reload while hidden, then switch back to Params tab
    tabs->setCurrentIndex(1);
    QCoreApplication::processEvents();
    panel->setPluginInfo(PluginInfo{});
    panel->setModule(&smallModule, QStringLiteral("small_2"));
    QCoreApplication::processEvents();
    panel->setPluginInfo(cropInfo);
    panel->setModule(&cropModule, QStringLiteral("crop_2"));
    QCoreApplication::processEvents();
    tabs->setCurrentIndex(0);
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    assertCardsValid("tab-switch-first-show");
}

QTEST_MAIN(TestPropertyPanel)
#include "test_propertypanel.moc"

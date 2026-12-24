#include "PropertyPanel.h"

#include "core/common/ConfigWidgetHelper.h"
#include "core/device/CameraManager.h"
#include "core/interface/IModule.h"
#include "core/manager/PluginManager.h"

#include <QAction>
#include <QCoreApplication>
#include <QDebug>
#include <QEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QPair>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QShowEvent>
#include <QSizePolicy>
#include <QStyle>
#include <QTimer>
#include <QToolButton>

namespace DeepLux {

namespace {

bool isChoiceInfoKey(const QString& key) {
    return key.endsWith("_options");
}

// 内部字段过滤：以 _ 开头的字段不显示在参数面板
bool isInternalParamKey(const QString& key) {
    return key.startsWith('_');
}

QJsonObject choiceInfoFromValue(const QJsonValue& value) {
    if (value.isObject()) {
        return value.toObject();
    }

    QJsonObject info;
    if (value.isArray()) {
        info["options"] = value.toArray();
    }
    return info;
}

QString defaultLabelForKey(const QString& key) {
    // 简单的默认标签：用 key 本身
    return key;
}

// 数值矩阵编辑器：二维数值数组参数（如裁剪矩形 [[cx,cy,l1,l2,deg],...]）逐行逐项编辑。
// 编辑器不持有参数真值——rows 始终以调用方 setRows 传入的模型为准，任何改动都通过
// commitRequested 整表上报，由 PropertyPanel 走 validateParams 提交；被拒绝时调用方
// 重新 setRows 即恢复显示。提交成功后检查器会重建参数控件，这里不做本地确认。
class NumberMatrixEditor : public QWidget {
    Q_OBJECT

public:
    struct Column {
        QString label;
        double minimum = -999999.0;
        double maximum = 999999.0;
        double step = 1.0;
        int decimals = 2;
        int line = 1; // 同一行的列共用一行，行内按声明顺序从左到右排
    };

    NumberMatrixEditor(QList<Column> columns, int minimumRows, int maximumRows, QWidget* parent = nullptr)
        : QWidget(parent), m_columns(std::move(columns)), m_minimumRows(qMax(0, minimumRows)),
          m_maximumRows(qMax(qMax(1, m_minimumRows), maximumRows)) {
        // 让 PropertyPanel 的错误标记（红色边框样式表）能画出来
        setAttribute(Qt::WA_StyledBackground, true);
        // 禁止纵向压缩：滚动区未同步到内容高度前，不能把矩阵卡片压扁造成行重叠。
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(6);
        m_rowLayout = layout;

        m_addButton = new QPushButton(tr("+ 添加一行"), this);
        m_addButton->setObjectName(QStringLiteral("NumberMatrixAddButton"));
        connect(m_addButton, &QPushButton::clicked, this, &NumberMatrixEditor::onAddRow);
    }

    void setRows(const QJsonArray& rows) {
        m_modelRows = rows;
        rebuild();
    }

    QJsonArray rows() const {
        if (m_cells.isEmpty()) {
            return m_modelRows; // 行控件尚未建好时回落到模型值
        }
        QJsonArray result;
        for (const QList<QDoubleSpinBox*>& cells : m_cells) {
            QJsonArray row;
            for (QDoubleSpinBox* spin : cells) {
                row.append(spin ? spin->value() : 0.0);
            }
            result.append(row);
        }
        return result;
    }

    int rowCount() const {
        return m_cells.size();
    }

signals:
    void commitRequested(const QJsonArray& rows);

private:
    void rebuild() {
        m_rowLayout->removeWidget(m_addButton);
        for (int i = 0; i < m_rowWidgets.size(); ++i) {
            if (QWidget* rowWidget = m_rowWidgets.at(i)) {
                rowWidget->setObjectName(QString());
                rowWidget->hide();
                rowWidget->setParent(nullptr);
                rowWidget->deleteLater();
            }
        }
        m_rowWidgets.clear();
        m_cells.clear();

        for (int r = 0; r < m_modelRows.size(); ++r) {
            const QJsonArray modelRow = m_modelRows.at(r).toArray();
            auto* card = new QFrame(this);
            card->setObjectName(QStringLiteral("NumberMatrixCard"));
            card->setProperty("row", r);
            card->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

            auto* cardLayout = new QVBoxLayout(card);
            cardLayout->setContentsMargins(8, 6, 8, 7);
            cardLayout->setSpacing(5);

            auto* header = new QWidget(card);
            auto* headerLayout = new QHBoxLayout(header);
            headerLayout->setContentsMargins(0, 0, 4, 0);
            headerLayout->setSpacing(4);
            auto* indexLabel = new QLabel(tr("矩形 %1").arg(r + 1), header);
            indexLabel->setObjectName(QStringLiteral("NumberMatrixIndex"));
            headerLayout->addWidget(indexLabel);
            headerLayout->addStretch(1);

            auto* removeButton = new QToolButton(header);
            removeButton->setObjectName(QStringLiteral("NumberMatrixRemoveButton"));
            removeButton->setText(tr("×"));
            removeButton->setToolTip(tr("删除该矩形"));
            removeButton->setAutoRaise(true);
            removeButton->setFixedSize(20, 20);
            removeButton->setEnabled(m_modelRows.size() > m_minimumRows);
            headerLayout->addWidget(removeButton);
            connect(removeButton, &QToolButton::clicked, this, [this, r]() {
                const QJsonArray current = rows();
                if (r < 0 || r >= current.size() || current.size() <= m_minimumRows) {
                    return;
                }
                QJsonArray reduced;
                for (int i = 0; i < current.size(); ++i) {
                    if (i != r) {
                        reduced.append(current.at(i));
                    }
                }
                emit commitRequested(reduced);
            });
            cardLayout->addWidget(header);

            // 窄检查器里固定两列：X/Y、半长1/半长2、角度。最后单独一项占满整行。
            auto* grid = new QGridLayout();
            grid->setContentsMargins(0, 0, 0, 0);
            grid->setHorizontalSpacing(6);
            grid->setVerticalSpacing(4);
            grid->setColumnMinimumWidth(1, 70);
            grid->setColumnMinimumWidth(3, 70);
            grid->setColumnStretch(1, 1);
            grid->setColumnStretch(3, 1);

            QList<QDoubleSpinBox*> cells;
            for (int k = 0; k < m_columns.size(); ++k) {
                const Column& column = m_columns.at(k);
                const int slot = k / 2;
                const int columnBase = (k % 2) * 2;
                grid->setRowMinimumHeight(slot, 26);

                auto* label = new QLabel(column.label, card);
                label->setObjectName(QStringLiteral("NumberMatrixFieldLabel"));
                label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

                auto* spin = new QDoubleSpinBox(card);
                spin->setObjectName(QStringLiteral("NumberMatrixCell_%1_%2").arg(r).arg(k));
                spin->setProperty("row", r);
                spin->setProperty("column", k);
                spin->setRange(column.minimum, column.maximum);
                spin->setDecimals(qBound(0, column.decimals, 6));
                spin->setSingleStep(column.step > 0.0 ? column.step : 1.0);
                spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
                spin->setKeyboardTracking(false); // 输入过程中不改值，回车/失焦才提交
                spin->setFixedHeight(26);
                // 给两列输入框留出可读的最小宽度，其余由 stretch 分配。
                spin->setMinimumWidth(64);
                spin->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
                spin->setValue(modelRow.size() > k ? modelRow.at(k).toDouble() : 0.0);
                if (column.label.contains(QStringLiteral("°"))) {
                    spin->setSuffix(QStringLiteral(" °"));
                }

                grid->addWidget(label, slot, columnBase, Qt::AlignRight | Qt::AlignVCenter);
                const bool spanRemaining = (m_columns.size() % 2 == 1) && (k == m_columns.size() - 1);
                if (spanRemaining) {
                    // 奇数个字段：最后一个直接跨剩余三列插入一次，避免重复 addWidget 造成列宽状态错乱。
                    grid->addWidget(spin, slot, 1, 1, 3);
                } else {
                    grid->addWidget(spin, slot, columnBase + 1);
                }
                if ((k + 1) % 2 != 0 && k + 1 < m_columns.size()) {
                    grid->setColumnStretch(columnBase + 1, 1);
                } else if ((k + 1) % 2 == 0) {
                    grid->setColumnStretch(columnBase + 1, 1);
                }

                connect(spin, &QDoubleSpinBox::editingFinished, this, [this, r, k, spin]() {
                    if (r >= m_cells.size()) {
                        return;
                    }
                    const QJsonArray row = m_modelRows.at(r).toArray();
                    const double modelValue = row.size() > k ? row.at(k).toDouble() : 0.0;
                    if (qFuzzyCompare(spin->value() + 1.0, modelValue + 1.0)) {
                        return; // 未改动（editingFinished 在值没变时也会发出）
                    }
                    emit commitRequested(rows());
                });
                cells.append(spin);
            }
            cardLayout->addLayout(grid);

            m_rowLayout->addWidget(card);
            m_rowWidgets.append(card);
            m_cells.append(cells);
        }

        m_addButton->setText(tr("+ 添加矩形"));
        if (m_modelRows.isEmpty()) {
            auto* emptyHint = new QLabel(tr("尚未设置裁剪区域，可在主视窗框选或点击下方添加"), this);
            emptyHint->setObjectName(QStringLiteral("NumberMatrixEmptyHint"));
            emptyHint->setProperty("paramDescription", QStringLiteral("true"));
            emptyHint->setWordWrap(true);
            m_rowLayout->addWidget(emptyHint);
            m_rowWidgets.append(emptyHint);
        }
        m_rowLayout->addWidget(m_addButton);
        m_addButton->setVisible(m_modelRows.size() < m_maximumRows);
        m_rowLayout->invalidate();
        updateGeometry();
        if (QWidget* parent = parentWidget()) {
            parent->updateGeometry();
        }
    }

    void onAddRow() {
        const QJsonArray current = rows();
        if (current.size() >= m_maximumRows) {
            return;
        }
        // 新行复制最后一行（复制已有的合法行必然合法），再由用户修改；没有行时补全 0
        QJsonArray appended = current;
        if (!current.isEmpty()) {
            appended.append(current.last());
        } else {
            QJsonArray defaults;
            for (const Column& col : m_columns) {
                const double seed = col.minimum > 0.0 ? qMin(50.0, col.maximum) : 0.0;
                defaults.append(qBound(col.minimum, seed, col.maximum));
            }
            appended.append(defaults);
        }
        emit commitRequested(appended);
    }

    QList<Column> m_columns;
    int m_minimumRows = 1;
    int m_maximumRows = 1;
    QJsonArray m_modelRows;
    QList<QWidget*> m_rowWidgets;
    QList<QList<QDoubleSpinBox*>> m_cells;
    QPushButton* m_addButton = nullptr;
    QLayout* m_rowLayout = nullptr;
};

} // namespace

PropertyPanel::PropertyPanel(QWidget* parent) : QWidget(parent) {
    setMinimumWidth(220);
    setupUi();
}

PropertyPanel::~PropertyPanel() {}

void PropertyPanel::setupUi() {
    // 参数页随父容器扩展，并禁止水平滚动条以避免视觉抖动
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    m_scrollArea = new QScrollArea();
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_contentWidget = new QWidget();
    m_contentWidget->setObjectName("PropertyPanelContent");
    m_contentWidget->setAutoFillBackground(true);
    m_contentLayout = new QVBoxLayout(m_contentWidget);
    m_contentLayout->setContentsMargins(8, 6, 8, 8);
    m_contentLayout->setSpacing(4);
    m_contentLayout->addStretch();

    m_scrollArea->setWidget(m_contentWidget);
    mainLayout->addWidget(m_scrollArea);

    m_noSelectionLabel = new QLabel(tr("请选择一个模块"));
    m_noSelectionLabel->setAlignment(Qt::AlignCenter);
    m_contentLayout->insertWidget(0, m_noSelectionLabel);
}

void PropertyPanel::setModule(IModule* module, const QString& instanceId) {
    clear();

    if (!module) {
        m_noSelectionLabel->setVisible(true);
        return;
    }

    m_currentModule = module;
    m_currentModuleId = instanceId.isEmpty() ? module->moduleId() : instanceId;

    m_noSelectionLabel->setVisible(false);

    loadParams();
}

void PropertyPanel::setPluginInfo(const PluginInfo& info) {
    m_uiParameters = info.ui.value("parameters").toObject();
    // 不在此处重新渲染参数 — 调用方应随后调用 setModule()
    // 避免 m_currentModule 是已删除的悬空指针时崩溃
}

void PropertyPanel::refreshFromModule() {
    if (!m_currentModule) {
        return;
    }
    // 重新从模块读取参数并刷新控件，用于撤销/重做后同步显示
    setModule(m_currentModule, m_currentModuleId);
}

void PropertyPanel::clear() {
    m_currentModule = nullptr;
    m_currentModuleId.clear();
    // 不清除 m_uiParameters — 由 setPluginInfo 管理，
    // 这样 setModule 调用 clear() 后仍能使用 PluginInfo 中的元数据。

    while (QLayoutItem* item = m_contentLayout->takeAt(0)) {
        QWidget* widget = item->widget();
        if (widget && widget != m_noSelectionLabel) {
            // 延后销毁参数控件，避免在 QComboBox::currentIndexChanged / QPushButton::clicked 等调用栈内触发 UAF。
            widget->setObjectName(QString());
            widget->hide();
            widget->setParent(nullptr);
            widget->deleteLater();
        }
        delete item;
    }
    m_paramWidgets.clear();
    m_paramLabels.clear();

    if (m_noSelectionLabel) {
        m_noSelectionLabel->setVisible(true);
        m_contentLayout->addWidget(m_noSelectionLabel);
    }
    m_contentLayout->addStretch();
}

QStringList PropertyPanel::sortedParamKeys(const QJsonObject& params) const {
    // 收集非 _options 键且非内部字段
    QStringList keys;
    for (auto it = params.begin(); it != params.end(); ++it) {
        const QString& key = it.key();
        if (isChoiceInfoKey(key) || isInternalParamKey(key)) {
            continue;
        }
        // 当存在 ui.parameters 元数据时，只显示元数据中描述的参数；
        // 没有元数据时显示所有非内部参数（用 key 作为标签）。
        if (!m_uiParameters.isEmpty() && !m_uiParameters.contains(key)) {
            continue;
        }
        // 阶段 0: 明确标记为 hidden 的参数不显示（但仍需有 Schema 条目）
        if (m_uiParameters.value(key).toObject().value("hidden").toBool(false)) {
            continue;
        }
        keys.append(key);
    }

    // 根据 ui.parameters 中的 order 字段排序
    // 有 order 的优先；无 order 的按原始顺序追加
    QList<QPair<int, QString>> ordered;
    QStringList unordered;
    for (const QString& key : keys) {
        QJsonObject meta = m_uiParameters.value(key).toObject();
        if (meta.contains("order")) {
            ordered.append({meta.value("order").toInt(), key});
        } else {
            unordered.append(key);
        }
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const QPair<int, QString>& a, const QPair<int, QString>& b) { return a.first < b.first; });

    QStringList result;
    for (const auto& p : ordered) {
        result.append(p.second);
    }
    result.append(unordered);
    return result;
}

void PropertyPanel::loadParams() {
    if (!m_currentModule)
        return;

    QJsonObject params = m_currentModule->currentParams();

    // 参数组
    QGroupBox* paramsGroup = nullptr;
    if (!params.isEmpty()) {
        paramsGroup = new QGroupBox(tr("参数"), m_contentWidget);
        QFormLayout* paramsLayout = new QFormLayout(paramsGroup);
        paramsLayout->setContentsMargins(8, 6, 8, 8);
        paramsLayout->setRowWrapPolicy(QFormLayout::DontWrapRows);
        paramsLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        paramsLayout->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        paramsLayout->setHorizontalSpacing(8);
        paramsLayout->setVerticalSpacing(4);

        const QStringList sortedKeys = sortedParamKeys(params);

        for (const QString& key : sortedKeys) {
            QJsonValue value = params.value(key);

            // 合并 ui.parameters 中的元数据和 _options 信息
            QJsonObject meta = m_uiParameters.value(key).toObject();
            // P2: 也检查 meta 内部的 _options 字段（metadata.json 格式）
            const QJsonValue choiceInfo = params.value(key + "_options");
            const QJsonValue innerOptions = meta.value("_options");
            if (innerOptions.isArray()) {
                meta["options"] = innerOptions.toArray();
            } else if (choiceInfo.isArray() || choiceInfo.isObject()) {
                QJsonObject merged = choiceInfoFromValue(choiceInfo);
                if (merged.contains("options") && !meta.contains("options")) {
                    meta["options"] = merged["options"];
                }
            }

            QWidget* widget = nullptr;

            const bool hasOptions = meta.contains("options") || choiceInfo.isArray() || choiceInfo.isObject();
            if ((value.isString() || value.isDouble()) && hasOptions) {
                widget = createChoiceWidget(key, meta);
            } else if (value.isString()) {
                widget = createTextWidget(key, meta);
            } else if (value.isDouble()) {
                widget = createNumberWidget(key, meta);
            } else if (value.isBool()) {
                widget = createBoolWidget(key, meta);
            } else if (value.isArray() && meta.value("editor").toString() == QStringLiteral("numberMatrix")) {
                widget = createMatrixWidget(key, meta, paramsGroup);
            }

            if (widget) {
                widget->setObjectName(QStringLiteral("ParamEditor_%1").arg(key));
                QString labelText = meta.value("label").toString(defaultLabelForKey(key));
                QString unit = meta.value("unit").toString();
                if (!unit.isEmpty()) {
                    labelText = QString("%1 (%2)").arg(labelText, unit);
                }
                auto* label = new QLabel(labelText);
                label->setObjectName(QStringLiteral("ParamLabel_%1").arg(key));
                label->setToolTip(labelText);
                // 104px 侧边标签放不下的说明文字改为整行显示并保持完整，
                // 避免所有带"（当前输入...像素）"的插件参数在窄检查器里被省略号吃掉。
                constexpr int labelWidth = 104;
                const bool sideLabelFits = label->fontMetrics().horizontalAdvance(labelText) <= labelWidth;
                if (value.isArray() || !sideLabelFits) {
                    label->setProperty("paramDescription", QStringLiteral("true"));
                    label->setWordWrap(true);
                    paramsLayout->addRow(label);
                    paramsLayout->addRow(widget);
                } else {
                    label->setFixedWidth(labelWidth);
                    label->setWordWrap(false);
                    label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
                    paramsLayout->addRow(label, widget);
                }
                m_paramWidgets[key] = widget;
            }
        }

        m_contentLayout->insertWidget(0, paramsGroup);
    }

    auto* infoContainer = new QWidget(m_contentWidget);
    infoContainer->setObjectName("ModuleInfoContainer");
    auto* infoContainerLayout = new QVBoxLayout(infoContainer);
    infoContainerLayout->setContentsMargins(0, 0, 0, 0);
    infoContainerLayout->setSpacing(0);

    auto* infoToggle = new QToolButton(infoContainer);
    infoToggle->setObjectName("ModuleInfoToggle");
    infoToggle->setText(tr("模块信息"));
    infoToggle->setCheckable(true);
    infoToggle->setArrowType(Qt::RightArrow);
    infoToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    infoContainerLayout->addWidget(infoToggle);

    auto* infoContent = new QWidget(infoContainer);
    infoContent->setObjectName("ModuleInfoContent");
    auto* infoLayout = new QFormLayout(infoContent);
    auto addInfoRow = [infoLayout](const QString& label, const QString& value) {
        auto* valueLabel = new QLabel(value);
        valueLabel->setWordWrap(true);
        valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        valueLabel->setToolTip(value);
        infoLayout->addRow(label, valueLabel);
    };
    addInfoRow(tr("ID:"), m_currentModule->moduleId());
    addInfoRow(tr("类型:"), m_currentModule->category());
    addInfoRow(tr("版本:"), m_currentModule->version());
    infoContent->setVisible(false);
    infoContainerLayout->addWidget(infoContent);

    connect(infoToggle, &QToolButton::toggled, infoContent, [infoToggle, infoContent](bool expanded) {
        infoToggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
        infoContent->setVisible(expanded);
    });
    m_contentLayout->insertWidget(params.isEmpty() ? 0 : 1, infoContainer);
    if (isVisible()) {
        if (paramsGroup) {
            paramsGroup->show();
        }
        infoContainer->show();
        syncScrollContentGeometry();
    }
}

void PropertyPanel::syncScrollContentGeometry() {
    if (!isVisible() || !m_scrollArea || !m_contentWidget || !m_contentLayout) {
        return;
    }
    m_contentWidget->ensurePolished();
    for (QWidget* child : m_contentWidget->findChildren<QWidget*>()) {
        child->ensurePolished();
    }
    m_contentLayout->invalidate();
    if (QWidget* viewport = m_scrollArea->viewport(); viewport && viewport->width() > 0) {
        const QSize minSize = m_contentLayout->totalMinimumSize();
        const int targetW = qMax(viewport->width(), minSize.width());
        int targetH = minSize.height();
        if (m_contentLayout->hasHeightForWidth()) {
            targetH = qMax(targetH, m_contentLayout->totalHeightForWidth(targetW));
        }
        m_contentWidget->resize(targetW, qMax(viewport->height(), targetH));
    }
    m_contentLayout->activate();
    m_contentWidget->updateGeometry();
    QEvent layoutReq(QEvent::LayoutRequest);
    QCoreApplication::sendEvent(m_scrollArea, &layoutReq);
}

void PropertyPanel::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (m_currentModule) {
        syncScrollContentGeometry();
        QTimer::singleShot(0, this, [this]() {
            if (m_currentModule && isVisible()) {
                syncScrollContentGeometry();
            }
        });
    }
}

bool PropertyPanel::commitParam(const QString& key, const QVariant& value) {
    if (!m_currentModule)
        return false;

    // 构造候选参数 JSON
    QJsonObject candidate = m_currentModule->currentParams();
    // QVariant -> QJsonValue
    // 注意：canConvert<double>() 对字符串也返回 true（结果为 0），
    // 因此必须用 userType() 严格判断类型，避免把字符串误转为数值。
    const int typeId = value.userType();
    if (typeId == QMetaType::Bool) {
        candidate[key] = value.toBool();
    } else if (typeId == QMetaType::Double || typeId == QMetaType::Int || typeId == QMetaType::LongLong ||
               typeId == QMetaType::UInt || typeId == QMetaType::ULongLong || typeId == QMetaType::Float) {
        candidate[key] = value.toDouble();
    } else if (typeId == QMetaType::QString) {
        candidate[key] = value.toString();
    } else {
        // 复杂类型尝试通过 QJsonDocument 转换
        candidate[key] = QJsonValue::fromVariant(value);
    }

    if (candidate.value(key) == m_currentModule->currentParams().value(key)) {
        return true;
    }

    // 验证
    QString error;
    if (!m_currentModule->validateParams(candidate, error)) {
        // 验证失败：保持旧值，标记错误
        QWidget* w = m_paramWidgets.value(key, nullptr);
        if (w) {
            markWidgetError(w, error);
        }
        // 恢复控件旧值
        QJsonObject oldParams = m_currentModule->currentParams();
        QJsonValue oldVal = oldParams.value(key);
        if (auto* edit = qobject_cast<QLineEdit*>(w)) {
            edit->setText(oldVal.toString());
        } else if (auto* spin = qobject_cast<QDoubleSpinBox*>(w)) {
            spin->setValue(oldVal.toDouble());
        } else if (auto* check = qobject_cast<QCheckBox*>(w)) {
            check->setChecked(oldVal.toBool());
        } else if (auto* combo = qobject_cast<QComboBox*>(w)) {
            // 按原始类型查找：数值枚举的 itemData 是 double，toString() 会找不到对应项
            int idx = combo->findData(oldVal.toVariant());
            if (idx >= 0)
                combo->setCurrentIndex(idx);
        }
        return false;
    }

    // 验证通过：清除错误标记
    QWidget* w = m_paramWidgets.value(key, nullptr);
    if (w) {
        clearWidgetError(w);
    }

    // 只发信号，不直接修改运行时模块
    // 由 MainWindow 的 pushParamCommand 统一处理修改和撤销
    emit paramsChanged(m_currentModuleId, key, value);
    return true;
}

void PropertyPanel::markWidgetError(QWidget* widget, const QString& hint) {
    widget->setStyleSheet("border: 1px solid #EF4444;");
    widget->setToolTip(hint);
}

void PropertyPanel::clearWidgetError(QWidget* widget) {
    widget->setStyleSheet(QString());
    widget->setToolTip(QString());
}

QWidget* PropertyPanel::createTextWidget(const QString& key, const QJsonObject& info) {
    const QJsonObject params = m_currentModule ? m_currentModule->currentParams() : QJsonObject();

    if (info.value("editor").toString() == QStringLiteral("camera")) {
        QComboBox* combo = new QComboBox();
        combo->addItem(tr("请选择相机"), QString());
        for (const CameraStatus& camera : CameraManager::instance().knownCameras()) {
            combo->addItem(QStringLiteral("%1 (%2)").arg(camera.name, camera.deviceId), camera.deviceId);
        }

        const QString currentCameraId = params.value(key).toString();
        int index = combo->findData(currentCameraId);
        if (!currentCameraId.isEmpty() && index < 0) {
            combo->addItem(currentCameraId, currentCameraId);
            index = combo->count() - 1;
        }
        combo->setCurrentIndex(qMax(0, index));

        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, key, combo](int index) {
            if (index >= 0) {
                commitParam(key, combo->itemData(index).toString());
            }
        });
        return combo;
    }

    QLineEdit* edit = new QLineEdit();
    edit->setText(params.value(key).toString());

    const QString editor = info.value("editor").toString();
    if (editor == QStringLiteral("file") || editor == QStringLiteral("folder") ||
        editor == QStringLiteral("fileOrFolder")) {
        const QPointer<QLineEdit> guardedEdit(edit);
        const auto commitPath = [this, key, info](const QString& path) {
            const QString linkedKey = info.value("setsParam").toString();
            if (!linkedKey.isEmpty()) {
                commitParam(linkedKey, info.value("setsValue").toVariant());
            }
            commitParam(key, path);
        };
        auto browseFile = [this, guardedEdit, info, commitPath]() {
            const QPointer<IModule> targetModule = m_currentModule;
            const QString targetModuleId = m_currentModuleId;
            const QString title = info.value("dialogTitle").toString(tr("选择路径"));
            const QString path =
                QFileDialog::getOpenFileName(this, title, guardedEdit ? guardedEdit->text() : QString(),
                                             info.value("filter").toString(tr("所有文件 (*.*)")));
            // 仅在仍选中同一模块实例时提交：允许同模块 refreshFromModule 重建控件，但阻止跨模块误写。
            if (!path.isEmpty() && targetModule && m_currentModule == targetModule &&
                m_currentModuleId == targetModuleId) {
                if (guardedEdit) {
                    guardedEdit->setText(path);
                }
                commitPath(path);
            }
        };
        auto browseFolder = [this, guardedEdit, info, commitPath]() {
            const QPointer<IModule> targetModule = m_currentModule;
            const QString targetModuleId = m_currentModuleId;
            const QString title = info.value("folderDialogTitle").toString(tr("选择文件夹"));
            const QString path =
                QFileDialog::getExistingDirectory(this, title, guardedEdit ? guardedEdit->text() : QString());
            if (!path.isEmpty() && targetModule && m_currentModule == targetModule &&
                m_currentModuleId == targetModuleId) {
                if (guardedEdit) {
                    guardedEdit->setText(path);
                }
                commitPath(path);
            }
        };

        QAction* browseAction =
            edit->addAction(edit->style()->standardIcon(QStyle::SP_DirOpenIcon), QLineEdit::TrailingPosition);
        if (editor == QStringLiteral("file")) {
            browseAction->setToolTip(tr("选择文件"));
            connect(browseAction, &QAction::triggered, this, browseFile);
        } else if (editor == QStringLiteral("folder")) {
            browseAction->setToolTip(tr("选择文件夹"));
            connect(browseAction, &QAction::triggered, this, browseFolder);
        } else {
            browseAction->setToolTip(tr("选择图像文件或文件夹"));
            connect(browseAction, &QAction::triggered, this, [this, guardedEdit, info, commitPath]() {
                const QPointer<IModule> targetModule = m_currentModule;
                const QString targetModuleId = m_currentModuleId;
                const QString path = ConfigWidgetHelper::selectExistingFileOrDirectory(
                    this, info.value("dialogTitle").toString(tr("选择图像路径")),
                    guardedEdit ? guardedEdit->text() : QString(), info.value("filter").toString(tr("所有文件 (*.*)")));
                if (!path.isEmpty() && targetModule && m_currentModule == targetModule &&
                    m_currentModuleId == targetModuleId) {
                    if (guardedEdit) {
                        guardedEdit->setText(path);
                    }
                    commitPath(path);
                }
            });
        }
        connect(edit, &QLineEdit::editingFinished, this, [edit, commitPath]() { commitPath(edit->text()); });
        return edit;
    }

    // 文本参数在 editingFinished 时提交
    connect(edit, &QLineEdit::editingFinished, this, [this, key, edit]() { commitParam(key, edit->text()); });

    return edit;
}

QWidget* PropertyPanel::createNumberWidget(const QString& key, const QJsonObject& info) {
    QDoubleSpinBox* spin = new QDoubleSpinBox();
    spin->setRange(-999999, 999999);
    spin->setDecimals(info.value("decimals").toInt(2));

    // 隐藏上下步进键：绝大多数数字参数范围很大（如 ROI 坐标 0–1e6、step=1），
    // 步进键既占宽度又几乎用不上；键盘 ↑/↓ 与滚轮仍可步进，范围钳制不变。
    // 与矩阵单元格（createMatrixWidget）的 NoButtons 风格保持一致。
    spin->setButtonSymbols(QAbstractSpinBox::NoButtons);

    // 使用 ui.parameters 中的 min/max/step
    if (info.contains("min")) {
        spin->setMinimum(info.value("min").toDouble());
    }
    if (info.contains("max")) {
        spin->setMaximum(info.value("max").toDouble());
    }
    if (info.contains("step")) {
        double step = info.value("step").toDouble();
        if (step > 0) {
            spin->setSingleStep(step);
        }
    }

    if (m_currentModule) {
        QJsonObject params = m_currentModule->currentParams();
        spin->setValue(params[key].toDouble());
    }

    // 数值参数在 editingFinished 时提交
    connect(spin, &QDoubleSpinBox::editingFinished, this, [this, key, spin]() { commitParam(key, spin->value()); });

    return spin;
}

QWidget* PropertyPanel::createBoolWidget(const QString& key, const QJsonObject& info) {
    QCheckBox* check = new QCheckBox();
    const QString onText = info.value("onText").toString();
    const QString offText = info.value("offText").toString();

    if (m_currentModule) {
        QJsonObject params = m_currentModule->currentParams();
        check->setChecked(params[key].toBool());
    }
    if (!onText.isEmpty() || !offText.isEmpty()) {
        check->setText(check->isChecked() ? onText : offText);
    }

    // 复选框在 toggled 时提交
    connect(check, &QCheckBox::toggled, this, [this, key, check, onText, offText](bool checked) {
        if (!onText.isEmpty() || !offText.isEmpty()) {
            check->setText(checked ? onText : offText);
        }
        commitParam(key, checked);
    });

    return check;
}

QWidget* PropertyPanel::createChoiceWidget(const QString& key, const QJsonObject& info) {
    QComboBox* combo = new QComboBox();
    const QJsonArray options = info["options"].toArray();

    // 选项值按 QVariant 保存：字符串与数值枚举（如 scriptType 0–3）均可回写。
    // QJsonValue::toVariant() 对整数返回 qlonglong，统一归一化为 double，
    // 保证提交类型确定且与参数 JSON 的数值存储一致。
    const auto normalize = [](QVariant value) {
        if (value.userType() == QMetaType::LongLong || value.userType() == QMetaType::ULongLong ||
            value.userType() == QMetaType::Int || value.userType() == QMetaType::UInt) {
            value = value.toDouble();
        }
        return value;
    };
    for (const QJsonValue& optionValue : options) {
        if (optionValue.isObject()) {
            QJsonObject option = optionValue.toObject();
            const QVariant value = normalize(option["value"].toVariant());
            const QString label = option["label"].toString(value.toString());
            if (value.isValid() && !value.toString().isEmpty()) {
                combo->addItem(label, value);
            }
        } else {
            const QVariant value = normalize(optionValue.toVariant());
            if (value.isValid() && !value.toString().isEmpty()) {
                combo->addItem(value.toString(), value);
            }
        }
    }

    if (m_currentModule) {
        QJsonObject params = m_currentModule->currentParams();
        const QVariant currentValue = params[key].toVariant();
        int index = combo->findData(currentValue);
        if (index >= 0) {
            combo->setCurrentIndex(index);
        }
    }

    // 组合框在 currentIndexChanged（明确选择）时提交，保留选项原始类型
    connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, key, combo](int index) {
        if (index < 0) {
            return;
        }
        commitParam(key, combo->itemData(index));
    });

    return combo;
}

QWidget* PropertyPanel::createMatrixWidget(const QString& key, const QJsonObject& info, QWidget* parent) {
    const QJsonObject params = m_currentModule ? m_currentModule->currentParams() : QJsonObject();
    const QJsonArray modelRows = params.value(key).toArray();

    QList<NumberMatrixEditor::Column> columns;
    const QJsonArray columnMeta = info.value("columns").toArray();
    for (const QJsonValue& value : columnMeta) {
        const QJsonObject spec = value.toObject();
        NumberMatrixEditor::Column column;
        column.label = spec.value("label").toString();
        column.minimum = spec.value("min").toDouble(column.minimum);
        column.maximum = spec.value("max").toDouble(column.maximum);
        column.step = spec.value("step").toDouble(column.step);
        column.decimals = spec.value("decimals").toInt(column.decimals);
        column.line = spec.value("line").toInt(1);
        if (column.minimum > column.maximum) {
            std::swap(column.minimum, column.maximum);
        }
        columns.append(column);
    }
    if (columns.isEmpty()) {
        // 未声明列：按首行宽度给出序号列
        const int width = modelRows.isEmpty() ? 1 : modelRows.first().toArray().size();
        for (int k = 0; k < width; ++k) {
            NumberMatrixEditor::Column column;
            column.label = QString::number(k + 1);
            columns.append(column);
        }
    }

    auto* container = new QWidget(parent);
    container->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto* layout = new QVBoxLayout(container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    // 错误标记（红色边框样式表）画在容器上，由 loadParams 统一登记为该参数的控件
    container->setAttribute(Qt::WA_StyledBackground, true);

    const int minimumRows = info.value("minItems").toInt(1);
    const int maximumRows = info.value("maxItems").toInt(256);
    auto* editor = new NumberMatrixEditor(columns, minimumRows, maximumRows, container);
    editor->setObjectName(QStringLiteral("NumberMatrixEdit"));
    editor->setRows(modelRows);
    connect(editor, &NumberMatrixEditor::commitRequested, this, [this, key, editor](const QJsonArray& rows) {
        if (!m_currentModule) {
            return;
        }
        // 与其他参数同一入口：validateParams 通过才发 paramsChanged，撤销栈可回退
        if (!commitParam(key, rows.toVariantList())) {
            // 被拒绝：回到模型值（整表恢复，不留半截非法输入）
            editor->setRows(m_currentModule->currentParams().value(key).toArray());
        }
    });
    layout->addWidget(editor);

    const QJsonObject pick = info.value("viewportPick").toObject();
    const QString pickLabel = pick.value("label").toString();
    if (!pickLabel.isEmpty()) {
        auto* pickButton = new QPushButton(pickLabel, container);
        pickButton->setObjectName(QStringLiteral("ParamViewportPick_%1").arg(key));
        pickButton->setProperty("paramViewportPick", QStringLiteral("true"));
        pickButton->setToolTip(pick.value("hint").toString());
        connect(pickButton, &QPushButton::clicked, this, [this, key]() {
            const QString moduleId = m_currentModuleId;
            // 主窗口可能同步重建检查器并删除本按钮；等 clicked 信号栈退出后再发起请求。
            QTimer::singleShot(0, this, [this, moduleId, key]() {
                if (!moduleId.isEmpty())
                    emit viewportInputRequested(moduleId, key);
            });
        });
        layout->addWidget(pickButton);
    }
    return container;
}

void PropertyPanel::applyTheme(bool isDark) {
    // P1: 实际应用主题，不再忽略 isDark
    const QString bg = isDark ? "#252525" : "#ffffff";
    const QString fg = isDark ? "#ffffff" : "#212121";
    const QString border = isDark ? "#3a3a3a" : "#dddddd";
    const QString cardBg = isDark ? "#2d2d2d" : "#f7f9fb";
    const QString muted = isDark ? "#9CA3AF" : "#6B7280";
    const QString accent = QStringLiteral("#0B84D8");

    setStyleSheet(QString("PropertyPanel { background-color: %1; }"
                          "QScrollArea, QScrollArea > QWidget > QWidget { background-color: %1; border: none; }"
                          "QWidget#PropertyPanelContent { background-color: %1; }"
                          "QLabel { color: %2; background-color: transparent; }"
                          "QGroupBox { color: %2; border: 1px solid %3; border-radius: 4px; "
                          "  margin-top: 6px; padding-top: 6px; background-color: %1; }"
                          "QGroupBox::title { subcontrol-origin: margin; left: 8px; padding: 0 4px; }"
                          // 显式覆写主窗口全局 QSS 的 min-height: 32px，保持检查器表单紧凑，
                          // 并清零 SpinBox 内部 QLineEdit 的内边距与边框避免双重撑高。
                          "QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox { "
                          "  background-color: %1; color: %2; border: 1px solid %3; "
                          "  min-height: 22px; max-height: 22px; padding: 1px 6px; border-radius: 3px; }"
                          "QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus { "
                          "  border: 1px solid #0078d7; }"
                          "QSpinBox QLineEdit, QDoubleSpinBox QLineEdit { "
                          "  min-height: 0px; max-height: 22px; padding: 0px; border: none; "
                          "  background-color: transparent; }"
                          "QSpinBox QLineEdit:focus, QDoubleSpinBox QLineEdit:focus { border: none; }"
                          "QCheckBox { color: %2; background-color: transparent; spacing: 6px; min-height: 22px; }"
                          "QCheckBox::indicator { width: 15px; height: 15px; border: 1px solid %3; "
                          "  border-radius: 3px; background-color: %1; }"
                          "QCheckBox::indicator:checked { background-color: #0078d7; border-color: #0078d7; }"
                          "QWidget#ModuleInfoContainer { background-color: %1; border-top: 1px solid %3; }"
                          "QToolButton#ModuleInfoToggle { background-color: %1; color: %2; border: none; "
                          "  padding: 4px 0; text-align: left; }"
                          "QToolButton#ModuleInfoToggle:hover { color: #0078d7; }"
                          "QWidget#ModuleInfoContent { background-color: %1; border-top: 1px solid %3; }"
                          // 矩阵编辑器：紧凑卡片 + 次级按钮，避免全局主按钮样式把面板染成整片蓝。
                          "QLabel[paramDescription=\"true\"] { color: %5; font-size: 11px; }"
                          "QFrame#NumberMatrixCard { background-color: %4; border: 1px solid %3; "
                          "  border-radius: 6px; }"
                          "QLabel#NumberMatrixIndex { color: %6; font-weight: 600; font-size: 12px; }"
                          "QLabel#NumberMatrixFieldLabel { color: %5; font-size: 11px; }"
                          "QToolButton#NumberMatrixRemoveButton { background-color: transparent; color: %5; "
                          "  border: none; font-size: 15px; }"
                          "QToolButton#NumberMatrixRemoveButton:hover { color: #DC2626; }"
                          "QPushButton#NumberMatrixAddButton { background-color: transparent; color: %6; "
                          "  border: 1px solid %6; border-radius: 4px; min-height: 24px; padding: 2px 8px; "
                          "  font-weight: 600; }"
                          "QPushButton#NumberMatrixAddButton:hover { background-color: %4; }"
                          "QPushButton[paramViewportPick=\"true\"], "
                          "QPushButton#ParamViewportPick_rectangles { background-color: %6; color: #ffffff; "
                          "  border: none; border-radius: 5px; min-height: 30px; padding: 4px 8px; "
                          "  text-align: left; font-weight: 600; }"
                          "QPushButton[paramViewportPick=\"true\"]:hover, "
                          "QPushButton#ParamViewportPick_rectangles:hover { background-color: #0969B5; }")
                      .arg(bg, fg, border, cardBg, muted, accent));

    setAutoFillBackground(true);
    QPalette pal = palette();
    pal.setColor(QPalette::Window, QColor(bg));
    setPalette(pal);
}

} // namespace DeepLux

// NumberMatrixEditor 定义在本 .cpp 内，由 AUTOMOC 生成元对象
#include "PropertyPanel.moc"

#include "ModuleInspectorPanel.h"

#include "../ThemeManager.h"
#include "AppIconProvider.h"
#include "PropertyPanel.h"
#include "core/geometry/MeasurementData.h"

#include <QBrush>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QKeyEvent>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPair>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleOption>
#include <QTextLayout>
#include <QTextOption>
#include <QVBoxLayout>
#include <QtMath>

namespace DeepLux {

namespace {

/**
 * 结果值标签。路径、坐标三元组这类值必须能在任意位置折行，而且不能把内容的最小宽度撑开。
 * QLabel 的自动换行只在词边界折行，最小宽度等于最长不可断开的片段：一条没有空格的
 * 长路径会把整块结果内容撑宽，其余字段的值被挤到可视区之外（结果页「什么都看不到」）。
 */
class InspectorValueLabel final : public QLabel {
public:
    explicit InspectorValueLabel(const QString& value, QWidget* parent) : QLabel(value, parent) {
        setWordWrap(true);
    }

    QSize minimumSizeHint() const override {
        return QSize(1, fontMetrics().height());
    }

    QSize sizeHint() const override {
        return QSize(fontMetrics().horizontalAdvance(text()), fontMetrics().height());
    }

    bool hasHeightForWidth() const override {
        return true;
    }

    int heightForWidth(int width) const override {
        return heightForWidthImpl(width);
    }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    int heightForWidthImpl(int width) const {
        QTextLayout layout(text(), font());
        applyWrapPolicy(layout);
        return layoutLines(layout, qMax(1, width));
    }

    void applyWrapPolicy(QTextLayout& layout) const {
        QTextOption option;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        option.setTextDirection(layoutDirection());
        const Qt::Alignment align = alignment();
        if (align & Qt::AlignHCenter)
            option.setAlignment(Qt::AlignHCenter);
        else if (align & Qt::AlignRight)
            option.setAlignment(Qt::AlignRight);
        else
            option.setAlignment(Qt::AlignLeft);
        layout.setTextOption(option);
    }

    // 排版到给定宽度，返回文字块高度。
    // 排版到给定宽度，返回文字块高度。QTextLayout 创建的行都停在 (0,0)，
    // 必须逐行 setPosition，否则多行文字会叠在同一位置、高度也只算一行。
    static int layoutLines(QTextLayout& layout, int width) {
        layout.beginLayout();
        qreal bottom = 0;
        for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine()) {
            line.setLineWidth(width);
            line.setPosition(QPointF(0, bottom));
            bottom += line.height();
        }
        layout.endLayout();
        return qMax(1, qCeil(bottom));
    }
};

void InspectorValueLabel::paintEvent(QPaintEvent*) {
    const QString value = text();
    if (value.isEmpty())
        return;
    const QRect contents = contentsRect();
    if (contents.isEmpty())
        return;

    QTextLayout layout(value, font());
    applyWrapPolicy(layout);
    const int textHeight = layoutLines(layout, contents.width());

    const Qt::Alignment align = alignment();
    qreal top = contents.top();
    if (align & Qt::AlignVCenter)
        top += (contents.height() - textHeight) / 2;
    else if (align & Qt::AlignBottom)
        top += contents.height() - textHeight;

    // 文字选区：QLabel 自己维护选区范围，这里按行换算成高亮矩形后分两层绘制。
    QPainterPath selectionPath;
    if (hasSelectedText()) {
        const int start = selectionStart();
        const int end = start + selectedText().size();
        for (int i = 0; i < layout.lineCount(); ++i) {
            const QTextLine line = layout.lineAt(i);
            const int lineStart = line.textStart();
            const int from = qMax(start, lineStart);
            const int to = qMin(end, lineStart + static_cast<int>(line.textLength()));
            if (from >= to)
                continue;
            const qreal x1 = line.cursorToX(from - lineStart);
            const qreal x2 = line.cursorToX(to - lineStart);
            selectionPath.addRect(qMin(x1, x2), line.y(), qAbs(x2 - x1), line.height());
        }
    }

    QPainter painter(this);
    painter.translate(contents.left(), top);
    painter.setPen(palette().color(foregroundRole()));
    if (selectionPath.isEmpty()) {
        layout.draw(&painter, QPointF());
        return;
    }
    QPainterPath full;
    full.addRect(QRectF(0, 0, contents.width(), qMax<qreal>(contents.height(), textHeight)));
    painter.save();
    painter.setClipPath(full - selectionPath);
    layout.draw(&painter, QPointF());
    painter.restore();
    painter.fillRect(QRectF(0, 0, contents.width(), textHeight), palette().color(QPalette::Highlight));
    painter.setClipPath(selectionPath);
    painter.setPen(palette().color(QPalette::HighlightedText));
    layout.draw(&painter, QPointF());
}

} // namespace

ModuleInspectorPanel::ModuleInspectorPanel(QWidget* parent) : QWidget(parent) {
    setObjectName("ModuleInspectorPanel");
    // QWidget 子类默认不画样式表里的 background/border：不像 QFrame 那样在 paintEvent
    // 里走 PE_Widget，结果是面板底色整块不画，透明子控件（结果页的 QScrollArea）后面
    // 露出来的是 splitter 的 workspace 色。检查器「背景和设计不一样」的根因就是这条。
    setAttribute(Qt::WA_StyledBackground, true);
    setupUi();
}

ModuleInspectorPanel::~ModuleInspectorPanel() = default;

void ModuleInspectorPanel::setupUi() {
    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    setupHeader();
    // P2: header 固定在顶部，不随内容滚动
    m_headerFrame->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setupEmptyState();
    setupTabs();
    setupBottomBar();

    // 默认显示空状态
    m_emptyState->setVisible(!m_collapsed);
    m_tabWidget->setVisible(false);
    m_bottomBar->setVisible(false);
}

void ModuleInspectorPanel::setupHeader() {
    m_headerFrame = new QFrame();
    m_headerFrame->setObjectName("InspectorHeader");
    auto* headerLayout = new QHBoxLayout(m_headerFrame);
    headerLayout->setContentsMargins(8, 3, 4, 3);
    headerLayout->setSpacing(3);

    m_iconLabel = new QLabel();
    m_iconLabel->setObjectName("InspectorIcon");
    m_iconLabel->setFixedSize(20, 20);
    headerLayout->addWidget(m_iconLabel);

    m_headerFrame->installEventFilter(this);

    m_nameLabel = new QLabel(tr("检查器"));
    m_nameLabel->setObjectName("InspectorModuleName");
    // 模块名可能很长（插件名十几个字）：横向按 Ignored 处理，它只拿剩余宽度，
    // 不会把面板最小宽度撑大、挤压右侧的状态徽标/耗时/按钮；放不下时画成省略号（见 eventFilter）。
    m_nameLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_nameLabel->installEventFilter(this);
    headerLayout->addWidget(m_nameLabel, 1);

    // 脏状态小色点：默认隐藏，由 setDirty 控制
    m_dirtyDot = new QLabel();
    m_dirtyDot->setObjectName("InspectorDirtyDot");
    m_dirtyDot->setFixedSize(10, 10);
    m_dirtyDot->setStyleSheet(
        QStringLiteral("background-color: %1; border-radius: 5px;").arg(ThemeManager::tokens(false).amber));
    m_dirtyDot->setVisible(false);
    headerLayout->addWidget(m_dirtyDot);

    m_statusLabel = new QLabel();
    m_statusLabel->setObjectName("InspectorStatus");
    headerLayout->addWidget(m_statusLabel);

    m_elapsedLabel = new QLabel();
    m_elapsedLabel->setObjectName("InspectorElapsed");
    headerLayout->addWidget(m_elapsedLabel);

    m_pinBtn = new QToolButton();
    m_pinBtn->setObjectName("InspectorPinBtn");
    m_pinBtn->setCheckable(true);
    m_pinBtn->setToolTip(tr("固定当前模块"));
    m_pinBtn->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Pin, 16));
    connect(m_pinBtn, &QToolButton::toggled, this, &ModuleInspectorPanel::onPinToggled);
    headerLayout->addWidget(m_pinBtn);

    m_collapseBtn = new QToolButton();
    m_collapseBtn->setObjectName("InspectorCollapseBtn");
    m_collapseBtn->setToolTip(tr("折叠"));
    m_collapseBtn->setIcon(AppIconProvider::icon(AppIconProvider::Icon::ChevronRight, 16));
    m_collapseBtn->setFixedSize(28, 28);
    connect(m_collapseBtn, &QToolButton::clicked, this, [this]() { onCollapseToggled(!m_collapsed); });
    headerLayout->addWidget(m_collapseBtn);

    m_closeBtn = new QToolButton();
    m_closeBtn->setObjectName("InspectorCloseBtn");
    m_closeBtn->setToolTip(tr("关闭"));
    m_closeBtn->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Close, 16));
    m_closeBtn->setFixedSize(28, 28);
    connect(m_closeBtn, &QToolButton::clicked, this, &ModuleInspectorPanel::onCloseClicked);
    headerLayout->addWidget(m_closeBtn);

    layout()->addWidget(m_headerFrame);
}

void ModuleInspectorPanel::setupEmptyState() {
    m_emptyState = new QWidget();
    m_emptyState->setObjectName("InspectorEmptyState");
    auto* emptyLayout = new QVBoxLayout(m_emptyState);
    emptyLayout->setContentsMargins(0, 0, 0, 0);
    auto* emptyLabel = new QLabel(tr("未选择模块"));
    emptyLabel->setObjectName("InspectorEmptyLabel");
    emptyLabel->setAlignment(Qt::AlignCenter);
    emptyLayout->addStretch();
    emptyLayout->addWidget(emptyLabel);
    emptyLayout->addStretch();

    layout()->addWidget(m_emptyState);
}

void ModuleInspectorPanel::setupTabs() {
    m_tabWidget = new QTabWidget();
    m_tabWidget->setObjectName("InspectorTabs");
    m_tabWidget->setDocumentMode(true);
    // 页签底座线由原生样式按调色板绘制，本应用只走 QSS、没有设应用调色板，
    // 取到的是平台默认亮色 —— 不关掉的话深色主题下页签条顶部会有一条 1px 纯白线。
    m_tabWidget->tabBar()->setDrawBase(false);

    // 参数页 — 输入来源选择区 + 复用 PropertyPanel
    m_paramsTab = new QWidget();
    auto* paramsLayout = new QVBoxLayout(m_paramsTab);
    paramsLayout->setContentsMargins(0, 0, 0, 0);
    paramsLayout->setSpacing(0);

    m_inputSourceFrame = new QFrame(m_paramsTab);
    m_inputSourceFrame->setObjectName(QStringLiteral("InspectorInputSourceGroup"));
    auto* sourceContainerLayout = new QVBoxLayout(m_inputSourceFrame);
    sourceContainerLayout->setContentsMargins(10, 8, 10, 6);
    sourceContainerLayout->setSpacing(4);
    auto* sourceHeader = new QLabel(tr("输入数据来源"), m_inputSourceFrame);
    sourceHeader->setObjectName(QStringLiteral("InspectorInputSourceHeader"));
    sourceContainerLayout->addWidget(sourceHeader);
    m_inputSourceLayout = new QFormLayout();
    m_inputSourceLayout->setContentsMargins(0, 2, 0, 0);
    m_inputSourceLayout->setHorizontalSpacing(8);
    m_inputSourceLayout->setVerticalSpacing(4);
    sourceContainerLayout->addLayout(m_inputSourceLayout);
    m_inputSourceFrame->setVisible(false);
    paramsLayout->addWidget(m_inputSourceFrame);

    m_propertyPanel = new PropertyPanel(m_paramsTab);
    connect(m_propertyPanel, &PropertyPanel::paramsChanged, this, &ModuleInspectorPanel::onParamChanged);
    connect(m_propertyPanel, &PropertyPanel::viewportInputRequested, this,
            &ModuleInspectorPanel::onViewportInputRequested);
    paramsLayout->addWidget(m_propertyPanel, 1);
    m_tabWidget->addTab(m_paramsTab, tr("参数"));

    // 结果页
    setupResultsTab();
    m_tabWidget->addTab(m_resultsTab, tr("结果"));

    auto* mainLayout = qobject_cast<QVBoxLayout*>(layout());
    if (mainLayout) {
        mainLayout->addWidget(m_tabWidget);
        mainLayout->setStretchFactor(m_tabWidget, 1);
    } else {
        layout()->addWidget(m_tabWidget);
    }
}

void ModuleInspectorPanel::setupParamsTab() {
    // 已在 setupTabs() 中创建
}

void ModuleInspectorPanel::setupResultsTab() {
    m_resultsTab = new QWidget();
    auto* resultsLayout = new QVBoxLayout(m_resultsTab);
    resultsLayout->setContentsMargins(0, 0, 0, 0);
    resultsLayout->setSpacing(0);

    // 设计稿：检查器用「分组卡片 + 大号结果卡」，不是一行行的表格。
    m_resultsScroll = new QScrollArea(m_resultsTab);
    m_resultsScroll->setObjectName(QStringLiteral("InspectorResultsScroll"));
    m_resultsScroll->setWidgetResizable(true);
    m_resultsScroll->setFrameShape(QFrame::NoFrame);
    m_resultsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_resultsScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    m_resultsContent = new QWidget();
    m_resultsContent->setObjectName(QStringLiteral("InspectorResultsContent"));
    m_resultsLayout = new QVBoxLayout(m_resultsContent);
    m_resultsLayout->setContentsMargins(10, 10, 10, 10);
    m_resultsLayout->setSpacing(10);
    m_resultsLayout->addStretch(1);

    m_resultsScroll->setWidget(m_resultsContent);
    resultsLayout->addWidget(m_resultsScroll);
}

void ModuleInspectorPanel::clearResultCards() {
    if (!m_resultsLayout) {
        return;
    }
    // 保留末尾弹簧，其余全部立即移除并销毁。
    // 不能只 deleteLater：同一轮里紧接着就要重建卡片，延迟删除会让新旧卡片并存，
    // 按字段名查询会命中上一轮的旧值。
    while (m_resultsLayout->count() > 1) {
        QLayoutItem* item = m_resultsLayout->takeAt(0);
        if (!item) {
            break;
        }
        if (QWidget* widget = item->widget()) {
            widget->setParent(nullptr);
            delete widget;
        }
        delete item;
    }
}

QWidget* ModuleInspectorPanel::createResultFieldRow(const QString& label, const QString& value) {
    QWidget* row = new QWidget(m_resultsContent);
    row->setObjectName(QStringLiteral("InspectorFieldRow"));

    QLabel* nameLabel = new QLabel(label, row);
    nameLabel->setObjectName(QStringLiteral("InspectorFieldLabel"));
    // 字段名不参与压缩：宽度不足时由值折行，名字始终完整可读。
    nameLabel->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);

    auto* valueLabel = new InspectorValueLabel(value, row);
    valueLabel->setObjectName(QStringLiteral("InspectorFieldValue"));
    valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    valueLabel->setToolTip(value);
    // 测试与无障碍都靠这两个属性定位字段，避免依赖脆弱的控件树顺序。
    valueLabel->setProperty("fieldLabel", label);

    // 短值：名左值右同一行；长值（路径、坐标三元组）：名在上、值独占下一行。
    constexpr int RowSpacing = 10;
    constexpr int InlineBudget = 200;
    const bool inlineRow =
        nameLabel->fontMetrics().horizontalAdvance(label) + RowSpacing + valueLabel->sizeHint().width() <= InlineBudget;
    if (inlineRow) {
        valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(RowSpacing);
        rowLayout->addWidget(nameLabel);
        rowLayout->addStretch(1);
        rowLayout->addWidget(valueLabel);
    } else {
        valueLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        auto* rowLayout = new QVBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(2);
        rowLayout->addWidget(nameLabel);
        rowLayout->addWidget(valueLabel);
    }
    return row;
}

QWidget* ModuleInspectorPanel::createPrimaryResultCard(const QString& label, const QString& value,
                                                       const QString& unit) {
    QFrame* card = new QFrame(m_resultsContent);
    card->setObjectName(QStringLiteral("InspectorPrimaryResult"));
    auto* cardLayout = new QHBoxLayout(card);
    cardLayout->setContentsMargins(12, 9, 12, 9);
    cardLayout->setSpacing(8);

    QLabel* keyLabel = new QLabel(label, card);
    keyLabel->setObjectName(QStringLiteral("InspectorPrimaryKey"));
    keyLabel->setProperty("fieldLabel", label);

    QLabel* valueLabel = new QLabel(value, card);
    valueLabel->setObjectName(QStringLiteral("InspectorPrimaryValue"));
    valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    valueLabel->setProperty("fieldLabel", label);

    cardLayout->addWidget(keyLabel);
    cardLayout->addStretch(1);
    cardLayout->addWidget(valueLabel);
    if (!unit.isEmpty()) {
        QLabel* unitLabel = new QLabel(unit, card);
        unitLabel->setObjectName(QStringLiteral("InspectorPrimaryUnit"));
        unitLabel->setAlignment(Qt::AlignBottom | Qt::AlignLeft);
        cardLayout->addWidget(unitLabel);
    }
    return card;
}

QWidget* ModuleInspectorPanel::createResultVerdictRow(const QString& verdict, bool pass) {
    QWidget* row = new QWidget(m_resultsContent);
    row->setObjectName(QStringLiteral("InspectorVerdictRow"));
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(10);

    QLabel* nameLabel = new QLabel(tr("判定"), row);
    nameLabel->setObjectName(QStringLiteral("InspectorFieldLabel"));

    QLabel* verdictLabel = new QLabel(verdict, row);
    verdictLabel->setObjectName(QStringLiteral("InspectorVerdictBadge"));
    verdictLabel->setAlignment(Qt::AlignCenter);
    verdictLabel->setProperty("fieldLabel", QStringLiteral("判定"));
    // 判定语义与配色都以属性暴露，测试用等值断言校验，不依赖像素。
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();
    const QString verdictColor = pass ? tokens.green : tokens.red;
    verdictLabel->setProperty("verdict", verdict);
    verdictLabel->setProperty("verdictColor", verdictColor);
    verdictLabel->setProperty("verdictPass", pass);
    verdictLabel->setStyleSheet(QStringLiteral("color: %1; border: 1px solid %1; border-radius: %2px; "
                                               "padding: 1px 9px; font-size: %3px; font-weight: 600;")
                                    .arg(verdictColor, QString::number(metrics.badgeRadius))
                                    .arg(metrics.baseFontSize - 1));

    rowLayout->addWidget(nameLabel);
    rowLayout->addStretch(1);
    rowLayout->addWidget(verdictLabel);
    return row;
}

namespace {

// 底部操作栏的控件间距。检查器最小宽度（280px）下五个控件要排成一行，这个值参与合计宽度。
constexpr int BottomBarSpacing = 3;

// 清空布局里的全部条目：弹簧随之销毁，控件本身保留（父对象不变，稍后重新加入）。
void clearLayoutItems(QLayout* layout) {
    while (QLayoutItem* item = layout->takeAt(0))
        delete item;
}

} // namespace

void ModuleInspectorPanel::setupBottomBar() {
    m_bottomBar = new QWidget();
    m_bottomBar->setObjectName("InspectorBottomBar");
    auto* barLayout = new QVBoxLayout(m_bottomBar);
    barLayout->setContentsMargins(8, 6, 8, 6);
    barLayout->setSpacing(6);

    // 常驻操作尽量收成一行：重新运行 / 启用 / 断点 / 备注 / 更多。
    m_actionsRow = new QWidget(m_bottomBar);
    m_actionsRow->setObjectName("InspectorActionsRow");
    m_bottomLayout = new QHBoxLayout(m_actionsRow);
    m_bottomLayout->setContentsMargins(0, 0, 0, 0);
    m_bottomLayout->setSpacing(BottomBarSpacing);
    // 放不进一行时，启用/断点/备注挪到这一行，主操作独占上一行。
    m_stateRow = new QWidget(m_bottomBar);
    m_stateRow->setObjectName("InspectorStateRow");
    m_stateLayout = new QHBoxLayout(m_stateRow);
    m_stateLayout->setContentsMargins(0, 0, 0, 0);
    m_stateLayout->setSpacing(BottomBarSpacing);
    // 字号/主题变化会改变各控件的尺寸提示，但面板宽度不变、不会触发 resizeEvent：
    // 监听操作行的布局请求，按新的最小宽度重新判断一行还是两行。
    m_actionsRow->installEventFilter(this);

    // 主按钮：重新运行 — 样式由全局 ThemeManager 提供
    m_rerunBtn = new QPushButton(tr("重新运行"));
    m_rerunBtn->setObjectName("InspectorRerunBtn");
    connect(m_rerunBtn, &QPushButton::clicked, this, &ModuleInspectorPanel::onRerunClicked);

    // 阶段 B 复核: 启用/断点/备注编辑（不增弹窗）
    m_enabledCheck = new QCheckBox(tr("启用"));
    m_enabledCheck->setObjectName("InspectorEnabledCheck");
    m_enabledCheck->setChecked(true);
    connect(m_enabledCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_runtimeStateUpdating)
            return;
        emit enabledToggled(m_instanceId, checked);
    });

    m_breakpointBtn = new QToolButton();
    m_breakpointBtn->setObjectName("InspectorBreakpointBtn");
    m_breakpointBtn->setCheckable(true);
    connect(m_breakpointBtn, &QToolButton::toggled, this, [this](bool checked) {
        if (m_runtimeStateUpdating)
            return;
        updateBottomIcons();
        emit breakpointToggled(m_instanceId, checked);
    });

    // 备注输入框平时不占位：点一下「备注」才在操作行下方展开一行。
    m_noteBtn = new QToolButton();
    m_noteBtn->setObjectName("InspectorNoteBtn");
    m_noteRow = new QFrame(m_bottomBar);
    m_noteRow->setObjectName("InspectorNoteRow");
    auto* noteLayout = new QHBoxLayout(m_noteRow);
    noteLayout->setContentsMargins(0, 0, 0, 0);
    noteLayout->setSpacing(6);
    QLabel* noteCaption = new QLabel(tr("备注"), m_noteRow);
    noteCaption->setObjectName("InspectorNoteCaption");
    m_noteEdit = new QLineEdit(m_noteRow);
    m_noteEdit->setObjectName("InspectorNoteEdit");
    m_noteEdit->setPlaceholderText(tr("填写备注，回车保存，Esc 取消"));
    noteLayout->addWidget(noteCaption);
    noteLayout->addWidget(m_noteEdit, 1);
    m_noteEdit->installEventFilter(this);
    connect(m_noteEdit, &QLineEdit::editingFinished, this, [this]() { commitNoteEditor(); });
    // 按下时记下编辑框当时是否展开：点按钮前编辑框会先因失焦提交并收起，
    // 松开时若仍按「当前可见性」判断会立刻又把它弹开。
    connect(m_noteBtn, &QToolButton::pressed, this, [this]() { m_noteBtnWasOpen = !m_noteRow->isHidden(); });
    connect(m_noteBtn, &QToolButton::clicked, this, [this]() {
        if (m_noteBtnWasOpen)
            hideNoteEditor();
        else
            showNoteEditor();
    });
    m_noteRow->hide();

    m_moreBtn = new QToolButton();
    m_moreBtn->setObjectName("InspectorMoreBtn");
    m_moreBtn->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Settings, 16));
    m_moreBtn->setToolTip(tr("更多操作"));
    m_moreBtn->setPopupMode(QToolButton::InstantPopup);

    auto* moreMenu = new QMenu(m_moreBtn);
    m_advancedAction = moreMenu->addAction(tr("高级配置"), this, &ModuleInspectorPanel::onAdvancedClicked);
    m_advancedAction->setObjectName("InspectorAdvancedAction");
    QAction* resetAction = moreMenu->addAction(tr("恢复默认参数"), this, &ModuleInspectorPanel::onResetClicked);
    resetAction->setObjectName("InspectorResetAction");
    m_moreBtn->setMenu(moreMenu);

    barLayout->addWidget(m_actionsRow);
    barLayout->addWidget(m_stateRow);
    barLayout->addWidget(m_noteRow);
    m_singleRowBottomBar = true;
    updateBottomIcons();
    updateBottomBarLayout();

    layout()->addWidget(m_bottomBar);
}

void ModuleInspectorPanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateBottomBarLayout();
    updateHeaderLayout();
}

void ModuleInspectorPanel::updateHeaderLayout() {
    if (!m_headerFrame || !m_iconLabel || !m_nameLabel)
        return;

    // 标题栏很窄时（280px 下徽标 + 耗时 + 三个按钮要占 190px），装饰性的插件图标让位给模块名：
    // 只有「图标 + 其余控件 + 名称至少留三个字加省略号的宽度」都放得下时才显示图标。
    // 名称本身横向 Ignored、不参与最小宽度，所以面板的最小宽度不随图标显隐变化，
    // 收窄到阈值以下时图标一定会让位，不会出现被最小宽度卡住的情况。
    int minimumWithIcon = m_headerFrame->layout()->minimumSize().width();
    if (m_iconLabel->isHidden())
        minimumWithIcon += m_iconLabel->width() + m_headerFrame->layout()->spacing();
    const int readableName = m_nameLabel->fontMetrics().horizontalAdvance(QStringLiteral("零零零") + QChar(0x2026));
    m_iconLabel->setVisible(!m_collapsed && m_headerFrame->width() >= minimumWithIcon + readableName);
}

bool ModuleInspectorPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_actionsRow && event->type() == QEvent::LayoutRequest) {
        updateBottomBarLayout();
        return false;
    }
    if (watched == m_headerFrame && event->type() == QEvent::LayoutRequest) {
        // 脏状态小色点、折叠等会让标题栏的尺寸提示变化，而面板宽度不变、不触发 resizeEvent。
        updateHeaderLayout();
        return false;
    }
    if (watched == m_nameLabel && event->type() == QEvent::Paint) {
        // 标题栏模块名：放不下时右侧省略。text() 始终保留完整名称（工具提示与测试都读它）。
        QStyleOption option;
        option.initFrom(m_nameLabel);
        QPainter painter(m_nameLabel);
        style()->drawPrimitive(QStyle::PE_Widget, &option, &painter, m_nameLabel);
        const QRect contents = m_nameLabel->contentsRect();
        const QString shown =
            m_nameLabel->fontMetrics().elidedText(m_nameLabel->text(), Qt::ElideRight, qMax(0, contents.width()));
        painter.setFont(m_nameLabel->font());
        painter.setPen(m_nameLabel->palette().color(m_nameLabel->foregroundRole()));
        painter.drawText(contents, m_nameLabel->alignment(), shown);
        return true;
    }
    if (watched == m_noteEdit && m_noteRow && !m_noteRow->isHidden() && event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_Escape) {
            // 放弃本次输入，恢复到最近一次提交/同步过来的备注。
            m_noteEdit->setText(m_committedNote);
            m_noteEdit->setModified(false);
            hideNoteEditor();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ModuleInspectorPanel::updateBottomBarLayout() {
    if (!m_bottomLayout || !m_stateLayout || !m_bottomBar)
        return;

    const QMargins margins = m_bottomBar->layout()->contentsMargins();
    const int singleRowWidth = m_rerunBtn->minimumSizeHint().width() + m_enabledCheck->minimumSizeHint().width() +
                               m_breakpointBtn->minimumSizeHint().width() + m_noteBtn->minimumSizeHint().width() +
                               m_moreBtn->minimumSizeHint().width() + margins.left() + margins.right() +
                               4 * BottomBarSpacing;
    // 放不进一行（窄面板或大字号）才折成两行，不让任何控件被挤出可视区。
    const bool singleRow = width() >= singleRowWidth;
    if (singleRow == m_singleRowBottomBar && m_bottomLayout->count() > 0)
        return;

    m_singleRowBottomBar = singleRow;
    clearLayoutItems(m_bottomLayout);
    clearLayoutItems(m_stateLayout);

    // 比主按钮矮的控件显式垂直居中：QBoxLayout 对有最大高度的控件默认顶对齐。
    m_bottomLayout->addWidget(m_rerunBtn);
    if (singleRow) {
        m_bottomLayout->addWidget(m_enabledCheck, 0, Qt::AlignVCenter);
        m_bottomLayout->addWidget(m_breakpointBtn, 0, Qt::AlignVCenter);
        m_bottomLayout->addWidget(m_noteBtn, 0, Qt::AlignVCenter);
        m_bottomLayout->addStretch(1);
        m_bottomLayout->addWidget(m_moreBtn, 0, Qt::AlignVCenter);
    } else {
        m_bottomLayout->addStretch(1);
        m_bottomLayout->addWidget(m_moreBtn, 0, Qt::AlignVCenter);
        m_stateLayout->addWidget(m_enabledCheck, 0, Qt::AlignVCenter);
        m_stateLayout->addWidget(m_breakpointBtn, 0, Qt::AlignVCenter);
        m_stateLayout->addWidget(m_noteBtn, 0, Qt::AlignVCenter);
        m_stateLayout->addStretch(1);
    }
    m_stateRow->setVisible(!singleRow);
    m_bottomLayout->invalidate();
    m_stateLayout->invalidate();
    m_bottomBar->updateGeometry();
    if (QLayout* mainLayout = layout()) {
        mainLayout->invalidate();
        mainLayout->activate();
    }
}

void ModuleInspectorPanel::showNoteEditor() {
    if (!m_noteRow || !m_noteRow->isHidden())
        return;
    m_noteRow->show();
    m_noteEdit->setFocus(Qt::OtherFocusReason);
    m_noteEdit->deselect();
    m_noteEdit->setCursorPosition(m_noteEdit->text().size());
}

void ModuleInspectorPanel::hideNoteEditor() {
    if (!m_noteRow || m_noteRow->isHidden())
        return;
    m_noteRow->hide();
    updateBottomIcons();
}

void ModuleInspectorPanel::commitNoteEditor() {
    if (m_noteCommitting)
        return;
    const QScopedValueRollback<bool> guard(m_noteCommitting, true);
    // 只在备注真的变了时发信号：收起编辑框引起的失焦不能再推一条空修改进撤销栈。
    const QString text = m_noteEdit->text();
    if (m_runtimeStateUpdating || text == m_committedNote) {
        m_noteEdit->setModified(false);
        return;
    }
    // 先按「已受理」记：主窗口受理后不会回同步。若它拒绝修改，它会在信号处理期间调用
    // setNoteState 回同步，那里把 m_committedNote 校正回项目里的备注、保留草稿文字。
    m_committedNote = text;
    m_noteEdit->setModified(false);
    hideNoteEditor();
    emit noteChanged(m_instanceId, text);
}

void ModuleInspectorPanel::updateBottomIcons() {
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    if (m_breakpointBtn) {
        m_breakpointBtn->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Breakpoint, 16,
                                                       m_breakpointBtn->isChecked() ? tokens.red : tokens.text3));
        m_breakpointBtn->setToolTip(m_breakpointBtn->isChecked() ? tr("断点已设置：运行到该模块时暂停")
                                                                 : tr("断点：运行到该模块时暂停"));
    }
    if (m_noteBtn) {
        const bool hasNote = !m_noteEdit->text().isEmpty();
        m_noteBtn->setIcon(
            AppIconProvider::icon(AppIconProvider::Icon::Note, 16, hasNote ? tokens.accent : tokens.text3));
        m_noteBtn->setToolTip(hasNote ? tr("备注：%1").arg(m_noteEdit->text()) : tr("添加备注"));
    }
}

void ModuleInspectorPanel::setModule(IModule* module, const QString& instanceId, const PluginInfo& info) {
    m_currentModule = module;
    m_instanceId = instanceId;
    m_currentInfo = info;
    setDirty(false);

    if (!module) {
        clear();
        return;
    }

    // 显示模块内容
    m_emptyState->setVisible(false);
    m_tabWidget->setVisible(!m_collapsed);
    m_bottomBar->setVisible(!m_collapsed);

    // 阶段 6: 仅对需要独立窗口的插件显示"高级配置"
    // N点标定、MeasurementInput、ImageScript、通信硬件插件
    // 阶7 批4复核（P1-2）：CropImage 保留整表 JSON 编辑（检查器参数区另有逐项直接编辑）
    static const QSet<QString> advancedPlugins = {
        QStringLiteral("com.deeplux.plugin.npointcalibration"), QStringLiteral("com.deeplux.plugin.measurementinput"),
        QStringLiteral("com.deeplux.plugin.imagescript"),       QStringLiteral("com.deeplux.plugin.serialport"),
        QStringLiteral("com.deeplux.plugin.tcpclient"),         QStringLiteral("com.deeplux.plugin.tcpserver"),
        QStringLiteral("com.deeplux.plugin.plcread"),           QStringLiteral("com.deeplux.plugin.plcwrite"),
        QStringLiteral("com.deeplux.plugin.plccommunicate"),    QStringLiteral("com.deeplux.plugin.strformat"),
        QStringLiteral("com.deeplux.plugin.cropimage"),
    };
    if (m_advancedAction) {
        m_advancedAction->setVisible(advancedPlugins.contains(module->moduleId()));
    }

    // 更新标题（放不下时标题只画省略号，完整名称放工具提示）
    m_nameLabel->setText(module->name());
    m_nameLabel->setToolTip(module->name());
    m_statusLabel->setText(tr("就绪"));
    m_statusLabel->setStyleSheet(QString());
    m_lastStatusBadgeState = -1;
    m_elapsedLabel->clear();
    m_iconLabel->setPixmap(module->icon().pixmap(20, 20));

    // 更新参数页 — 先设置 PluginInfo（含 ui.parameters），再设置模块
    setInputPortBindings({});
    m_propertyPanel->setPluginInfo(info);
    m_propertyPanel->setModule(module, instanceId);

    // 清空结果
    clearResultCards();
}

void ModuleInspectorPanel::setInputPortBindings(const QList<InputPortBindingInfo>& bindings) {
    if (!m_inputSourceFrame || !m_inputSourceLayout) {
        return;
    }

    auto populateCombo = [](QComboBox* combo, const InputPortBindingInfo& binding) {
        if (!combo) {
            return;
        }
        const QSignalBlocker blocker(combo);
        combo->clear();
        combo->addItem(tr("自动（默认顺序流）"), QStringList{QString(), QString()});
        int selectedIndex = 0;
        for (const InputSourceOption& opt : binding.options) {
            const int idx = combo->count();
            combo->addItem(opt.label, QStringList{opt.fromModuleId, opt.fromPortId});
            if (!binding.currentFromModuleId.isEmpty() && opt.fromModuleId == binding.currentFromModuleId &&
                opt.fromPortId == binding.currentFromPortId) {
                selectedIndex = idx;
            }
        }
        combo->setCurrentIndex(selectedIndex);
        if (binding.currentSummary.size() > 1) {
            combo->setToolTip(tr("当前多路输入：%1").arg(binding.currentSummary.join(QStringLiteral("，"))));
        } else if (combo->currentIndex() > 0) {
            combo->setToolTip(combo->currentText());
        } else {
            combo->setToolTip(tr("选择上游模块或裁剪区域作为此输入端口的数据来源（无需切画布连线）"));
        }
    };

    auto clearInputSourceRows = [this]() {
        // 延后销毁旧行控件，避免在 QComboBox::activated 调用栈内同步 delete 控件导致 UAF。
        while (m_inputSourceLayout->rowCount() > 0) {
            const QFormLayout::TakeRowResult taken = m_inputSourceLayout->takeRow(0);
            for (QLayoutItem* item : {taken.labelItem, taken.fieldItem}) {
                if (!item) {
                    continue;
                }
                if (QWidget* w = item->widget()) {
                    w->setObjectName(QString());
                    w->hide();
                    w->setParent(nullptr);
                    w->deleteLater();
                }
                delete item;
            }
        }
        m_inputSourceRows.clear();
    };

    if (bindings.isEmpty() || !m_currentModule) {
        clearInputSourceRows();
        m_inputSourceFrame->setVisible(false);
        return;
    }

    bool canUpdateInPlace = (m_inputSourceRows.size() == bindings.size());
    for (int i = 0; canUpdateInPlace && i < bindings.size(); ++i) {
        const InputSourceRowWidgets& row = m_inputSourceRows.at(i);
        const bool needsSummary = (bindings.at(i).currentSummary.size() > 1);
        if (row.portId != bindings.at(i).portId || !row.combo || bool(row.summaryLabel) != needsSummary) {
            canUpdateInPlace = false;
        }
    }
    if (canUpdateInPlace) {
        for (int i = 0; i < bindings.size(); ++i) {
            const InputPortBindingInfo& binding = bindings.at(i);
            const InputSourceRowWidgets& row = m_inputSourceRows.at(i);
            populateCombo(row.combo, binding);
            if (row.summaryLabel) {
                row.summaryLabel->setText(tr("已连接 %1 路：%2")
                                              .arg(binding.currentSummary.size())
                                              .arg(binding.currentSummary.join(QStringLiteral(" + "))));
            }
        }
        m_inputSourceFrame->setVisible(true);
        return;
    }

    clearInputSourceRows();

    for (const InputPortBindingInfo& binding : bindings) {
        auto* combo = new QComboBox(m_inputSourceFrame);
        combo->setObjectName(QStringLiteral("InspectorInputSourceCombo_%1").arg(binding.portId));
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(10);
        populateCombo(combo, binding);

        const QString portId = binding.portId;
        connect(combo, QOverload<int>::of(&QComboBox::activated), this, [this, combo, portId](int index) {
            if (index < 0 || m_instanceId.isEmpty()) {
                return;
            }
            const QStringList payload = combo->itemData(index).toStringList();
            const QString fromMod = payload.value(0);
            const QString fromPort = payload.value(1);
            emit inputSourceChanged(m_instanceId, portId, fromMod, fromPort);
        });

        const QString rowLabel = binding.portLabel.isEmpty() ? binding.portId : binding.portLabel;
        m_inputSourceLayout->addRow(rowLabel, combo);

        InputSourceRowWidgets rowWidgets;
        rowWidgets.portId = binding.portId;
        rowWidgets.combo = combo;
        if (binding.currentSummary.size() > 1) {
            auto* summaryLabel = new QLabel(tr("已连接 %1 路：%2")
                                                .arg(binding.currentSummary.size())
                                                .arg(binding.currentSummary.join(QStringLiteral(" + "))),
                                            m_inputSourceFrame);
            summaryLabel->setObjectName(QStringLiteral("InspectorFieldLabel"));
            summaryLabel->setWordWrap(true);
            m_inputSourceLayout->addRow(QString(), summaryLabel);
            rowWidgets.summaryLabel = summaryLabel;
        }
        m_inputSourceRows.append(std::move(rowWidgets));
    }

    m_inputSourceFrame->setVisible(true);
}

void ModuleInspectorPanel::setOutput(const ImageData& output, bool success, int elapsedMs) {
    setDirty(false);
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    const int statusState = success ? 1 : 0;
    if (m_lastStatusBadgeState != statusState) {
        const LayoutMetrics metrics = ThemeManager::layoutMetrics();
        const QString badge =
            QStringLiteral("border-radius: %1px; padding: 1px 6px; font-size: %2px; font-weight: 600;")
                .arg(metrics.badgeRadius)
                .arg(metrics.baseFontSize);
        if (success) {
            // 文案 + 颜色双重编码，灰度下仍可辨认。
            m_statusLabel->setText(tr("成功"));
            m_statusLabel->setStyleSheet(
                QStringLiteral("color: %1; background-color: %2; %3").arg(tokens.green, tokens.greenDim, badge));
        } else {
            m_statusLabel->setText(tr("失败"));
            m_statusLabel->setStyleSheet(
                QStringLiteral("color: %1; background-color: %2; %3").arg(tokens.red, tokens.redDim, badge));
        }
        m_lastStatusBadgeState = statusState;
    }
    m_elapsedLabel->setText(tr("%1 ms").arg(elapsedMs));

    if (!success) {
        // P1: 模块失败时显示错误原因
        clearResultCards();
        const QMap<QString, QVariant> all = output.allData();
        QString errorMsg = all.value("error").toString();
        if (errorMsg.isEmpty())
            errorMsg = all.value("error_message").toString();
        if (errorMsg.isEmpty())
            errorMsg = tr("执行失败，请查看日志获取详细信息");

        QFrame* group = new QFrame(m_resultsContent);
        group->setObjectName(QStringLiteral("InspectorGroup"));
        auto* groupLayout = new QVBoxLayout(group);
        groupLayout->setContentsMargins(0, 0, 0, 0);
        groupLayout->setSpacing(0);
        QLabel* groupHeader = new QLabel(tr("错误"), group);
        groupHeader->setObjectName(QStringLiteral("InspectorGroupHeader"));
        groupLayout->addWidget(groupHeader);
        QWidget* groupBody = new QWidget(group);
        groupBody->setObjectName(QStringLiteral("InspectorGroupBody"));
        auto* bodyLayout = new QVBoxLayout(groupBody);
        bodyLayout->setContentsMargins(11, 10, 11, 11);
        bodyLayout->setSpacing(6);
        groupLayout->addWidget(groupBody);

        // 失败原因作为字段值暴露，保持「值都在 InspectorFieldValue 上」的统一查询方式。
        QWidget* row = new QWidget(groupBody);
        auto* rowLayout = new QVBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(2);
        QLabel* nameLabel = new QLabel(tr("错误"), row);
        nameLabel->setObjectName(QStringLiteral("InspectorFieldLabel"));
        // 错误信息同样用可任意折行的值标签：无空格的长错误串不能撑宽结果内容。
        auto* errorLabel = new InspectorValueLabel(errorMsg, row);
        errorLabel->setObjectName(QStringLiteral("InspectorFieldValue"));
        errorLabel->setToolTip(errorMsg);
        errorLabel->setProperty("fieldLabel", tr("错误"));
        errorLabel->setStyleSheet(QStringLiteral("color: %1;").arg(tokens.red));
        rowLayout->addWidget(nameLabel);
        rowLayout->addWidget(errorLabel);
        bodyLayout->addWidget(row);

        if (m_resultsLayout) {
            m_resultsLayout->insertWidget(m_resultsLayout->count() - 1, group);
        }
    } else {
        refreshResults(output);
    }
}

void ModuleInspectorPanel::setDirty(bool dirty) {
    m_dirty = dirty;
    // 脏状态使用标题栏小色点指示，不再用文字
    if (m_dirtyDot) {
        m_dirtyDot->setVisible(dirty);
    }
    if (dirty) {
        m_statusLabel->clear();
        m_statusLabel->setStyleSheet(QString());
        m_lastStatusBadgeState = -1;
        m_elapsedLabel->clear();
        clearResultCards();
    }
}

void ModuleInspectorPanel::clear() {
    m_currentModule = nullptr;
    m_instanceId.clear();
    m_currentInfo = PluginInfo{};

    m_emptyState->setVisible(!m_collapsed);
    m_tabWidget->setVisible(false);
    m_bottomBar->setVisible(false);

    m_nameLabel->setText(tr("检查器"));
    m_nameLabel->setToolTip(QString());
    m_statusLabel->clear();
    m_statusLabel->setStyleSheet(QString());
    m_lastStatusBadgeState = -1;
    m_elapsedLabel->clear();
    m_iconLabel->clear();
    clearResultCards();
    setDirty(false);
    setInputPortBindings({});

    m_propertyPanel->clear();
}

void ModuleInspectorPanel::setPinned(bool pinned) {
    m_pinned = pinned;
    m_pinBtn->blockSignals(true);
    m_pinBtn->setChecked(pinned);
    m_pinBtn->setToolTip(pinned ? tr("取消固定") : tr("固定当前模块"));
    m_pinBtn->blockSignals(false);
}

void ModuleInspectorPanel::showParamsTab() {
    if (m_tabWidget) {
        m_tabWidget->setCurrentIndex(0); // 参数页 = index 0
    }
}

void ModuleInspectorPanel::setLayoutMode(LayoutMode mode) {
    if (m_layoutMode == mode) {
        return;
    }
    m_layoutMode = mode;

    const LayoutMetrics metrics = ThemeManager::layoutMetrics();
    switch (mode) {
    case LayoutMode::Docked:
        // 停靠模式：回到 splitter 中
        if (m_originalParent) {
            setParent(m_originalParent);
        }
        setWindowFlags(Qt::Widget);
        setMaximumWidth(metrics.inspectorMaxWidth);
        setMinimumHeight(0);
        setMinimumWidth(metrics.inspectorMinWidth);
        onCollapseToggled(false);
        updateCollapsedState();
        show();
        break;
    case LayoutMode::Collapsed:
        // P1-3: 折叠模式 — 同步最小宽度和 m_collapsed 状态
        setMinimumWidth(32);
        setMaximumWidth(32);
        onCollapseToggled(true);
        break;
    case LayoutMode::Floating:
        // 浮动模式：脱离 splitter，变为独立工具窗口
        if (!m_originalParent) {
            m_originalParent = parentWidget();
        }
        setParent(nullptr);
        setWindowFlags(Qt::Tool); // P2: 标准工具窗口，有标题栏可拖动
        setWindowTitle(tr("模块检查器"));
        setMaximumWidth(metrics.inspectorMaxWidth);
        setMinimumSize(280, 400);
        resize(300, 500);
        updateCollapsedState();
        show();
        break;
    }
}

void ModuleInspectorPanel::applyTheme(bool isDark) {
    m_isDarkTheme = isDark;
    m_lastStatusBadgeState = -1;
    updateBottomIcons();
    const ThemeTokens tokens = ThemeManager::tokens(isDark);
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();
    if (m_inputSourceFrame) {
        m_inputSourceFrame->setStyleSheet(
            QStringLiteral("QFrame#InspectorInputSourceGroup { background-color: %1; border-bottom: 1px solid %2; }"
                           "QLabel#InspectorInputSourceHeader { color: %3; font-size: %4px; font-weight: 600; "
                           "background: transparent; }")
                .arg(tokens.raised, tokens.borderSoft, tokens.text2, QString::number(metrics.baseFontSize - 1)));
    }
    if (m_resultsContent) {
        // 设计稿 .group / .result：分组卡片带 raised 底、1px 描边与控件圆角；
        // 主结果用 panel 底 + 琥珀描边，与普通字段行区分。
        m_resultsContent->setStyleSheet(
            QString(
                "QScrollArea#InspectorResultsScroll, QWidget#InspectorResultsContent { background: transparent; "
                "border: none; }"
                "QFrame#InspectorGroup { background-color: %1; border: 1px solid %2; border-radius: %3px; }"
                "QLabel#InspectorGroupHeader { color: %4; font-size: %5px; font-weight: 600; "
                "padding: 8px 12px; border-bottom: 1px solid %6; background: transparent; }"
                "QWidget#InspectorGroupBody { background: transparent; }"
                "QLabel#InspectorFieldLabel { color: %7; font-size: %8px; background: transparent; }"
                "QLabel#InspectorFieldValue { color: %4; font-family: %9; font-size: %8px; background: transparent; }")
                .arg(tokens.raised, tokens.border, QString::number(metrics.controlRadius), tokens.text1,
                     QString::number(metrics.baseFontSize - 1), tokens.borderSoft, tokens.text2,
                     QString::number(metrics.baseFontSize - 1), ThemeManager::monoFamily()) +
            QString("QFrame#InspectorPrimaryResult { background-color: %1; border: 1px solid %2; "
                    "border-radius: %3px; }"
                    "QLabel#InspectorPrimaryKey { color: %4; font-size: %5px; background: transparent; }"
                    "QLabel#InspectorPrimaryValue { color: %6; font-family: %7; font-size: 22px; font-weight: 600; "
                    "background: transparent; }"
                    "QLabel#InspectorPrimaryUnit { color: %4; font-size: %5px; background: transparent; }")
                .arg(tokens.panel, tokens.amberBorder, QString::number(metrics.controlRadius), tokens.text2,
                     QString::number(metrics.baseFontSize - 1), tokens.amber, ThemeManager::monoFamily()));
    }
    if (m_dirtyDot) {
        m_dirtyDot->setStyleSheet(QStringLiteral("background-color: %1; border-radius: 5px;").arg(tokens.amber));
    }
    if (m_statusLabel && !m_statusLabel->text().isEmpty()) {
        const bool failed = m_statusLabel->text() == tr("失败");
        const QString badgeFg = failed ? tokens.red : tokens.green;
        const QString badgeBg = failed ? tokens.redDim : tokens.greenDim;
        m_statusLabel->setStyleSheet(
            QStringLiteral("color: %1; background-color: %2; border-radius: %3px; padding: 1px 6px; "
                           "font-size: %4px; font-weight: 600;")
                .arg(badgeFg, badgeBg, QString::number(metrics.badgeRadius), QString::number(metrics.baseFontSize)));
    }
    if (m_propertyPanel) {
        m_propertyPanel->applyTheme(isDark);
    }
}

void ModuleInspectorPanel::setRuntimeState(bool enabled, bool breakpoint, const QString& note) {
    m_runtimeStateUpdating = true;
    if (m_enabledCheck)
        m_enabledCheck->setChecked(enabled);
    if (m_breakpointBtn)
        m_breakpointBtn->setChecked(breakpoint);
    if (m_noteEdit)
        m_noteEdit->setText(note);
    m_committedNote = note;
    updateBottomIcons();
    m_runtimeStateUpdating = false;
}

void ModuleInspectorPanel::setEnabledState(bool enabled) {
    if (!m_enabledCheck)
        return;
    m_runtimeStateUpdating = true;
    m_enabledCheck->setChecked(enabled);
    m_runtimeStateUpdating = false;
}

void ModuleInspectorPanel::setBreakpointState(bool breakpoint) {
    if (!m_breakpointBtn)
        return;
    m_runtimeStateUpdating = true;
    m_breakpointBtn->setChecked(breakpoint);
    m_runtimeStateUpdating = false;
}

void ModuleInspectorPanel::setNoteState(const QString& note) {
    if (!m_noteEdit)
        return;
    if (m_noteCommitting) {
        // 提交信号处理期间到达的回同步 = 这次修改被拒绝（主窗口只在拒绝时回同步）：
        // 项目里的备注没有变。这里直接返回、不动编辑框文字，用户刚输入的草稿原样保留；
        // 只把「已提交值」校正回项目里的备注，用户原样重试时才会再发一次信号。
        m_committedNote = note;
        return;
    }
    if (m_noteEdit->isModified())
        return;
    m_runtimeStateUpdating = true;
    m_noteEdit->setText(note);
    m_committedNote = note;
    updateBottomIcons();
    m_runtimeStateUpdating = false;
}

void ModuleInspectorPanel::refreshFromModule() {
    if (!m_currentModule) {
        return;
    }
    // 重新从当前模块读取参数，用于撤销/重做后同步显示
    m_propertyPanel->setPluginInfo(m_currentInfo);
    m_propertyPanel->setModule(m_currentModule, m_instanceId);
}

void ModuleInspectorPanel::refreshResults(const ImageData& output) {
    clearResultCards();
    const QMap<QString, QVariant> all = output.allData();
    if ((!output.isValid() && all.isEmpty()) || !m_resultsLayout) {
        return;
    }

    const QJsonObject uiResults = m_currentInfo.ui.value("results").toObject();

    // 根据 ui.results 中的 order 字段排序
    QList<QPair<int, QString>> ordered;
    QStringList unordered;
    for (auto it = all.constBegin(); it != all.constEnd(); ++it) {
        const QString& key = it.key();
        // 跳过图像数据本身（不重复显示）
        if (key == "image" || key == "qimage" || key == "pixmap") {
            continue;
        }
        QJsonObject meta = uiResults.value(key).toObject();
        if (meta.contains("order")) {
            ordered.append({meta.value("order").toInt(), key});
        } else {
            unordered.append(key);
        }
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const QPair<int, QString>& a, const QPair<int, QString>& b) { return a.first < b.first; });

    QStringList sortedKeys;
    for (const auto& p : ordered) {
        sortedKeys.append(p.second);
    }
    sortedKeys.append(unordered);

    // 设计稿 .group：一张带标题的分组卡片包住字段行。
    QFrame* group = new QFrame(m_resultsContent);
    group->setObjectName(QStringLiteral("InspectorGroup"));
    auto* groupLayout = new QVBoxLayout(group);
    groupLayout->setContentsMargins(0, 0, 0, 0);
    groupLayout->setSpacing(0);

    QLabel* groupHeader = new QLabel(tr("运行结果"), group);
    groupHeader->setObjectName(QStringLiteral("InspectorGroupHeader"));
    groupLayout->addWidget(groupHeader);

    QWidget* groupBody = new QWidget(group);
    groupBody->setObjectName(QStringLiteral("InspectorGroupBody"));
    auto* bodyLayout = new QVBoxLayout(groupBody);
    bodyLayout->setContentsMargins(11, 10, 11, 11);
    bodyLayout->setSpacing(8);
    groupLayout->addWidget(groupBody);
    // 插到末尾弹簧之前，保证内容从顶部开始堆叠。
    m_resultsLayout->insertWidget(m_resultsLayout->count() - 1, group);

    const auto addField = [this, bodyLayout](const QString& label, const QString& value) {
        bodyLayout->addWidget(createResultFieldRow(label, value));
    };
    bool primaryShown = false;

    if (m_currentModule && m_currentModule->moduleId() == QLatin1String("com.deeplux.plugin.grabimage")) {
        addField(tr("图像尺寸"), tr("%1 × %2").arg(output.width()).arg(output.height()));
        addField(tr("通道数"), QString::number(output.channels()));

        const auto cloud = MeasurementData::pointCloudRef(output, nullptr);
        if (cloud) {
            addField(tr("3D 点数"), QString::number(cloud->points.size()));
            Eigen::Vector3d minimum;
            Eigen::Vector3d maximum;
            bool hasFinitePoint = false;
            for (const Eigen::Vector3d& point : cloud->points) {
                if (!point.allFinite())
                    continue;
                if (!hasFinitePoint) {
                    minimum = maximum = point;
                    hasFinitePoint = true;
                } else {
                    minimum = minimum.cwiseMin(point);
                    maximum = maximum.cwiseMax(point);
                }
            }
            if (hasFinitePoint) {
                const auto formatPoint = [](const Eigen::Vector3d& point) {
                    return QStringLiteral("(%1, %2, %3)")
                        .arg(point.x(), 0, 'g', 15)
                        .arg(point.y(), 0, 'g', 15)
                        .arg(point.z(), 0, 'g', 15);
                };
                addField(tr("3D AABB 最小值"), formatPoint(minimum));
                addField(tr("3D AABB 最大值"), formatPoint(maximum));
            } else {
                addField(tr("3D AABB"), tr("无有效点"));
            }
        }
    }

    // 如果没有 ui.results 描述，通过 allData() 显示原始键值
    for (const QString& key : sortedKeys) {
        if (key == QLatin1String(MeasurementKeys::PointCloud))
            continue;
        QVariant value = all.value(key);

        // 获取元数据描述
        QJsonObject meta = uiResults.value(key).toObject();
        const QString rawLabel = meta.value("label").toString(key);
        const QString unit = meta.value("unit").toString();
        QString labelText = rawLabel;
        if (!unit.isEmpty()) {
            labelText = QString("%1 (%2)").arg(rawLabel, unit);
        }

        // 格式化值
        int precision = meta.value("precision").toInt(-1);
        QString valueText;
        if (value.canConvert<double>() && precision >= 0) {
            valueText = QString::number(value.toDouble(), 'f', precision);
        } else if (value.userType() == qMetaTypeId<QString>()) {
            // Qt6 实测：QString 的 QVariant 对 QVariantList 的 canConvert 误判为真，
            // toList() 把字符串拆成逐字符列表 → 字符串值被错误渲染成「[N 项]」摘要
            // （CI qt6 testLongResultValuesStayVisible 红）。字符串必须先按严格类型走 toString。
            valueText = value.toString();
        } else if (value.canConvert<QVariantList>()) {
            // 复杂值（大数组）只显示摘要
            QVariantList list = value.toList();
            valueText = tr("[%1 项]").arg(list.size());
        } else {
            valueText = value.toString();
        }

        const bool isMeasurement = value.canConvert<double>() && precision >= 0;
        // 设计稿 .result：首个测量值放大号结果卡，其余作为字段行。
        if (isMeasurement && !primaryShown) {
            bodyLayout->addWidget(createPrimaryResultCard(rawLabel, valueText, unit));
            primaryShown = true;
        } else {
            addField(labelText, valueText);
        }
    }

    // 公差与 OK/NG 只取模块真实数据：ui.parameters 中的规格参数当前值 + 输出中的 is_pass。
    // 没有真实数据时两组都不显示，绝不编造公差范围。
    const QJsonObject specParams = m_currentInfo.ui.value(QStringLiteral("parameters")).toObject();
    QJsonObject currentParams;
    if (m_currentModule) {
        currentParams = m_currentModule->currentParams();
    }
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    for (auto it = specParams.constBegin(); it != specParams.constEnd(); ++it) {
        const QString key = it.key();
        const QString lowered = key.toLower();
        const bool isSpec = lowered.contains(QStringLiteral("spec")) || lowered.contains(QStringLiteral("tolerance")) ||
                            key.contains(QStringLiteral("公差")) || key.contains(QStringLiteral("上限")) ||
                            key.contains(QStringLiteral("下限"));
        if (!isSpec || !currentParams.contains(key)) {
            continue;
        }
        const QJsonValue value = currentParams.value(key);
        if (!value.isDouble()) {
            continue;
        }
        const QString label = it.value().toObject().value(QStringLiteral("label")).toString(key);
        const QString toleranceText = QStringLiteral("≤ %1  %2").arg(QString::number(value.toDouble(), 'f', 3), label);
        addField(tr("公差"), toleranceText);
        break;
    }
    Q_UNUSED(tokens)

    if (all.contains(QStringLiteral("is_pass"))) {
        const bool pass = all.value(QStringLiteral("is_pass")).toBool();
        bodyLayout->addWidget(createResultVerdictRow(pass ? QStringLiteral("OK") : QStringLiteral("NG"), pass));
    }
}

void ModuleInspectorPanel::updateCollapsedState() {
    if (m_collapsed) {
        if (m_emptyState)
            m_emptyState->setVisible(false);
        m_tabWidget->setVisible(false);
        m_bottomBar->setVisible(false);
        if (m_nameLabel)
            m_nameLabel->setVisible(false);
        if (m_statusLabel)
            m_statusLabel->setVisible(false);
        if (m_elapsedLabel)
            m_elapsedLabel->setVisible(false);
        if (m_dirtyDot)
            m_dirtyDot->setVisible(false);
        if (m_pinBtn)
            m_pinBtn->setVisible(false);
        updateHeaderLayout();
        // 高: 折叠时隐藏关闭按钮，只保留展开按钮，避免 32px 内重叠
        if (m_closeBtn)
            m_closeBtn->setVisible(false);
    } else {
        if (m_emptyState)
            m_emptyState->setVisible(!m_currentModule);
        if (m_currentModule) {
            m_tabWidget->setVisible(true);
            m_bottomBar->setVisible(true);
        }
        if (m_nameLabel)
            m_nameLabel->setVisible(true);
        if (m_statusLabel)
            m_statusLabel->setVisible(true);
        if (m_elapsedLabel)
            m_elapsedLabel->setVisible(true);
        // 中: 脏状态恢复时用 m_dirty 而非无条件 true
        if (m_dirtyDot)
            m_dirtyDot->setVisible(m_dirty);
        if (m_pinBtn)
            m_pinBtn->setVisible(true);
        updateHeaderLayout();
        if (m_closeBtn)
            m_closeBtn->setVisible(true);
    }
}

// ===== Slots =====

void ModuleInspectorPanel::onPinToggled(bool checked) {
    m_pinned = checked;
    m_pinBtn->setToolTip(checked ? tr("取消固定") : tr("固定当前模块"));
    emit pinChanged(checked);
}

void ModuleInspectorPanel::onCollapseToggled(bool collapsed) {
    setCollapsed(collapsed);
}

void ModuleInspectorPanel::setCollapsed(bool collapsed) {
    if (m_collapsed == collapsed)
        return;
    m_collapsed = collapsed;
    m_collapseBtn->setIcon(AppIconProvider::icon(
        collapsed ? AppIconProvider::Icon::ChevronLeft : AppIconProvider::Icon::ChevronRight, 16));
    // 高: 手动折叠时调整自身宽度
    if (collapsed) {
        setMaximumWidth(32);
        setMinimumWidth(32);
    } else {
        const LayoutMetrics metrics = ThemeManager::layoutMetrics();
        setMaximumWidth(metrics.inspectorMaxWidth);
        setMinimumWidth(metrics.inspectorMinWidth);
    }
    updateCollapsedState();
    // 通知 MainWindow 重分配 splitter 空间
    emit collapseToggled(collapsed);
}

void ModuleInspectorPanel::onCloseClicked() {
    emit closeRequested();
}

void ModuleInspectorPanel::onRerunClicked() {
    emit rerunRequested();
}

void ModuleInspectorPanel::onResetClicked() {
    if (!m_currentModule) {
        return;
    }
    // P1-7: 发单个 resetDefaultsRequested 信号，由 MainWindow 用 beginMacro/endMacro 批量推入撤销栈
    emit resetDefaultsRequested(m_instanceId);
    // 刷新面板显示
    m_propertyPanel->setModule(m_currentModule, m_instanceId);
}

void ModuleInspectorPanel::onAdvancedClicked() {
    emit advancedConfigRequested(m_instanceId);
}

void ModuleInspectorPanel::onParamChanged(const QString& /*moduleId*/, const QString& key, const QVariant& value) {
    emit paramsChanged(m_instanceId, key, value);
}

void ModuleInspectorPanel::onViewportInputRequested(const QString& /*moduleId*/, const QString& key) {
    emit viewportInputRequested(m_instanceId, key);
}

} // namespace DeepLux

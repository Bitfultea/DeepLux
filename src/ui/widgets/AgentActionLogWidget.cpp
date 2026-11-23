#include "AgentActionLogWidget.h"

#include "../ThemeManager.h"
#include "AppIconProvider.h"

#include <QBrush>
#include <QColor>
#include <QDateTime>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QPushButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace DeepLux {

namespace {

void styleResultCell(QTableWidgetItem* item, const QString& result, const ThemeTokens& tokens) {
    const QString text = result.toLower();
    QString fg = tokens.text2;
    QString dimBase = tokens.track;
    qreal alpha = 0.14;
    if (text.contains("error") || text.contains("fail") || text.contains("denied")) {
        fg = tokens.red;
        dimBase = tokens.red;
    } else if (text.contains("warn") || text.contains("pending")) {
        fg = tokens.warn;
        dimBase = tokens.warn;
    } else if (text.contains("ok") || text.contains("success") || text.contains("applied")) {
        fg = tokens.green;
        dimBase = tokens.green;
    } else if (!text.isEmpty()) {
        fg = tokens.accent;
        dimBase = tokens.accent;
    }
    QColor background(dimBase);
    background.setAlphaF(alpha);
    item->setForeground(QColor(fg));
    item->setBackground(QBrush(background));
    item->setFont(QFont(ThemeManager::monoFamily(), ThemeManager::layoutMetrics().baseFontSize - 2));
    item->setTextAlignment(Qt::AlignCenter);
    item->setToolTip(result);
}

} // namespace

AgentActionLogWidget::AgentActionLogWidget(QWidget* parent) : QWidget(parent) {
    setupUi();
}

AgentActionLogWidget::~AgentActionLogWidget() = default;

void AgentActionLogWidget::setupUi() {
    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(6, 6, 6, 6);
    mainLayout->setSpacing(4);

    m_table = new QTableWidget(this);
    m_table->setObjectName("AgentActionLogTable");
    m_table->setColumnCount(7);
    m_table->setHorizontalHeaderLabels(QStringList() << tr("时间") << tr("主体") << tr("动作") << tr("耗时")
                                                     << tr("结果") << tr("错误类别") << tr("参数"));
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    const int tableTextHeight = m_table->fontMetrics().height();
    m_table->horizontalHeader()->setMinimumHeight(qMax(30, tableTextHeight + 10));
    m_table->verticalHeader()->setDefaultSectionSize(qMax(26, tableTextHeight + 6));

    auto* btnLayout = new QHBoxLayout();
    m_undoButton = new QPushButton(tr("撤销最近操作"), this);
    m_undoButton->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Undo, 16, QColor("#FFFFFF")));
    m_clearButton = new QPushButton(tr("清空"), this);
    m_clearButton->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Clear, 16, QColor("#FFFFFF")));
    const int buttonHeight = qMax(28, m_undoButton->fontMetrics().height() + 8);
    m_undoButton->setMinimumHeight(buttonHeight);
    m_clearButton->setMinimumHeight(buttonHeight);
    btnLayout->addStretch();
    btnLayout->addWidget(m_undoButton);
    btnLayout->addWidget(m_clearButton);

    mainLayout->addWidget(m_table);
    mainLayout->addLayout(btnLayout);

    connect(m_undoButton, &QPushButton::clicked, this, &AgentActionLogWidget::onUndoClicked);
    connect(m_clearButton, &QPushButton::clicked, this, &AgentActionLogWidget::onClearClicked);

    applyTheme(false);
}

void AgentActionLogWidget::addEntry(const AgentActionLogEntry& entry) {
    int row = m_table->rowCount();
    m_table->insertRow(row);
    m_entries.append(entry);

    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    const int smallFont = ThemeManager::layoutMetrics().baseFontSize - 2;
    auto* timeItem = new QTableWidgetItem(entry.timestamp.toString("hh:mm:ss"));
    timeItem->setForeground(QColor(tokens.text3));
    timeItem->setFont(QFont(ThemeManager::monoFamily(), smallFont));
    m_table->setItem(row, 0, timeItem);
    m_table->setItem(row, 1, new QTableWidgetItem(entry.actor));
    m_table->setItem(row, 2, new QTableWidgetItem(entry.action));
    auto* durationItem =
        new QTableWidgetItem(entry.durationMs >= 0 ? tr("%1 ms").arg(entry.durationMs) : QStringLiteral("—"));
    durationItem->setFont(QFont(ThemeManager::monoFamily(), smallFont));
    durationItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_table->setItem(row, 3, durationItem);
    auto* resultItem = new QTableWidgetItem(entry.result);
    styleResultCell(resultItem, entry.result, tokens);
    m_table->setItem(row, 4, resultItem);
    m_table->setItem(row, 5, new QTableWidgetItem(entry.errorCategory));
    m_table->setItem(row, 6, new QTableWidgetItem(entry.params));

    m_table->scrollToBottom();
}

void AgentActionLogWidget::updateEntryResult(int row, const QString& result) {
    if (row < 0 || row >= m_table->rowCount())
        return;
    auto* resultItem = new QTableWidgetItem(result);
    styleResultCell(resultItem, result, ThemeManager::tokens(m_isDarkTheme));
    m_table->setItem(row, 4, resultItem);
    if (row < m_entries.size()) {
        m_entries[row].result = result;
    }
}

void AgentActionLogWidget::onUndoClicked() {
    int row = m_table->currentRow();
    if (row >= 0) {
        emit undoRequested(row);
    }
}

void AgentActionLogWidget::onClearClicked() {
    m_table->setRowCount(0);
    m_entries.clear();
    emit clearRequested();
}

void AgentActionLogWidget::applyTheme(bool isDark) {
    m_isDarkTheme = isDark;
    const ThemeTokens tokens = ThemeManager::tokens(isDark);
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();
    const QString onAccent = isDark ? tokens.page : QStringLiteral("#ffffff");

    setStyleSheet(QString("background-color: %1; color: %2;").arg(tokens.panel, tokens.text1));
    m_table->setStyleSheet(
        QString("QTableWidget { background-color: %1; alternate-background-color: %2; color: %3; border: 1px solid %4; "
                "border-radius: %5px; gridline-color: %6; font-size: %7px; }"
                "QTableWidget::item { color: %3; border-bottom: 1px solid %6; }"
                "QTableWidget::item:selected { background-color: %8; color: %9; }"
                "QHeaderView::section { background-color: %2; color: %3; padding: 5px; border: none; "
                "font-size: %7px; }"
                "QTableCornerButton::section { background-color: %2; border: none; }")
            .arg(tokens.panel, tokens.panel, tokens.text1, tokens.border, QString::number(metrics.controlRadius),
                 tokens.borderSoft, QString::number(metrics.baseFontSize), tokens.accent, onAccent));

    const QString buttonStyle =
        QString("QPushButton { background-color: %1; color: %2; padding: 4px 12px; "
                "border-radius: %3px; }"
                "QPushButton:hover { background-color: %4; color: %2; }")
            .arg(tokens.accent, onAccent, QString::number(metrics.controlRadius), tokens.accentBorder);
    m_undoButton->setStyleSheet(buttonStyle);
    m_clearButton->setStyleSheet(buttonStyle);
}

} // namespace DeepLux

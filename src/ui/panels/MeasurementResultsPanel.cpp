#include "MeasurementResultsPanel.h"

#include "../ThemeManager.h"

#include <QAbstractItemView>
#include <QColor>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <cmath>

namespace DeepLux {

namespace {

enum ColumnIndex { ColModule = 0, ColRegion, ColLabel, ColValue, ColUnit, ColTolerance, ColPass, ColCount };

QString formatMeasurementValue(const QVariant& value) {
    if (!value.isValid() || value.isNull()) {
        return QStringLiteral("-");
    }
    const int typeId = value.userType();
    if (typeId == QMetaType::Bool) {
        return value.toBool() ? QStringLiteral("是") : QStringLiteral("否");
    }
    if (typeId == QMetaType::Int || typeId == QMetaType::UInt || typeId == QMetaType::LongLong ||
        typeId == QMetaType::ULongLong) {
        return QString::number(value.toLongLong());
    }
    if (typeId == QMetaType::Double || typeId == QMetaType::Float) {
        const double num = value.toDouble();
        if (!std::isfinite(num)) {
            return QStringLiteral("-");
        }
        return QString::number(num, 'g', 6);
    }
    return value.toString();
}

QString formatTolerance(const MeasurementItem& item) {
    if (item.tolMin.has_value() && item.tolMax.has_value()) {
        return QStringLiteral("[%1, %2]")
            .arg(QString::number(*item.tolMin, 'g', 5), QString::number(*item.tolMax, 'g', 5));
    }
    if (item.tolMax.has_value()) {
        return QStringLiteral("≤ %1").arg(QString::number(*item.tolMax, 'g', 5));
    }
    if (item.tolMin.has_value()) {
        return QStringLiteral("≥ %1").arg(QString::number(*item.tolMin, 'g', 5));
    }
    return QStringLiteral("-");
}

} // namespace

MeasurementResultsPanel::MeasurementResultsPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("MeasurementResultsTab"));
    setupUi();
    applyTheme(true);
    updateOverallHeader();
}

void MeasurementResultsPanel::setupUi() {
    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    auto* headerBar = new QWidget(this);
    headerBar->setObjectName(QStringLiteral("MeasurementResultsHeader"));
    headerBar->setFixedHeight(32);
    auto* headerLayout = new QHBoxLayout(headerBar);
    headerLayout->setContentsMargins(10, 4, 10, 4);
    headerLayout->setSpacing(8);

    m_overallBadge = new QLabel(tr("就绪"), headerBar);
    m_overallBadge->setObjectName(QStringLiteral("MeasurementOverallBadge"));
    m_overallBadge->setAlignment(Qt::AlignCenter);
    m_overallBadge->setMinimumWidth(52);
    m_overallBadge->setFixedHeight(22);

    m_summaryLabel = new QLabel(tr("暂无测量结果"), headerBar);
    m_summaryLabel->setObjectName(QStringLiteral("MeasurementSummaryLabel"));

    m_ngOnlyCheck = new QCheckBox(tr("仅看 NG"), headerBar);
    m_ngOnlyCheck->setObjectName(QStringLiteral("MeasurementFilterNgOnlyCheck"));

    headerLayout->addWidget(m_overallBadge);
    headerLayout->addWidget(m_summaryLabel);
    headerLayout->addStretch();
    headerLayout->addWidget(m_ngOnlyCheck);
    rootLayout->addWidget(headerBar);

    m_table = new QTableWidget(this);
    m_table->setObjectName(QStringLiteral("MeasurementResultsTable"));
    m_table->setColumnCount(ColCount);
    m_table->setHorizontalHeaderLabels(
        {tr("模块"), tr("区域"), tr("测量项"), tr("测量值"), tr("单位"), tr("公差"), tr("判定")});
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setFrameShape(QFrame::NoFrame);
    m_table->setAlternatingRowColors(false);

    QHeaderView* header = m_table->horizontalHeader();
    header->setSectionResizeMode(ColModule, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(ColRegion, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(ColLabel, QHeaderView::Stretch);
    header->setSectionResizeMode(ColValue, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(ColUnit, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(ColTolerance, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(ColPass, QHeaderView::Fixed);
    m_table->setColumnWidth(ColPass, 68);

    const int textHeight = m_table->fontMetrics().height();
    header->setFixedHeight(qMax(28, textHeight + 10));
    m_table->verticalHeader()->setDefaultSectionSize(qMax(26, textHeight + 6));

    rootLayout->addWidget(m_table, 1);

    connect(m_ngOnlyCheck, &QCheckBox::toggled, this, [this]() { rebuildTable(); });
    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this]() {
        const QList<QTableWidgetItem*> selected = m_table->selectedItems();
        if (selected.isEmpty()) {
            return;
        }
        const int row = selected.first()->row();
        QTableWidgetItem* firstCol = m_table->item(row, ColModule);
        if (!firstCol) {
            return;
        }
        const QString moduleId = firstCol->data(Qt::UserRole).toString();
        const QString regionId = firstCol->data(Qt::UserRole + 1).toString();
        const QString itemId = firstCol->data(Qt::UserRole + 2).toString();
        if (!moduleId.isEmpty()) {
            emit measurementSelected(moduleId, regionId, itemId);
        }
    });
}

void MeasurementResultsPanel::setSnapshot(const RunSnapshot& snapshot) {
    m_snapshot = snapshot;
    updateOverallHeader();
    rebuildTable();
}

void MeasurementResultsPanel::clear() {
    m_snapshot = RunSnapshot{};
    m_highlightedModuleId.clear();
    updateOverallHeader();
    rebuildTable();
}

void MeasurementResultsPanel::highlightModule(const QString& moduleId) {
    m_highlightedModuleId = moduleId;
    applyRowSelectionForModule(moduleId);
}

int MeasurementResultsPanel::visibleRowCount() const {
    return m_table ? m_table->rowCount() : 0;
}

QString MeasurementResultsPanel::overallStatusText() const {
    return m_overallBadge ? m_overallBadge->text() : QString();
}

void MeasurementResultsPanel::updateOverallHeader() {
    if (!m_overallBadge || !m_summaryLabel) {
        return;
    }
    if (m_snapshot.measurements.isEmpty()) {
        m_overallBadge->setText(tr("就绪"));
        updateBadgeStyle(QStringLiteral("idle"));
        m_summaryLabel->setText(tr("暂无测量结果"));
        return;
    }

    int passCount = 0;
    int ngCount = 0;
    for (const MeasurementItem& item : m_snapshot.measurements) {
        if (!item.pass.has_value()) {
            continue;
        }
        if (*item.pass) {
            ++passCount;
        } else {
            ++ngCount;
        }
    }

    if (m_snapshot.hasJudgement || passCount > 0 || ngCount > 0) {
        const bool ok = m_snapshot.overallPass && ngCount == 0;
        m_overallBadge->setText(ok ? QStringLiteral("OK") : QStringLiteral("NG"));
        updateBadgeStyle(ok ? QStringLiteral("ok") : QStringLiteral("ng"));
        m_summaryLabel->setText(
            tr("共 %1 项 · 通过 %2 · 不合格 %3").arg(m_snapshot.measurements.size()).arg(passCount).arg(ngCount));
    } else {
        m_overallBadge->setText(tr("完成"));
        updateBadgeStyle(QStringLiteral("done"));
        m_summaryLabel->setText(tr("共 %1 项（仅数值输出）").arg(m_snapshot.measurements.size()));
    }
}

void MeasurementResultsPanel::rebuildTable() {
    if (!m_table) {
        return;
    }
    const QSignalBlocker blocker(m_table);
    m_table->setRowCount(0);

    const bool ngOnly = m_ngOnlyCheck && m_ngOnlyCheck->isChecked();
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);

    for (const MeasurementItem& item : m_snapshot.measurements) {
        if (ngOnly && !item.isFailure()) {
            continue;
        }
        const int row = m_table->rowCount();
        m_table->insertRow(row);

        const QString moduleLabel = item.moduleName.isEmpty() ? item.moduleId : item.moduleName;
        const QString regionText =
            !item.regionLabel.isEmpty() ? item.regionLabel : (item.regionId.isEmpty() ? tr("整图") : item.regionId);
        const QString unitText = item.unit.isEmpty() ? QStringLiteral("-") : item.unit;

        auto* modCell = new QTableWidgetItem(moduleLabel);
        modCell->setData(Qt::UserRole, item.moduleId);
        modCell->setData(Qt::UserRole + 1, item.regionId);
        modCell->setData(Qt::UserRole + 2, item.id);

        auto* regionCell = new QTableWidgetItem(regionText);
        auto* labelCell = new QTableWidgetItem(item.label);
        auto* valueCell = new QTableWidgetItem(formatMeasurementValue(item.value));
        valueCell->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auto* unitCell = new QTableWidgetItem(unitText);
        unitCell->setTextAlignment(Qt::AlignCenter);
        auto* tolCell = new QTableWidgetItem(formatTolerance(item));
        tolCell->setTextAlignment(Qt::AlignCenter);

        QString passText = QStringLiteral("-");
        if (item.pass.has_value()) {
            passText = *item.pass ? QStringLiteral("OK") : QStringLiteral("NG");
        }
        auto* passCell = new QTableWidgetItem(passText);
        passCell->setTextAlignment(Qt::AlignCenter);
        if (item.pass.has_value()) {
            passCell->setForeground(QColor(*item.pass ? tokens.green : tokens.red));
        } else {
            passCell->setForeground(QColor(tokens.text2));
        }

        m_table->setItem(row, ColModule, modCell);
        m_table->setItem(row, ColRegion, regionCell);
        m_table->setItem(row, ColLabel, labelCell);
        m_table->setItem(row, ColValue, valueCell);
        m_table->setItem(row, ColUnit, unitCell);
        m_table->setItem(row, ColTolerance, tolCell);
        m_table->setItem(row, ColPass, passCell);
    }

    applyRowSelectionForModule(m_highlightedModuleId);
}

void MeasurementResultsPanel::applyRowSelectionForModule(const QString& moduleId) {
    if (!m_table) {
        return;
    }
    const QSignalBlocker blocker(m_table);
    m_table->clearSelection();
    if (moduleId.isEmpty()) {
        return;
    }
    for (int row = 0; row < m_table->rowCount(); ++row) {
        const QTableWidgetItem* firstCol = m_table->item(row, ColModule);
        if (firstCol && firstCol->data(Qt::UserRole).toString() == moduleId) {
            m_table->selectRow(row);
            m_table->scrollToItem(firstCol, QAbstractItemView::EnsureVisible);
            break;
        }
    }
}

void MeasurementResultsPanel::updateBadgeStyle(const QString& stateKey) {
    if (!m_overallBadge) {
        return;
    }
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    QString bg = tokens.raised;
    QString fg = tokens.text2;
    QString border = tokens.border;
    if (stateKey == QLatin1String("ok")) {
        bg = tokens.greenDim;
        fg = tokens.green;
        border = tokens.greenBorder;
    } else if (stateKey == QLatin1String("ng")) {
        bg = tokens.redDim;
        fg = tokens.red;
        border = tokens.red;
    } else if (stateKey == QLatin1String("done")) {
        bg = tokens.accentDim;
        fg = tokens.accent;
        border = tokens.accentBorder;
    }
    m_overallBadge->setStyleSheet(
        QStringLiteral("QLabel#MeasurementOverallBadge { background-color: %1; color: %2; "
                       "border: 1px solid %3; border-radius: 10px; padding: 0 8px; font-weight: 600; }")
            .arg(bg, fg, border));
}

void MeasurementResultsPanel::applyTheme(bool isDark) {
    m_isDarkTheme = isDark;
    const ThemeTokens tokens = ThemeManager::tokens(isDark);
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();

    if (m_summaryLabel) {
        m_summaryLabel->setStyleSheet(QStringLiteral("QLabel#MeasurementSummaryLabel { color: %1; font-size: %2px; }")
                                          .arg(tokens.text2)
                                          .arg(metrics.baseFontSize));
    }
    if (m_table) {
        m_table->setStyleSheet(
            QStringLiteral("QTableWidget#MeasurementResultsTable { background-color: %1; color: %2; border: none; "
                           "outline: none; gridline-color: %3; font-size: %4px; font-family: %5; }"
                           "QTableWidget#MeasurementResultsTable::item { border-bottom: 1px solid %3; padding: 0 6px; }"
                           "QTableWidget#MeasurementResultsTable::item:selected { background-color: %6; color: %7; }"
                           "QHeaderView::section { background-color: %8; color: %2; padding: 5px; border: none; "
                           "border-bottom: 1px solid %3; font-size: %4px; }"
                           "QTableCornerButton::section { background-color: %8; border: none; }")
                .arg(tokens.panel, tokens.text1, tokens.borderSoft, QString::number(metrics.baseFontSize),
                     ThemeManager::sansFamily(), tokens.accent, isDark ? tokens.page : QStringLiteral("#ffffff"),
                     tokens.raised));
    }
    updateOverallHeader();
    rebuildTable();
}

} // namespace DeepLux

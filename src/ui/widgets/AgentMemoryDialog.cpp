#include "AgentMemoryDialog.h"

#include "core/agent/AgentActor.h"
#include "core/agent/AgentMemoryStore.h"
#include "core/model/Project.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace DeepLux {

namespace {

// MemoryTable 列定义
enum MemoryColumn { ColumnScope = 0, ColumnKind, ColumnStatus, ColumnRule, ColumnSource, ColumnHits, ColumnCount };

QString scopeDisplayName(MemoryScope scope) {
    switch (scope) {
    case MemoryScope::Project:
        return QString::fromUtf8("当前工程");
    case MemoryScope::Domain:
        return QString::fromUtf8("领域配方");
    case MemoryScope::User:
        return QString::fromUtf8("全局偏好");
    }
    return scopeToString(scope);
}

QString kindDisplayName(MemoryKind kind) {
    switch (kind) {
    case MemoryKind::Correction:
        return QString::fromUtf8("纠正");
    case MemoryKind::Preference:
        return QString::fromUtf8("偏好");
    case MemoryKind::FailureLesson:
        return QString::fromUtf8("失败教训");
    case MemoryKind::WorkflowRecipe:
        return QString::fromUtf8("流程配方");
    }
    return kindToString(kind);
}

QString statusDisplayName(MemoryStatus status) {
    switch (status) {
    case MemoryStatus::Candidate:
        return QString::fromUtf8("候选");
    case MemoryStatus::Active:
        return QString::fromUtf8("生效");
    case MemoryStatus::Pinned:
        return QString::fromUtf8("置顶");
    case MemoryStatus::Superseded:
        return QString::fromUtf8("已取代");
    case MemoryStatus::Disabled:
        return QString::fromUtf8("已禁用");
    }
    return statusToString(status);
}

} // namespace

AgentMemoryDialog::AgentMemoryDialog(Project* project, QWidget* parent) : QDialog(parent), m_project(project) {
    setObjectName(QStringLiteral("AgentMemoryDialog"));
    setWindowTitle(tr("Agent 记忆管理"));
    resize(780, 480);
    setupUi();
    reloadEntries();
}

void AgentMemoryDialog::setupUi() {
    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(12, 12, 12, 12);
    mainLayout->setSpacing(8);

    // ---- 过滤行：作用域 + 搜索 + 显示非活跃 ----
    auto* filterLayout = new QHBoxLayout();
    m_scopeCombo = new QComboBox(this);
    m_scopeCombo->setObjectName(QStringLiteral("MemoryScopeCombo"));
    m_scopeCombo->addItem(tr("全部"));
    m_scopeCombo->addItem(tr("当前工程"));
    m_scopeCombo->addItem(tr("领域配方"));
    m_scopeCombo->addItem(tr("全局偏好"));
    connect(m_scopeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &AgentMemoryDialog::onScopeChanged);
    filterLayout->addWidget(m_scopeCombo);

    m_searchEdit = new QLineEdit(this);
    m_searchEdit->setObjectName(QStringLiteral("MemorySearchEdit"));
    m_searchEdit->setPlaceholderText(tr("按规则/依据/插件/来源/ID 搜索..."));
    m_searchEdit->setClearButtonEnabled(true);
    connect(m_searchEdit, &QLineEdit::textChanged, this, &AgentMemoryDialog::onSearchTextChanged);
    filterLayout->addWidget(m_searchEdit, 1);

    m_showInactiveCheck = new QCheckBox(tr("显示已禁用/已取代"), this);
    m_showInactiveCheck->setObjectName(QStringLiteral("ShowInactiveCheck"));
    m_showInactiveCheck->setChecked(false);
    connect(m_showInactiveCheck, &QCheckBox::toggled, this, &AgentMemoryDialog::onShowInactiveToggled);
    filterLayout->addWidget(m_showInactiveCheck);
    mainLayout->addLayout(filterLayout);

    // ---- 记忆表格 ----
    m_table = new QTableWidget(0, ColumnCount, this);
    m_table->setObjectName(QStringLiteral("MemoryTable"));
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->setVisible(false);
    QStringList headers{tr("作用域"), tr("类型"), tr("状态"), tr("规则"), tr("来源"), tr("命中/证据")};
    m_table->setHorizontalHeaderLabels(headers);
    m_table->horizontalHeader()->setSectionResizeMode(ColumnRule, QHeaderView::Stretch);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &AgentMemoryDialog::onSelectionChanged);
    mainLayout->addWidget(m_table, 1);

    // ---- 操作按钮行 ----
    auto* buttonLayout = new QHBoxLayout();
    m_pinButton = new QPushButton(tr("置顶"), this);
    m_pinButton->setObjectName(QStringLiteral("PinButton"));
    connect(m_pinButton, &QPushButton::clicked, this, [this]() { pinSelectedEntry(); });
    buttonLayout->addWidget(m_pinButton);

    m_toggleEnableButton = new QPushButton(tr("禁用/启用"), this);
    m_toggleEnableButton->setObjectName(QStringLiteral("ToggleEnableButton"));
    connect(m_toggleEnableButton, &QPushButton::clicked, this, [this]() { toggleEnableSelectedEntry(); });
    buttonLayout->addWidget(m_toggleEnableButton);

    m_editRuleButton = new QPushButton(tr("编辑规则"), this);
    m_editRuleButton->setObjectName(QStringLiteral("EditRuleButton"));
    connect(m_editRuleButton, &QPushButton::clicked, this, &AgentMemoryDialog::onEditRuleClicked);
    buttonLayout->addWidget(m_editRuleButton);

    m_deleteButton = new QPushButton(tr("删除"), this);
    m_deleteButton->setObjectName(QStringLiteral("DeleteButton"));
    connect(m_deleteButton, &QPushButton::clicked, this, [this]() { deleteSelectedEntry(); });
    buttonLayout->addWidget(m_deleteButton);

    m_exportButton = new QPushButton(tr("导出为知识库"), this);
    m_exportButton->setObjectName(QStringLiteral("ExportPlaybookButton"));
    connect(m_exportButton, &QPushButton::clicked, this, [this]() { exportSelectedPlaybook(); });
    buttonLayout->addWidget(m_exportButton);

    m_distillButton = new QPushButton(tr("记住当前流程配方"), this);
    m_distillButton->setObjectName(QStringLiteral("DistillWorkflowButton"));
    m_distillButton->setEnabled(m_project != nullptr);
    connect(m_distillButton, &QPushButton::clicked, this, [this]() { distillCurrentWorkflow(); });
    buttonLayout->addWidget(m_distillButton);
    buttonLayout->addStretch(1);
    mainLayout->addLayout(buttonLayout);

    // ---- 状态行 ----
    m_statusLabel = new QLabel(tr("选中条目后可执行置顶、禁用、编辑、删除与导出操作。"), this);
    m_statusLabel->setObjectName(QStringLiteral("MemoryStatusLabel"));
    m_statusLabel->setWordWrap(true);
    mainLayout->addWidget(m_statusLabel);
}

std::optional<MemoryScope> AgentMemoryDialog::currentScopeFilter() const {
    // Combo 项固定顺序：0=全部, 1=当前工程, 2=领域配方, 3=全局偏好
    switch (m_scopeCombo->currentIndex()) {
    case 1:
        return MemoryScope::Project;
    case 2:
        return MemoryScope::Domain;
    case 3:
        return MemoryScope::User;
    default:
        return std::nullopt;
    }
}

bool AgentMemoryDialog::matchesSearch(const AgentMemoryEntry& entry, const QString& needle) {
    const auto contains = [&needle](const QString& field) { return field.contains(needle, Qt::CaseInsensitive); };
    return contains(entry.rule) || contains(entry.rationale) || contains(entry.plugins.join(QLatin1Char(' '))) ||
           contains(entry.source) || contains(entry.id);
}

AgentMemoryEntry AgentMemoryDialog::findEntryById(const QString& id) const {
    for (const AgentMemoryEntry& entry : m_entries) {
        if (entry.id == id)
            return entry;
    }
    return AgentMemoryEntry();
}

void AgentMemoryDialog::reloadEntries() {
    m_entries = AgentMemoryStore::listEntries(m_project, currentScopeFilter(), m_showInactiveCheck->isChecked());
    refreshTable();
}

void AgentMemoryDialog::refreshTable() {
    const QString needle = m_searchEdit->text().trimmed();
    m_table->setRowCount(0);
    for (const AgentMemoryEntry& entry : m_entries) {
        if (!needle.isEmpty() && !matchesSearch(entry, needle))
            continue;
        const int row = m_table->rowCount();
        m_table->insertRow(row);

        // 第 0 列同时携带条目 id（UserRole）与作用域字符串（UserRole+1），供测试与按钮定位
        auto* scopeItem = new QTableWidgetItem(scopeDisplayName(entry.scope));
        scopeItem->setData(Qt::UserRole, entry.id);
        scopeItem->setData(Qt::UserRole + 1, scopeToString(entry.scope));
        m_table->setItem(row, ColumnScope, scopeItem);
        m_table->setItem(row, ColumnKind, new QTableWidgetItem(kindDisplayName(entry.kind)));
        m_table->setItem(row, ColumnStatus, new QTableWidgetItem(statusDisplayName(entry.status)));

        auto* ruleItem = new QTableWidgetItem(entry.rule);
        ruleItem->setToolTip(entry.rule);
        m_table->setItem(row, ColumnRule, ruleItem);

        m_table->setItem(row, ColumnSource, new QTableWidgetItem(entry.source));
        m_table->setItem(row, ColumnHits,
                         new QTableWidgetItem(tr("命中 %1 / 证据 %2").arg(entry.hitCount).arg(entry.evidenceCount)));
    }
    onSelectionChanged();
}

int AgentMemoryDialog::displayedEntryCount() const {
    return m_table->rowCount();
}

QString AgentMemoryDialog::selectedEntryId() const {
    const QModelIndexList rows =
        m_table->selectionModel() ? m_table->selectionModel()->selectedRows() : QModelIndexList();
    if (rows.isEmpty())
        return QString();
    const QTableWidgetItem* item = m_table->item(rows.first().row(), ColumnScope);
    return item ? item->data(Qt::UserRole).toString() : QString();
}

bool AgentMemoryDialog::pinSelectedEntry() {
    const QString id = selectedEntryId();
    if (id.isEmpty())
        return false;
    const AgentMemoryEntry entry = findEntryById(id);
    if (entry.id.isEmpty())
        return false;
    const bool wasPinned = entry.status == MemoryStatus::Pinned;
    const MemoryStatus target = wasPinned ? MemoryStatus::Active : MemoryStatus::Pinned;
    if (!AgentMemoryStore::setEntryStatus(m_project, id, target, entry.scope))
        return false;
    reloadEntries();
    m_statusLabel->setText(wasPinned ? tr("已取消置顶：%1").arg(id) : tr("已置顶：%1").arg(id));
    return true;
}

bool AgentMemoryDialog::toggleEnableSelectedEntry() {
    const QString id = selectedEntryId();
    if (id.isEmpty())
        return false;
    const AgentMemoryEntry entry = findEntryById(id);
    if (entry.id.isEmpty())
        return false;
    const bool wasDisabled = entry.status == MemoryStatus::Disabled;
    const MemoryStatus target = wasDisabled ? MemoryStatus::Active : MemoryStatus::Disabled;
    if (!AgentMemoryStore::setEntryStatus(m_project, id, target, entry.scope))
        return false;
    reloadEntries();
    m_statusLabel->setText(wasDisabled ? tr("已启用：%1").arg(id) : tr("已禁用：%1").arg(id));
    return true;
}

bool AgentMemoryDialog::deleteSelectedEntry() {
    const QString id = selectedEntryId();
    if (id.isEmpty())
        return false;
    const AgentMemoryEntry entry = findEntryById(id);
    if (!AgentMemoryStore::removeEntry(m_project, id, entry.scope))
        return false;
    reloadEntries();
    m_statusLabel->setText(tr("已删除：%1").arg(id));
    return true;
}

QString AgentMemoryDialog::exportSelectedPlaybook(QString* outError) {
    const QString id = selectedEntryId();
    if (id.isEmpty()) {
        if (outError)
            *outError = tr("未选中记忆条目");
        return QString();
    }
    QString error;
    const QString path =
        AgentMemoryStore::exportPlaybookToUserKnowledge(m_project, id, AgentActor::userKnowledgeDir(), &error);
    if (path.isEmpty()) {
        if (outError)
            *outError = error;
        m_statusLabel->setText(tr("导出失败：%1").arg(error));
        return QString();
    }
    m_statusLabel->setText(tr("已导出知识库：%1").arg(path));
    return path;
}

QString AgentMemoryDialog::distillCurrentWorkflow(const QString& title) {
    if (m_project == nullptr) {
        m_statusLabel->setText(tr("未打开工程，无法提炼流程配方"));
        return QString();
    }
    const QString id = AgentMemoryStore::distillWorkflowRecipe(m_project, title, MemoryScope::Project);
    if (id.isEmpty()) {
        m_statusLabel->setText(tr("流程配方提炼失败"));
        return QString();
    }
    reloadEntries();
    m_statusLabel->setText(tr("已提炼流程配方：%1").arg(id));
    return id;
}

void AgentMemoryDialog::onScopeChanged(int) {
    reloadEntries();
}

void AgentMemoryDialog::onSearchTextChanged(const QString&) {
    refreshTable();
}

void AgentMemoryDialog::onShowInactiveToggled(bool) {
    reloadEntries();
}

void AgentMemoryDialog::onSelectionChanged() {
    const bool hasSelection = !selectedEntryId().isEmpty();
    m_pinButton->setEnabled(hasSelection);
    m_toggleEnableButton->setEnabled(hasSelection);
    m_editRuleButton->setEnabled(hasSelection);
    m_deleteButton->setEnabled(hasSelection);
    m_exportButton->setEnabled(hasSelection);
}

void AgentMemoryDialog::onEditRuleClicked() {
    const QString id = selectedEntryId();
    if (id.isEmpty())
        return;
    const AgentMemoryEntry entry = findEntryById(id);
    if (entry.id.isEmpty())
        return;

    bool ok = false;
    const QString text = QInputDialog::getMultiLineText(this, tr("编辑规则"), tr("规则内容："), entry.rule, &ok);
    if (!ok)
        return;

    AgentMemoryEntry updated = entry;
    updated.rule = text;
    QString outId;
    if (!AgentMemoryStore::upsertEntry(m_project, updated, &outId)) {
        m_statusLabel->setText(tr("规则更新失败：%1").arg(id));
        return;
    }
    reloadEntries();
    m_statusLabel->setText(tr("已更新规则：%1").arg(outId.isEmpty() ? id : outId));
}

} // namespace DeepLux
#pragma once

#include "core/agent/AgentMemoryStore.h"

#include <QDialog>
#include <QList>
#include <optional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

namespace DeepLux {

class Project;

/**
 * @brief Agent 结构化记忆管理对话框（Phase 2 GUI）
 *
 * 按作用域（全部/当前工程/领域配方/全局偏好）与关键字浏览 AgentMemoryStore 条目，
 * 支持置顶、禁用/启用、编辑规则、删除、导出知识库 Playbook 与提炼当前流程配方。
 * 所有公开辅助方法均无模态弹窗（仅“编辑规则”按钮槽使用 QInputDialog），
 * 便于 offscreen 单元测试直接驱动。
 */
class AgentMemoryDialog : public QDialog {
    Q_OBJECT

public:
    explicit AgentMemoryDialog(Project* project, QWidget* parent = nullptr);

    // ---- 供 offscreen 单元测试的确定性辅助方法（无模态弹窗） ----

    /// 按当前作用域过滤与“显示已禁用/已取代”开关重新加载条目并刷新表格。
    void reloadEntries();
    /// 应用搜索过滤后表格当前显示的行数。
    int displayedEntryCount() const;
    /// 当前选中条目的 id；未选中时返回空串。
    QString selectedEntryId() const;
    /// 在 Pinned 与 Active 之间切换选中条目状态。
    bool pinSelectedEntry();
    /// 在 Disabled 与 Active 之间切换选中条目状态。
    bool toggleEnableSelectedEntry();
    /// 删除选中条目。
    bool deleteSelectedEntry();
    /// 将选中条目导出为用户知识库 Playbook Markdown；失败时 *outError 置原因并返回空串。
    QString exportSelectedPlaybook(QString* outError = nullptr);

public slots:
    /// 从当前工程提炼工作流配方（project 为空时按钮禁用，调用返回空串）；成功返回条目 id。
    QString distillCurrentWorkflow(const QString& title = QString());

private slots:
    void onScopeChanged(int index);
    void onSearchTextChanged(const QString& text);
    void onShowInactiveToggled(bool checked);
    void onSelectionChanged();
    void onEditRuleClicked();

private:
    void setupUi();
    void refreshTable();
    std::optional<MemoryScope> currentScopeFilter() const;
    AgentMemoryEntry findEntryById(const QString& id) const;
    static bool matchesSearch(const AgentMemoryEntry& entry, const QString& needle);

    Project* m_project = nullptr;
    QComboBox* m_scopeCombo = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    QCheckBox* m_showInactiveCheck = nullptr;
    QTableWidget* m_table = nullptr;
    QLabel* m_statusLabel = nullptr;
    QPushButton* m_pinButton = nullptr;
    QPushButton* m_toggleEnableButton = nullptr;
    QPushButton* m_editRuleButton = nullptr;
    QPushButton* m_deleteButton = nullptr;
    QPushButton* m_exportButton = nullptr;
    QPushButton* m_distillButton = nullptr;

    // 当前作用域与非活跃过滤命中的条目（搜索过滤仅在表格展示时生效）
    QList<AgentMemoryEntry> m_entries;
};

} // namespace DeepLux
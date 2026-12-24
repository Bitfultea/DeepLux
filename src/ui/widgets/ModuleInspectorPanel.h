#pragma once

#include "core/interface/IModule.h"
#include "core/manager/PluginManager.h"
#include "core/model/ImageData.h"

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QWidget>

class QHBoxLayout;
class QVBoxLayout;
class QFormLayout;
class QFrame;
class QScrollArea;

namespace DeepLux {

/**
 * @brief 模块检查器面板
 *
 * 显示当前选中模块的参数、结果和状态信息。
 * 包含标题栏（模块名、状态、耗时、固定、折叠、关闭）、
 * 参数/结果两个页签、底部操作按钮和空状态。
 */
class ModuleInspectorPanel : public QWidget {
    Q_OBJECT

public:
    struct InputSourceOption {
        QString label;
        QString fromModuleId;
        QString fromPortId;
    };

    struct InputPortBindingInfo {
        QString portId;
        QString portLabel;
        bool multiple = false;
        QString currentFromModuleId;
        QString currentFromPortId;
        QStringList currentSummary;
        QList<InputSourceOption> options;
    };

    /// 检查器布局模式
    enum class LayoutMode {
        Docked,    ///< 宽屏：停靠在 RightTopSplitter
        Collapsed, ///< 中等宽度：折叠为 32px 侧栏
        Floating,  ///< 小窗口：非模态浮动工具窗
    };
    Q_ENUM(LayoutMode)

    explicit ModuleInspectorPanel(QWidget* parent = nullptr);
    ~ModuleInspectorPanel() override;

    /**
     * 设置当前检查的模块。
     * @param module 模块实例指针（可能为 nullptr）
     * @param instanceId 实例 ID
     * @param info 插件信息
     */
    void setModule(IModule* module, const QString& instanceId, const PluginInfo& info);

    /**
     * 更新“输入数据来源”选择区（类似变量链接，无需切换画布即可绑定上游模块或区域端口）。
     */
    void setInputPortBindings(const QList<InputPortBindingInfo>& bindings);

    /**
     * 设置模块输出结果。
     * @param output 输出图像数据
     * @param success 是否成功
     * @param elapsedMs 耗时（毫秒）
     */
    void setOutput(const ImageData& output, bool success, int elapsedMs);

    /**
     * 设置模块脏标记。
     */
    void setDirty(bool dirty);

    /**
     * 清除检查器内容，回到空状态。
     */
    void clear();

    /**
     * 设置固定状态。
     */
    void setPinned(bool pinned);

    /** Set the collapsed width state and notify the owning splitter. */
    void setCollapsed(bool collapsed);

    /**
     * @return 当前实例 ID
     */
    QString currentInstanceId() const {
        return m_instanceId;
    }

    /**
     * @return 是否已固定
     */
    bool isPinned() const {
        return m_pinned;
    }

    /**
     * @return 是否处于折叠状态
     */
    bool isCollapsed() const {
        return m_collapsed;
    }

    /**
     * 切换到参数页签。
     */
    void showParamsTab();

    /**
     * @return 当前布局模式
     */
    LayoutMode layoutMode() const {
        return m_layoutMode;
    }

    /**
     * 设置布局模式（由 MainWindow 自适应逻辑调用）。
     */
    void setLayoutMode(LayoutMode mode);

    /**
     * 标记用户已手动指定模式，自适应切换不再自动发生。
     */
    void setUserOverrideMode(bool override) {
        m_userOverrideMode = override;
    }
    bool userOverrideMode() const {
        return m_userOverrideMode;
    }

    /**
     * 应用主题。
     */
    void applyTheme(bool isDark);

    /**
     * @brief 从当前模块重新读取参数并刷新控件（用于撤销/重做后同步显示）。
     */
    void refreshFromModule();

    /**
     * 阶段 B 复核: 反映当前实例的启用/断点/备注状态（不增弹窗）。
     */
    void setRuntimeState(bool enabled, bool breakpoint, const QString& note);
    void setEnabledState(bool enabled);
    void setBreakpointState(bool breakpoint);
    void setNoteState(const QString& note);

protected:
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

signals:
    void paramsChanged(const QString& instanceId, const QString& key, const QVariant& value);
    void resetDefaultsRequested(const QString& instanceId);
    void rerunRequested();
    void advancedConfigRequested(const QString& instanceId);
    void pinChanged(bool pinned);
    void closeRequested();
    void collapseToggled(bool collapsed); // 高: 手动折叠时通知 MainWindow 调整 splitter
    void enabledToggled(const QString& instanceId, bool enabled);
    void breakpointToggled(const QString& instanceId, bool breakpoint);
    void noteChanged(const QString& instanceId, const QString& note);
    // 参数区请求在主视窗中交互输入某个参数（如裁剪矩形框选）
    void viewportInputRequested(const QString& instanceId, const QString& key);
    // 参数页顶部“输入数据来源”下拉切换通知（fromModuleId 为空表示解除显式连线、恢复默认顺序）
    void inputSourceChanged(const QString& instanceId, const QString& toPortId, const QString& fromModuleId,
                            const QString& fromPortId);

private slots:
    void onPinToggled(bool checked);
    void onCollapseToggled(bool checked);
    void onCloseClicked();
    void onRerunClicked();
    void onResetClicked();
    void onAdvancedClicked();
    void onParamChanged(const QString& moduleId, const QString& key, const QVariant& value);
    void onViewportInputRequested(const QString& moduleId, const QString& key);

private:
    void setupUi();
    void setupHeader();
    void setupTabs();
    void setupParamsTab();
    void setupResultsTab();
    void setupBottomBar();
    void setupEmptyState();
    void updateCollapsedState();
    void updateBottomBarLayout();
    // 备注输入框按需展开：点「备注」才出现一行编辑框，回车/失焦提交，Esc 放弃。
    void showNoteEditor();
    void hideNoteEditor();
    void commitNoteEditor();
    // 底栏图标按钮的状态（断点=红点、备注=有内容时高亮）随主题与状态变化。
    void updateBottomIcons();
    void updateHeaderLayout();
    void refreshResults(const ImageData& output);

    // 标题栏控件
    QFrame* m_headerFrame = nullptr;
    QLabel* m_iconLabel = nullptr;
    QLabel* m_nameLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_elapsedLabel = nullptr;
    QLabel* m_dirtyDot = nullptr; // 脏状态小色点
    QToolButton* m_pinBtn = nullptr;
    QToolButton* m_collapseBtn = nullptr;
    QToolButton* m_closeBtn = nullptr;

    // Tab 容器
    QTabWidget* m_tabWidget = nullptr;

    // 参数页（输入来源选择区 + PropertyPanel）
    struct InputSourceRowWidgets {
        QString portId;
        QPointer<QComboBox> combo;
        QPointer<QLabel> summaryLabel;
    };
    QFrame* m_inputSourceFrame = nullptr;
    QFormLayout* m_inputSourceLayout = nullptr;
    QList<InputSourceRowWidgets> m_inputSourceRows;
    class PropertyPanel* m_propertyPanel = nullptr;
    QWidget* m_paramsTab = nullptr;

    // 结果页（设计稿 .group / .result：分组卡片 + 大号结果卡，取代原来的两列表格）
    QWidget* m_resultsTab = nullptr;
    QScrollArea* m_resultsScroll = nullptr;
    QWidget* m_resultsContent = nullptr;
    QVBoxLayout* m_resultsLayout = nullptr;
    QWidget* createResultFieldRow(const QString& label, const QString& value);
    QWidget* createPrimaryResultCard(const QString& label, const QString& value, const QString& unit);
    QWidget* createResultVerdictRow(const QString& verdict, bool pass);
    void clearResultCards();

    // 底部操作栏：单行「重新运行 / 启用 / 断点 / 备注 / 更多」，放不下才折成真正的两行
    QWidget* m_bottomBar = nullptr;
    QWidget* m_actionsRow = nullptr;
    QWidget* m_stateRow = nullptr; // 仅在放不进一行时可见的第二行
    QFrame* m_noteRow = nullptr;
    QHBoxLayout* m_bottomLayout = nullptr;
    QHBoxLayout* m_stateLayout = nullptr;
    QToolButton* m_noteBtn = nullptr;
    QPushButton* m_rerunBtn = nullptr;
    QToolButton* m_moreBtn = nullptr;
    class QAction* m_advancedAction = nullptr;
    QCheckBox* m_enabledCheck = nullptr;
    QToolButton* m_breakpointBtn = nullptr;
    QLineEdit* m_noteEdit = nullptr;
    bool m_runtimeStateUpdating = false;
    bool m_noteCommitting = false;
    bool m_noteBtnWasOpen = false;
    QString m_committedNote;
    bool m_singleRowBottomBar = true;

    // 空状态
    QWidget* m_emptyState = nullptr;

    // 当前状态
    // QPointer：onProjectOpened 等处以 QueuedConnection 延迟调用 refreshFromModule，
    // 模块可能先被析构；裸指针的 null 守卫拦不住悬垂非空指针，会把已释放对象传给
    // PropertyPanel::setModule 造成 UAF。QPointer 在模块析构时自动置空，使守卫生效。
    QPointer<IModule> m_currentModule;
    QString m_instanceId;
    PluginInfo m_currentInfo;
    bool m_pinned = false;
    bool m_collapsed = false;
    bool m_dirty = false;
    bool m_isDarkTheme = false;
    int m_lastStatusBadgeState = -1;
    LayoutMode m_layoutMode = LayoutMode::Docked;
    bool m_userOverrideMode = false;
    QPointer<QWidget> m_originalParent;
};

} // namespace DeepLux

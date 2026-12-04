#pragma once

#include <QLineEdit>
#include <QMap>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidget>

namespace DeepLux {

/**
 * @brief 工具箱
 *
 * 显示可用模块列表，支持拖拽
 */
class ToolBox : public QWidget {
    Q_OBJECT

public:
    explicit ToolBox(QWidget* parent = nullptr);
    ~ToolBox() override;

    QTreeWidget* treeWidget() const {
        return m_tree;
    }
    QString toolDisplayName(const QString& pluginName, const QString& fallback = QString()) const;
    void updatePluginItem(const QString& pluginName);
    void refreshCategoryColors(bool darkTheme);

    // 添加模块分类
    void addCategory(const QString& name);

    // 添加模块到分类
    void addModule(const QString& category, const QString& moduleId, const QString& name,
                   const QString& iconPath = QString());

    // 清空
    void clear();

    // 搜索过滤
    void setSearchFilter(const QString& filter);

signals:
    void moduleDragStarted(const QString& moduleId, const QString& name);
    void moduleDoubleClicked(const QString& moduleId);

private:
    void setupUi();
    void populateBuiltInTools();
    void updateFilter();
    QTreeWidgetItem* addCategory(const QString& label, const QString& categoryKey, bool expanded);
    void addPlugin(QTreeWidgetItem* parent, const QString& displayName, const QString& pluginName);

private:
    QVBoxLayout* m_layout = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    QTreeWidget* m_tree = nullptr;

    QMap<QString, QTreeWidgetItem*> m_categories;
    QMap<QString, QString> m_displayNames;
    QString m_filter;
    bool m_darkTheme = false;
};

} // namespace DeepLux

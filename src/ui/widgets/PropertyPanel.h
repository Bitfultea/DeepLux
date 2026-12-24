#pragma once

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGroupBox>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPointer>
#include <QScrollArea>
#include <QShowEvent>
#include <QSpinBox>
#include <QStringList>
#include <QVBoxLayout>
#include <QWidget>

namespace DeepLux {

class IModule;
struct PluginInfo;

/**
 * @brief 属性面板
 *
 * 显示和编辑模块参数
 */
class PropertyPanel : public QWidget {
    Q_OBJECT

public:
    explicit PropertyPanel(QWidget* parent = nullptr);
    ~PropertyPanel() override;

    void setModule(IModule* module, const QString& instanceId = QString());
    void setPluginInfo(const PluginInfo& info);
    void applyTheme(bool isDark);
    void clear();

    /**
     * @brief 从当前模块重新读取参数并刷新控件。
     * 用于撤销/重做后同步显示。
     */
    void refreshFromModule();

    QString currentModuleId() const {
        return m_currentModuleId;
    }

signals:
    void paramsChanged(const QString& moduleId, const QString& key, const QVariant& value);
    // 参数元数据声明了 viewportPick 时，由参数区的按钮触发：请求在主视窗中交互输入该参数
    void viewportInputRequested(const QString& moduleId, const QString& key);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void setupUi();
    void loadParams();
    void syncScrollContentGeometry();
    void createParamWidget(const QString& key, const QJsonObject& paramInfo);

    QWidget* createTextWidget(const QString& key, const QJsonObject& info);
    QWidget* createNumberWidget(const QString& key, const QJsonObject& info);
    QWidget* createBoolWidget(const QString& key, const QJsonObject& info);
    QWidget* createChoiceWidget(const QString& key, const QJsonObject& info);
    // 数值矩阵（二维数值数组）参数：逐行逐项编辑，整表提交
    QWidget* createMatrixWidget(const QString& key, const QJsonObject& info, QWidget* parent = nullptr);

    // 提交参数：构造候选 JSON、调用 validateParams、失败则保持旧值并标红
    bool commitParam(const QString& key, const QVariant& value);
    void markWidgetError(QWidget* widget, const QString& hint);
    void clearWidgetError(QWidget* widget);

    // 根据 ui.parameters 生成参数排序
    QStringList sortedParamKeys(const QJsonObject& params) const;

private:
    QScrollArea* m_scrollArea = nullptr;
    QWidget* m_contentWidget = nullptr;
    QVBoxLayout* m_contentLayout = nullptr;

    QLabel* m_noSelectionLabel = nullptr;

    // QPointer：模块析构时自动置空，使 loadParams/commitParam 等处的 null 守卫
    // 能拦截「延迟刷新晚于模块销毁」的悬垂访问（裸指针会穿透守卫导致 UAF）。
    QPointer<IModule> m_currentModule;
    QString m_currentModuleId;
    QJsonObject m_uiParameters; // ui.parameters 元数据

    QMap<QString, QWidget*> m_paramWidgets;
    QMap<QString, QLabel*> m_paramLabels; // 用于显示错误提示
};

} // namespace DeepLux

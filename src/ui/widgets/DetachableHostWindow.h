#pragma once

#include <QLabel>
#include <QToolButton>
#include <QWidget>

namespace DeepLux {

/**
 * @brief 轻量级可回嵌宿主窗口（Phase 4：多显示器独立弹窗）
 *
 * 接收一个待弹出的子 QWidget（视口 / 流程画布）并以顶层窗口呈现；顶栏提供
 * 「归位到主窗口」按钮，窗口关闭（closeEvent）时同样发出 reattachRequested，
 * 由 MainWindow 负责把内容归还原布局并销毁本窗口——内容绝不随窗口销毁，
 * 避免 DisplayManager/Tab 宿主结构留下悬空引用。
 *
 * 本窗口始终以 MainWindow 为 parent：主窗口销毁时随之销毁，
 * 不会遗留悬空顶层窗口，也不会阻止程序退出。
 */
class DetachableHostWindow : public QWidget {
    Q_OBJECT
public:
    explicit DetachableHostWindow(QWidget* parent = nullptr);

    /// 把内容置入宿主区域（内容须已由调用方从原布局中摘出）。
    void adoptContent(QWidget* content);
    QWidget* content() const {
        return m_content;
    }
    void setHostTitle(const QString& title);

signals:
    /// 用户请求归位（「归位到主窗口」按钮或窗口关闭）；MainWindow 执行实际归位。
    void reattachRequested();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    QWidget* m_content = nullptr;
    QLabel* m_titleLabel = nullptr;
    QToolButton* m_reattachBtn = nullptr;
    QWidget* m_contentHost = nullptr;
};

} // namespace DeepLux
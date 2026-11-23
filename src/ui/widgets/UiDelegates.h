#pragma once

#include "ui/ThemeManager.h"

#include <QStyledItemDelegate>

namespace DeepLux {

/**
 * @brief 流程节点行绘制：最左状态点 + 选中左竖条 + 运行中着色。
 *
 * 对应设计稿 deeplux-ui-redesign-v2.html 的：
 * - `.node .st`：7px 圆点固定在最左，颜色表示执行状态
 * - `.node.sel::before`：选中项左侧 2px 主色竖条
 * - `.node.running`：运行中整行主色底 + 主色文字
 *
 * 状态取自第 0 列的 Qt::UserRole + 5，与 MainWindow::setProcessItemStatus() 写入的值一致，
 * 不引入新的数据通道；缺少状态时只画图标与文字，与改造前等价。
 */
class ProcessNodeDelegate : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit ProcessNodeDelegate(QObject* parent = nullptr);

    void setTheme(const ThemeTokens& tokens, const LayoutMetrics& metrics);

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
    /// 把状态字符串映射为圆点颜色；空/未知状态返回无效颜色（不画点）。
    QColor statusColor(const QString& status) const;

    ThemeTokens m_tokens;
    LayoutMetrics m_metrics;
};

/**
 * @brief 日志级别徽标：圆角底块 + 居中同色文字。
 *
 * 对应设计稿的 `.lvl` / `.lvl.info` / `.lvl.ok` / `.lvl.warn` / `.lvl.err`。
 * 只改变绘制，不改变列文本，因此原有的过滤、排序与复制行为保持不变。
 */
class LogLevelBadgeDelegate : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit LogLevelBadgeDelegate(QObject* parent = nullptr);

    void setTheme(const ThemeTokens& tokens, const LayoutMetrics& metrics);

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
    /// 级别文本（DEBUG/INFO/WARN/ERROR/SUCCESS）对应的前景色。
    QColor badgeForeground(const QString& levelText) const;

    ThemeTokens m_tokens;
    LayoutMetrics m_metrics;
};

} // namespace DeepLux

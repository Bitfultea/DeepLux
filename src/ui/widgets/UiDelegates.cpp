#include "UiDelegates.h"

#include <QApplication>
#include <QFontMetrics>
#include <QPainter>
#include <QPixmap>
#include <QStyle>

namespace DeepLux {

namespace {

/**
 * @brief 解析主题 token 中的颜色写法。
 *
 * ThemeTokens 里既有 `#RRGGBB` 也有 `rgba(r,g,b,.14)`：前者 QColor 能直接解析，
 * 后者不能。委托需要不透明的前景与带透明度的底色，所以统一在这里解析，
 * 保证 QSS 与自绘用的是同一份 token，而不是再复制一套色值。
 */
QColor tokenColor(const QString& spec) {
    const QString s = spec.trimmed();
    if (s.startsWith(QLatin1String("rgba("), Qt::CaseInsensitive)) {
        const int open = s.indexOf(QLatin1Char('('));
        const int close = s.lastIndexOf(QLatin1Char(')'));
        if (open > 0 && close > open) {
            const QStringList parts = s.mid(open + 1, close - open - 1).split(QLatin1Char(','));
            if (parts.size() >= 3) {
                const int r = qBound(0, parts.at(0).trimmed().toInt(), 255);
                const int g = qBound(0, parts.at(1).trimmed().toInt(), 255);
                const int b = qBound(0, parts.at(2).trimmed().toInt(), 255);
                QColor color(r, g, b);
                if (parts.size() >= 4) {
                    color.setAlphaF(qBound(0.0, parts.at(3).trimmed().toDouble(), 1.0));
                }
                return color;
            }
        }
        return QColor();
    }
    QColor color;
    color.setNamedColor(s);
    return color;
}

/// 把不透明的前景色转成同色系的半透明底（token 中没有对应 dim 值时使用）。
QColor dimOf(const QColor& color, qreal alpha) {
    if (!color.isValid()) {
        return QColor();
    }
    QColor result = color;
    result.setAlphaF(alpha);
    return result;
}

/// 背景交由样式引擎绘制（hover / 选中 / 交替行 / 焦点框仍走 QSS），文字与图标由委托排布。
void drawBackgroundOnly(QPainter* painter, const QStyleOptionViewItem& opt, const QWidget* widget) {
    QStyleOptionViewItem background = opt;
    background.text.clear();
    background.icon = QIcon();
    background.features &= ~QStyleOptionViewItem::HasDecoration;
    background.widget = const_cast<QWidget*>(widget);
    QStyle* style = widget ? widget->style() : QApplication::style();
    style->drawControl(QStyle::CE_ItemViewItem, &background, painter, widget);
}

} // namespace

ProcessNodeDelegate::ProcessNodeDelegate(QObject* parent)
    : QStyledItemDelegate(parent), m_tokens(ThemeManager::tokens(true)), m_metrics(ThemeManager::layoutMetrics()) {}

void ProcessNodeDelegate::setTheme(const ThemeTokens& tokens, const LayoutMetrics& metrics) {
    m_tokens = tokens;
    m_metrics = metrics;
}

QColor ProcessNodeDelegate::statusColor(const QString& status) const {
    // 设计稿每行都有 `.st` 色点：未运行是 text3 灰点，不再是「没有点」。
    if (status == QLatin1String("running")) {
        return tokenColor(m_tokens.accent);
    }
    if (status == QLatin1String("success")) {
        return tokenColor(m_tokens.green);
    }
    if (status == QLatin1String("failure")) {
        return tokenColor(m_tokens.red);
    }
    if (status == QLatin1String("dirty")) {
        return tokenColor(m_tokens.amber);
    }
    if (status == QLatin1String("paused")) {
        return tokenColor(m_tokens.warn);
    }
    return tokenColor(m_tokens.text3);
}

void ProcessNodeDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const {
    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);

    const QString text = opt.text;
    const QIcon icon = opt.icon;
    const QString status = index.data(Qt::UserRole + 5).toString();
    const bool selected = (opt.state & QStyle::State_Selected) != 0;
    const bool running = status == QLatin1String("running");

    // 运行中整行着色（设计稿 .node.running），选中态由 QSS 负责。
    QStyleOptionViewItem background = opt;
    if (running && !selected) {
        QColor tint = tokenColor(m_tokens.accent);
        tint.setAlphaF(0.12);
        background.backgroundBrush = QBrush(tint);
    }
    drawBackgroundOnly(painter, background, option.widget);

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    const QRect rect = option.rect;
    const int centerY = rect.center().y();

    // 选中左竖条：2px 宽、上下各留 6px（设计稿 .node.sel::before）
    if (selected) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(tokenColor(m_tokens.accent));
        const qreal barHeight = qMax<qreal>(4.0, rect.height() - 12.0);
        painter->drawRoundedRect(QRectF(rect.left() + 1.0, rect.top() + 6.0, 2.0, barHeight), 1.0, 1.0);
    }

    int x = rect.left() + 5;

    // 状态点：7px 圆点固定在最左（设计稿 .node .st）
    const QColor dot = statusColor(status);
    if (dot.isValid()) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(dot);
        painter->drawEllipse(QPointF(x + 3.5, centerY + 0.5), 3.5, 3.5);
    }
    x += 7 + 6;

    // 模块图标：尺寸取 view 的 iconSize，避免与 QSS/QTreeWidget 设置脱节。
    if (!icon.isNull()) {
        int iconPx = m_metrics.iconSize;
        if (opt.decorationSize.isValid()) {
            iconPx = qMax(opt.decorationSize.width(), opt.decorationSize.height());
        }
        const QPixmap pixmap = icon.pixmap(QSize(iconPx, iconPx));
        if (!pixmap.isNull()) {
            const QSize logical = pixmap.size() / pixmap.devicePixelRatio();
            const QRect iconRect(x, centerY - logical.height() / 2, logical.width(), logical.height());
            painter->drawPixmap(iconRect, pixmap);
            x += logical.width();
        }
    }
    x += 8;

    QColor textColor = tokenColor(m_tokens.text1);
    if (selected || running) {
        textColor = tokenColor(m_tokens.accent);
    } else if (status == QLatin1String("failure")) {
        textColor = tokenColor(m_tokens.red);
    }

    const int available = rect.right() - x - 4;
    if (available > 0 && !text.isEmpty()) {
        painter->setFont(opt.font);
        painter->setPen(textColor);
        const QFontMetrics metrics(opt.font);
        const QString elided = metrics.elidedText(text, Qt::ElideRight, available);
        painter->drawText(QRect(x, rect.top(), available, rect.height()), Qt::AlignLeft | Qt::AlignVCenter, elided);
    }

    painter->restore();
}

LogLevelBadgeDelegate::LogLevelBadgeDelegate(QObject* parent)
    : QStyledItemDelegate(parent), m_tokens(ThemeManager::tokens(true)), m_metrics(ThemeManager::layoutMetrics()) {}

void LogLevelBadgeDelegate::setTheme(const ThemeTokens& tokens, const LayoutMetrics& metrics) {
    m_tokens = tokens;
    m_metrics = metrics;
}

QColor LogLevelBadgeDelegate::badgeForeground(const QString& levelText) const {
    if (levelText == QLatin1String("ERROR")) {
        return tokenColor(m_tokens.red);
    }
    if (levelText == QLatin1String("WARN")) {
        return tokenColor(m_tokens.warn);
    }
    if (levelText == QLatin1String("SUCCESS")) {
        return tokenColor(m_tokens.green);
    }
    if (levelText == QLatin1String("DEBUG")) {
        return tokenColor(m_tokens.text3);
    }
    return tokenColor(m_tokens.accent);
}

void LogLevelBadgeDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                                  const QModelIndex& index) const {
    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);

    // 级别列的底色完全由徽标本身承担，行背景只保留 hover / 选中。
    QStyleOptionViewItem background = opt;
    background.backgroundBrush = QBrush();
    drawBackgroundOnly(painter, background, option.widget);

    const QString text = opt.text;
    if (text.isEmpty()) {
        return;
    }

    const QColor foreground = badgeForeground(text);
    QColor badgeBackground;
    if (text == QLatin1String("ERROR")) {
        badgeBackground = tokenColor(m_tokens.redDim);
    } else if (text == QLatin1String("WARN")) {
        badgeBackground = tokenColor(m_tokens.warnDim);
    } else if (text == QLatin1String("SUCCESS")) {
        badgeBackground = tokenColor(m_tokens.greenDim);
    } else if (text == QLatin1String("DEBUG")) {
        badgeBackground = dimOf(tokenColor(m_tokens.text3), 0.14);
    } else {
        badgeBackground = tokenColor(m_tokens.accentDim);
    }
    if (!badgeBackground.isValid()) {
        badgeBackground = dimOf(foreground, 0.14);
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    QFont font = opt.font;
    font.setWeight(QFont::DemiBold);
    painter->setFont(font);

    const QFontMetrics metrics(font);
    const int maxWidth = qMax(24, opt.rect.width() - 8);
    const int badgeWidth = qBound(24, metrics.horizontalAdvance(text) + 14, maxWidth);
    const int badgeHeight = qBound(14, opt.rect.height() - 8, 18);
    const QRectF badge(opt.rect.center().x() - badgeWidth / 2.0, opt.rect.center().y() - badgeHeight / 2.0, badgeWidth,
                       badgeHeight);

    painter->setPen(Qt::NoPen);
    painter->setBrush(badgeBackground);
    painter->drawRoundedRect(badge, m_metrics.badgeRadius, m_metrics.badgeRadius);

    painter->setPen(foreground);
    painter->drawText(badge, Qt::AlignCenter, text);

    painter->restore();
}

} // namespace DeepLux

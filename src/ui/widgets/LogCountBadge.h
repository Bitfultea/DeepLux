#pragma once

#include "../ThemeManager.h"

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QLabel>
#include <QPaintEvent>
#include <QPainter>
#include <QRectF>
#include <QSize>

namespace DeepLux {

/**
 * 页签数量徽标（设计稿 .tab .cnt）。
 *
 * 不能用 QSS 画：实测 QTabBar::setTabButton 挂上去的子控件既吃不到父级 QSS，
 * 它自己的 setStyleSheet 也不生效（探针：红底黄字 setStyleSheet 前后像素一致，
 * WA_StyledBackground 仍为 0）。因此这里直接接管 paintEvent，用 ThemeTokens
 * 显式画胶囊；主题切换时由外部重设 tokens。
 */
class LogCountBadge : public QLabel {
public:
    explicit LogCountBadge(QWidget* parent = nullptr) : QLabel(parent), m_tokens(ThemeManager::tokens(true)) {
        setObjectName(QStringLiteral("LogCountBadge"));
        setFocusPolicy(Qt::NoFocus);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        // QTabBar 给 tab button 分配宽度时忽略 sizeHint()，实测只给 16px，
        // 与 17px 高度相同 → 8px 圆角把它压成圆。固定宽度强制成设计稿的胶囊。
        setFixedWidth(30);
        setText(QStringLiteral("0"));
    }

    void setTheme(const ThemeTokens& tokens) {
        m_tokens = tokens;
        updateGeometry();
        update();
    }

    QSize sizeHint() const override {
        QFont font;
        font.setFamily(ThemeManager::monoFamily());
        font.setPixelSize(10);
        const int textWidth = QFontMetrics(font).horizontalAdvance(text());
        return QSize(qMax(20, textWidth + 10), 17);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setBrush(QColor(m_tokens.raised));
        painter.setPen(QPen(QColor(m_tokens.border), 1.0));
        painter.drawRoundedRect(QRectF(0.5, 0.5, width() - 1.0, height() - 1.0), 8.0, 8.0);

        QFont font = painter.font();
        font.setFamily(ThemeManager::monoFamily());
        font.setPixelSize(10);
        painter.setFont(font);
        painter.setPen(QColor(m_tokens.text2));
        painter.drawText(rect(), Qt::AlignCenter, text());
    }

private:
    ThemeTokens m_tokens;
};

} // namespace DeepLux

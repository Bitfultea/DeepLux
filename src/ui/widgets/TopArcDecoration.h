#pragma once

#include "ui/ThemeManager.h"

#include <QColor>
#include <QWidget>

class QPaintEvent;
class QPainterPath;

namespace DeepLux {

/**
 * @brief 顶栏底边两端的 8px 外卷弧装饰层。
 *
 * 透明、鼠标穿透的覆盖层；不接管任何布局或交互，只在 MainWindow 的 resize/show/主题切换
 * 时由 updateTopArcGeometry() 重新定位。颜色取自 ThemeTokens::panel，与顶栏保持一致。
 */
class TopArcDecoration : public QWidget {
    Q_OBJECT

public:
    /// 外卷（设计稿默认）/ 正弧（QSS 风格降级）/ 直角（关闭自绘）。
    enum class ArcMode { Outward, Round, Off };
    Q_ENUM(ArcMode)

    explicit TopArcDecoration(QWidget* parent = nullptr);

    /// 注入主题色与尺寸；m_arc 与面板圆角同源，m_spacing 仅用于正弧降级形态。
    void setTheme(const ThemeTokens& tokens, const LayoutMetrics& m);

    /// 摆放到工具栏底边：x=left, y=bottomY, width=width, height=arcRadius+1。
    void placeAt(int bottomY, int left, int width);

    void setMode(ArcMode mode);

    int arcRadius() const {
        return m_arc;
    }
    int spacing() const {
        return m_spacing;
    }
    ArcMode mode() const {
        return m_mode;
    }
    QColor panelColor() const {
        return m_panelColor;
    }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QPainterPath leftFootPath() const;
    QPainterPath rightFootPath() const;

    QColor m_panelColor;
    int m_arc = 8;
    int m_spacing = 6;
    ArcMode m_mode = ArcMode::Outward;
};

} // namespace DeepLux

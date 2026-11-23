#pragma once

#include <QColor>
#include <QWidget>

namespace DeepLux {

/**
 * 面板圆角覆盖层：把宿主面板的四个角补成圆角。
 *
 * 为什么不在面板上直接写 border-radius：面板里第一个/最后一个子控件（标题栏、
 * 页签条、流程树、状态条、图像控件……）都是不透明的，会盖住容器自己画的圆角；
 * 而且子控件与容器同色，就算子控件自己圆角也看不出形状。所以这里在面板之上再挂
 * 一层透明覆盖层，只补四个 r×r 角里「圆角之外」的那一小块缺口。
 *
 * 关键约定：覆盖层只画缺口，绝不重画缺口以内。
 * 早先的实现是「先把整个角刷成面板外底色、再按圆角路径还原面板色」，那条
 * fillPath(rounded, panel) 会把落在角里的子控件一起抹掉——页签条贴着面板左上角，
 * 它的 1px 圆角描边就是这样消失的（表现为「流程/运行日志页签左上角缺像素」）。
 * 现在缺口以内原样保留：那里本来就是面板色（或本该显示的控件），无需覆盖层插手。
 *
 * 覆盖层鼠标事件全穿透，不参与布局；宿主 resize/show 时自动贴合并置顶。
 */
class PanelCornerOverlay : public QWidget {
    Q_OBJECT

public:
    explicit PanelCornerOverlay(QWidget* host, int radius = 8);

    /// 边框色 / 面板之外的底色（面板落在 workspace 上）。radius<=0 时不绘制。
    void setAppearance(const QColor& border, const QColor& outside, int radius);

    int radius() const {
        return m_radius;
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void syncToHost();

    int m_radius;
    QColor m_border;
    QColor m_outside;
};

} // namespace DeepLux

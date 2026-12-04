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
 * 一层透明覆盖层补四个 r×r 角的圆角缺口。
 *
 * 默认只画缺口，不重画缺口以内；当宿主角内包含透明子控件时，可指定 cornerFill 统一底色。
 * 这个选项只适用于内容控件避开圆角区域的宿主；紧贴边缘的页签和按钮不能被覆盖。
 * 曾经无条件重画角内面板色会抹掉贴边页签的描边，因此普通面板仍保持默认行为。
 *
 * 覆盖层鼠标事件全穿透，不参与布局；宿主 resize/show 时自动贴合并置顶。
 */
class PanelCornerOverlay : public QWidget {
    Q_OBJECT

public:
    explicit PanelCornerOverlay(QWidget* host, int radius = 8);

    /// 边框色 / 面板之外底色 / 可选角内底色。radius<=0 时不绘制。
    void setAppearance(const QColor& border, const QColor& outside, int radius, const QColor& cornerFill = QColor());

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
    QColor m_cornerFill;
};

} // namespace DeepLux

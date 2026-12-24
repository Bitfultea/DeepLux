#include "DetachableHostWindow.h"

#include <QCloseEvent>
#include <QHBoxLayout>
#include <QSizePolicy>
#include <QVBoxLayout>

namespace DeepLux {

DetachableHostWindow::DetachableHostWindow(QWidget* parent) : QWidget(parent) {
    setWindowFlag(Qt::Window, true);
    setObjectName(QStringLiteral("DetachableHostWindow"));

    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    auto* topBar = new QWidget(this);
    topBar->setObjectName(QStringLiteral("DetachHostTopBar"));
    auto* topLayout = new QHBoxLayout(topBar);
    topLayout->setContentsMargins(8, 4, 8, 4);
    topLayout->setSpacing(6);
    m_titleLabel = new QLabel(tr("独立窗口"), topBar);
    m_titleLabel->setObjectName(QStringLiteral("DetachHostTitle"));
    topLayout->addWidget(m_titleLabel);
    topLayout->addStretch();
    m_reattachBtn = new QToolButton(topBar);
    m_reattachBtn->setObjectName(QStringLiteral("DetachReattachBtn"));
    m_reattachBtn->setText(tr("归位到主窗口"));
    m_reattachBtn->setToolTip(tr("把内容放回主窗口原布局"));
    topLayout->addWidget(m_reattachBtn);
    rootLayout->addWidget(topBar);

    m_contentHost = new QWidget(this);
    m_contentHost->setObjectName(QStringLiteral("DetachHostContent"));
    auto* contentLayout = new QVBoxLayout(m_contentHost);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);
    rootLayout->addWidget(m_contentHost, 1);

    connect(m_reattachBtn, &QToolButton::clicked, this, &DetachableHostWindow::reattachRequested);
    resize(960, 640);
}

void DetachableHostWindow::adoptContent(QWidget* content) {
    if (!content || content == m_content) {
        return;
    }
    m_content = content;
    content->setParent(m_contentHost);
    content->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    if (auto* layout = qobject_cast<QVBoxLayout*>(m_contentHost->layout())) {
        layout->addWidget(content);
    }
    content->show();
}

void DetachableHostWindow::setHostTitle(const QString& title) {
    m_titleLabel->setText(title);
    setWindowTitle(title);
}

void DetachableHostWindow::closeEvent(QCloseEvent* event) {
    // 无论以何种方式关闭都发出归位请求：MainWindow 把内容归还原布局后再销毁本窗口，
    // 避免内容随窗口销毁而在 DisplayManager/Tab 宿主结构中留下悬空引用。
    emit reattachRequested();
    QWidget::closeEvent(event);
}

} // namespace DeepLux
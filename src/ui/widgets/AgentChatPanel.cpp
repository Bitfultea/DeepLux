#include "AgentChatPanel.h"

#include "AppIconProvider.h"
#include "core/agent/AgentSessionStore.h"
#include "core/agent/ILLMClient.h"

#include <QApplication>
#include <QClipboard>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace DeepLux {

AgentChatPanel::AgentChatPanel(QWidget* parent) : QWidget(parent) {
    setupUi();
    setAcceptDrops(true);
    // 加载持久化输入历史（只读合并：↑/↓ 翻阅可回溯历史输入）
    m_inputHistory = AgentSessionStore::loadInputHistory(kMaxInputHistory);
}
AgentChatPanel::~AgentChatPanel() = default;

void AgentChatPanel::setupUi() {
    setObjectName("AgentChatPanel");
    auto* main = new QVBoxLayout(this);
    main->setContentsMargins(0, 0, 0, 0);
    main->setSpacing(0);

    m_statusStrip = new QWidget(this);
    m_statusStrip->setObjectName("AgentChatStatusStrip");
    m_statusStrip->setFixedHeight(24);
    auto* status = new QHBoxLayout(m_statusStrip);
    status->setContentsMargins(12, 0, 10, 0);
    status->setSpacing(12);
    m_statusLabel = new QLabel(this);
    m_statusLabel->setObjectName("AgentChatStatusLabel");
    status->addWidget(m_statusLabel);
    status->addStretch();
    m_usageLabel = new QLabel(this);
    m_usageLabel->setObjectName("AgentChatUsageLabel");
    m_usageLabel->hide();
    m_messageCountLabel = new QLabel(this);
    m_messageCountLabel->setObjectName("AgentChatMessageCountLabel");
    m_toolCountLabel = new QLabel(this);
    m_toolCountLabel->setObjectName("AgentChatToolCountLabel");
    m_attachmentCountLabel = new QLabel(this);
    m_attachmentCountLabel->setObjectName("AgentChatAttachmentCountLabel");
    status->addWidget(m_usageLabel);
    status->addWidget(m_messageCountLabel);
    status->addWidget(m_toolCountLabel);
    status->addWidget(m_attachmentCountLabel);
    m_compactButton = new QToolButton(this);
    m_compactButton->setObjectName("AgentCompactButton");
    m_compactButton->setFixedSize(22, 22);
    m_compactButton->setText(QStringLiteral("压"));
    m_compactButton->setToolTip(tr("压缩历史上下文（或输入 /compact）"));
    m_compactButton->setAccessibleName(tr("压缩历史上下文"));
    connect(m_compactButton, &QToolButton::clicked, this, &AgentChatPanel::compactRequested);
    status->addWidget(m_compactButton);
    m_checkpointButton = new QToolButton(this);
    m_checkpointButton->setObjectName("AgentCheckpointButton");
    m_checkpointButton->setFixedSize(22, 22);
    m_checkpointButton->setText(QStringLiteral("档"));
    m_checkpointButton->setToolTip(tr("会话与工程检查点"));
    m_checkpointButton->setAccessibleName(tr("会话与工程检查点"));
    connect(m_checkpointButton, &QToolButton::clicked, this, [this]() {
        emit checkpointMenuRequested(m_checkpointButton->mapToGlobal(QPoint(0, m_checkpointButton->height())));
    });
    status->addWidget(m_checkpointButton);
    m_latestButton = new QToolButton(this);
    m_latestButton->setObjectName("AgentLatestMessage");
    m_latestButton->setFixedSize(24, 24);
    m_latestButton->setToolTip(tr("回到最新消息"));
    m_latestButton->setAccessibleName(tr("回到最新消息"));
    connect(m_latestButton, &QToolButton::clicked, this, &AgentChatPanel::scrollToBottom);
    status->addWidget(m_latestButton);
    m_latestButton->hide();
    main->addWidget(m_statusStrip);

    m_planCard = new QWidget(this);
    m_planCard->setObjectName("AgentPlanCard");
    auto* planLayout = new QVBoxLayout(m_planCard);
    planLayout->setContentsMargins(12, 6, 12, 6);
    planLayout->setSpacing(3);
    m_planHeaderLabel = new QLabel(m_planCard);
    m_planHeaderLabel->setObjectName("AgentPlanHeader");
    planLayout->addWidget(m_planHeaderLabel);
    m_planStepsLayout = new QVBoxLayout();
    m_planStepsLayout->setContentsMargins(0, 0, 0, 0);
    m_planStepsLayout->setSpacing(2);
    planLayout->addLayout(m_planStepsLayout);
    m_planCard->hide();
    main->addWidget(m_planCard);

    m_scrollArea = new QScrollArea(this);
    m_scrollArea->setObjectName("AgentMessageScroll");
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scrollArea->setFrameStyle(QFrame::NoFrame);
    m_messagesContainer = new QWidget();
    m_messagesContainer->setObjectName("AgentMessages");
    m_messagesLayout = new QVBoxLayout(m_messagesContainer);
    m_messagesLayout->setAlignment(Qt::AlignTop);
    m_messagesLayout->setContentsMargins(8, 2, 8, 4);
    m_messagesLayout->setSpacing(2);
    m_emptyLabel = new QLabel(tr("开始新的对话"), m_messagesContainer);
    m_emptyLabel->setAlignment(Qt::AlignCenter);
    m_emptyLabel->setMinimumHeight(48);
    m_messagesLayout->addWidget(m_emptyLabel);
    m_messagesLayout->addStretch();
    m_scrollArea->setWidget(m_messagesContainer);
    main->addWidget(m_scrollArea, 1);
    auto* scrollbar = m_scrollArea->verticalScrollBar();
    connect(scrollbar, &QScrollBar::valueChanged, this, [this, scrollbar](int value) {
        m_followTail = value >= scrollbar->maximum() - 8;
        if (m_latestButton)
            m_latestButton->setVisible(!m_followTail);
    });
    connect(scrollbar, &QScrollBar::rangeChanged, this, [this, scrollbar](int, int maximum) {
        if (m_followTail)
            scrollbar->setValue(maximum);
        if (m_latestButton)
            m_latestButton->setVisible(!m_followTail);
    });

    // The attachment strip scrolls horizontally without increasing the composer height.
    auto* attachments = new QScrollArea(this);
    attachments->setObjectName("AgentAttachmentScroll");
    attachments->setFrameShape(QFrame::NoFrame);
    attachments->setWidgetResizable(true);
    attachments->setFixedHeight(70);
    attachments->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_attachmentBar = new QWidget();
    auto* attachmentLayout = new QHBoxLayout(m_attachmentBar);
    attachmentLayout->setContentsMargins(12, 4, 12, 4);
    attachmentLayout->setSpacing(6);
    attachmentLayout->addStretch();
    attachments->setWidget(m_attachmentBar);
    main->addWidget(attachments);
    attachments->hide();

    auto* composer = new QWidget(this);
    composer->setObjectName("AgentComposer");
    auto* inputLayout = new QHBoxLayout(composer);
    inputLayout->setContentsMargins(8, 5, 8, 5);
    inputLayout->setSpacing(6);
    m_attachButton = new QToolButton(composer);
    m_attachButton->setObjectName("AgentAttachImage");
    m_attachButton->setToolTip(tr("添加图片"));
    m_attachButton->setAccessibleName(tr("添加图片"));
    m_attachButton->setFixedSize(30, 30);
    connect(m_attachButton, &QToolButton::clicked, this, [this]() {
        const QStringList paths = QFileDialog::getOpenFileNames(
            this, tr("添加图片"), QString(), tr("图片 (*.png *.jpg *.jpeg *.bmp *.tif *.tiff *.webp)"));
        for (const QString& path : paths)
            addImageAttachment(QPixmap(path));
    });
    inputLayout->addWidget(m_attachButton, 0, Qt::AlignBottom);
    m_inputEdit = new QPlainTextEdit(composer);
    m_inputEdit->setObjectName("AgentMessageInput");
    m_inputEdit->setPlaceholderText(tr("输入 Agent 指令（@模块、#流程、$变量、/compact）…"));
    m_inputEdit->setAccessibleName(tr("Agent 消息"));
    m_inputEdit->setToolTip(tr("Enter 发送，Shift+Enter 换行，↑/↓ 翻阅历史；支持 @模块 / #流程 / $变量 补全"));

    m_mentionPopup = new QListWidget(this);
    m_mentionPopup->setObjectName("AgentMentionPopup");
    m_mentionPopup->setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint);
    m_mentionPopup->setFocusPolicy(Qt::NoFocus);
    m_mentionPopup->setMaximumHeight(160);
    m_mentionPopup->setMinimumWidth(220);
    m_mentionPopup->hide();
    connect(m_mentionPopup, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item) {
            m_mentionPopup->setCurrentItem(item);
            applySelectedMention();
        }
    });
    m_inputEdit->installEventFilter(this);
    m_inputEdit->setFrameShape(QFrame::NoFrame);
    m_inputEdit->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_inputEdit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_inputEdit->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    connect(m_inputEdit, &QPlainTextEdit::textChanged, this, &AgentChatPanel::onInputChanged);
    inputLayout->addWidget(m_inputEdit, 1);
    m_sendButton = new QToolButton(composer);
    m_sendButton->setObjectName("AgentSendMessage");
    m_sendButton->setFixedSize(30, 30);
    m_sendButton->setAccessibleName(tr("发送消息"));
    connect(m_sendButton, &QToolButton::clicked, this, &AgentChatPanel::onSendClicked);
    inputLayout->addWidget(m_sendButton, 0, Qt::AlignBottom);
    // 停止按钮（设计 §5.6）：仅在思考/执行中可见，点击请求控制器中止当前轮
    m_stopButton = new QToolButton(composer);
    m_stopButton->setObjectName("AgentStopMessage");
    m_stopButton->setFixedSize(30, 30);
    m_stopButton->setToolTip(tr("停止当前轮"));
    m_stopButton->setAccessibleName(tr("停止当前轮"));
    connect(m_stopButton, &QToolButton::clicked, this, [this]() {
        m_stopButton->setEnabled(false); // 连点保护：等待控制器回 agentTurnAborted
        emit stopRequested();
    });
    m_stopButton->hide();
    inputLayout->addWidget(m_stopButton, 0, Qt::AlignBottom);
    main->addWidget(composer);

    m_thinkingTimer = new QTimer(this);
    m_thinkingTimer->setSingleShot(true);
    connect(m_thinkingTimer, &QTimer::timeout, this, &AgentChatPanel::onThinkingTimeout);
    applyTheme(false);
    updateInputHeight();
    updateStatusStrip();
}

void AgentChatPanel::onInputChanged() {
    updateInputHeight();
    updateSendButton();
    // 程序填充输入历史期间不弹 @补全、不复位历史索引
    if (m_applyingHistory)
        return;
    m_historyIndex = -1;
    updateMentionPopup();
}

void AgentChatPanel::updateInputHeight() {
    int lines = 0;
    for (QTextBlock block = m_inputEdit->document()->begin(); block.isValid(); block = block.next())
        lines += qMax(1, block.layout()->lineCount());
    m_lineHeight = m_inputEdit->fontMetrics().lineSpacing();
    const int bounded = qBound(m_inputMinLines, lines, m_inputMaxLines);
    m_inputEdit->setFixedHeight(qMax(30, bounded * m_lineHeight + 8));
    m_inputEdit->setVerticalScrollBarPolicy(lines > m_inputMaxLines ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
}

void AgentChatPanel::insertMessage(AgentMessageBubble* bubble) {
    if (!m_emptyLabel || !m_messagesLayout)
        return;
    m_emptyLabel->hide();
    m_messagesLayout->insertWidget(m_messagesLayout->count() - 1, bubble);
}

void AgentChatPanel::addMessage(AgentMessageBubble::Sender sender, const QString& text, const QList<QPixmap>& images) {
    if ((text.isEmpty() && images.isEmpty()) || !m_messagesContainer || !m_messagesLayout || !m_emptyLabel)
        return;
    auto* bubble = new AgentMessageBubble(sender, text, m_isDark, m_messagesContainer);
    bubble->setImages(images);
    insertMessage(bubble);
    ++m_messageCount;
    updateStatusStrip();
    if (sender == AgentMessageBubble::Sender::Agent)
        m_lastAgentBubble = bubble;
    QTimer::singleShot(0, this, [this]() {
        if (m_followTail)
            scrollToBottom();
    });
}

void AgentChatPanel::appendToLastMessage(const QString& text) {
    // 流式期间内部转向 appendStreamContent，避免两条追加路径打架（设计 §5.5）
    if (m_streamActive) {
        appendStreamContent(text);
        return;
    }
    if (m_lastAgentBubble)
        m_lastAgentBubble->appendText(text);
}

// ---------- 流式气泡（设计 §5.5） ----------

void AgentChatPanel::beginAgentStream() {
    if (m_streamActive && m_streamBubble)
        return;
    m_streamBubble =
        new AgentMessageBubble(AgentMessageBubble::Sender::Agent, QString(), m_isDark, m_messagesContainer);
    m_streamBubble->setReasoningStreaming(true);
    insertMessage(m_streamBubble);
    m_streamActive = true;
    m_stopped = false;
    updateStatusStrip();
    if (m_followTail) {
        QTimer::singleShot(0, this, [this]() { scrollToBottom(); });
    }
}

void AgentChatPanel::appendStreamContent(const QString& text) {
    if (!m_streamActive || !m_streamBubble)
        beginAgentStream();
    if (!m_streamBubble)
        return;
    m_streamBubble->appendText(text);
    m_lastAgentBubble = m_streamBubble;
    if (m_followTail) {
        QTimer::singleShot(0, this, [this]() { scrollToBottom(); });
    }
}

void AgentChatPanel::appendStreamReasoning(const QString& text) {
    if (!m_streamActive || !m_streamBubble)
        beginAgentStream();
    if (!m_streamBubble)
        return;
    m_streamBubble->appendReasoning(text);
    if (m_followTail) {
        QTimer::singleShot(0, this, [this]() { scrollToBottom(); });
    }
}

void AgentChatPanel::finalizeStreamedMessage(const QString& finalContent) {
    if (!m_streamBubble) {
        m_streamActive = false;
        return;
    }
    m_streamBubble->setReasoningStreaming(false);
    const bool hasReasoning = !m_streamBubble->reasoningText().isEmpty();
    if (finalContent.trimmed().isEmpty() && !hasReasoning) {
        // 仅 tool_calls / 无正文：移除空气泡，不增加消息计数（设计 §5.4/§9.1 #19）
        m_messagesLayout->removeWidget(m_streamBubble);
        if (m_lastAgentBubble == m_streamBubble)
            m_lastAgentBubble = nullptr;
        m_streamBubble->deleteLater();
    } else {
        if (!finalContent.isEmpty())
            m_streamBubble->setText(finalContent); // 以终态文本为准（§5.5 U5）
        ++m_messageCount;
        m_lastAgentBubble = m_streamBubble;
    }
    m_streamBubble = nullptr;
    m_streamActive = false;
    if (m_followTail) {
        QTimer::singleShot(0, this, [this]() { scrollToBottom(); });
    }
    updateStatusStrip();
}

void AgentChatPanel::failStreamedMessage(const QString& note) {
    if (!m_streamBubble) {
        m_streamActive = false;
        return;
    }
    m_streamBubble->setReasoningStreaming(false);
    const bool hasContent = !m_streamBubble->text().isEmpty() || !m_streamBubble->reasoningText().isEmpty();
    if (!hasContent) {
        m_messagesLayout->removeWidget(m_streamBubble);
        if (m_lastAgentBubble == m_streamBubble)
            m_lastAgentBubble = nullptr;
        m_streamBubble->deleteLater();
    } else {
        m_streamBubble->appendText(QStringLiteral("\n\n_%1_").arg(note));
        ++m_messageCount;
        m_lastAgentBubble = m_streamBubble;
    }
    m_streamBubble = nullptr;
    m_streamActive = false;
    setThinking(false);
    updateStatusStrip();
}

void AgentChatPanel::abortStreamedMessage(const QString& note) {
    if (!m_streamBubble) {
        m_streamActive = false;
        return;
    }
    m_streamBubble->setReasoningStreaming(false);
    const bool hasContent = !m_streamBubble->text().isEmpty() || !m_streamBubble->reasoningText().isEmpty();
    if (hasContent) {
        // 保留已收内容 + 追加"已停止"标记（设计 §5.4/§6.1）
        m_streamBubble->appendText(QStringLiteral("\n\n_%1_").arg(note));
        ++m_messageCount;
        m_lastAgentBubble = m_streamBubble;
    } else {
        m_messagesLayout->removeWidget(m_streamBubble);
        if (m_lastAgentBubble == m_streamBubble)
            m_lastAgentBubble = nullptr;
        m_streamBubble->deleteLater();
    }
    m_streamBubble = nullptr;
    m_streamActive = false;
    updateStatusStrip();
}

void AgentChatPanel::setLastAgentReasoning(const QString& reasoning) {
    if (!m_lastAgentBubble || reasoning.isEmpty())
        return;
    // R1：非流式/回退响应的 reasoning 也进折叠块；正文保持不含 reasoning
    m_lastAgentBubble->setReasoning(reasoning);
    m_lastAgentBubble->setReasoningStreaming(false);
}

void AgentChatPanel::addImageAttachment(const QPixmap& pixmap) {
    if (pixmap.isNull())
        return;
    // 批3 复核四轮（P2-5）：源头限额（与 AgentController 附件上限对齐），避免
    // "附加成功→发送被控制器拒绝→草稿已清空无法重试"
    // 批3 复核六轮（P2）：超限给出用户可见反馈（状态条提示）——静默丢弃会让
    // 控制器侧的明确错误反馈在正常 UI 路径永远不可达；提示随成功添加/清空复位
    if (m_imageAttachments.size() >= kMaxImageAttachments) {
        m_attachmentNotice = tr("最多 %1 张附件").arg(kMaxImageAttachments);
        updateStatusStrip();
        return;
    }
    m_attachmentNotice.clear();
    m_imageAttachments.append(pixmap);
    rebuildAttachments();
}

void AgentChatPanel::rebuildAttachments() {
    auto* layout = qobject_cast<QHBoxLayout*>(m_attachmentBar->layout());
    while (layout->count() > 1) {
        auto* item = layout->takeAt(0);
        item->widget()->hide();
        item->widget()->deleteLater();
        delete item;
    }
    const ChatTheme theme = m_isDark ? ChatTheme::dark() : ChatTheme::light();
    for (int i = 0; i < m_imageAttachments.size(); ++i) {
        auto* item = new QWidget(m_attachmentBar);
        auto* row = new QHBoxLayout(item);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(2);
        auto* thumbnail = new QLabel(item);
        thumbnail->setFixedSize(48, 40);
        thumbnail->setAlignment(Qt::AlignCenter);
        thumbnail->setPixmap(m_imageAttachments[i].scaled(48, 40, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        row->addWidget(thumbnail);
        auto* remove = new QToolButton(item);
        remove->setObjectName("AgentRemoveAttachment");
        remove->setFixedSize(24, 24);
        remove->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Close, 14, theme.timestampColor));
        remove->setToolTip(tr("移除图片 %1").arg(i + 1));
        remove->setAccessibleName(remove->toolTip());
        connect(remove, &QToolButton::clicked, this, [this, i]() {
            m_imageAttachments.removeAt(i);
            rebuildAttachments();
        });
        row->addWidget(remove);
        layout->insertWidget(layout->count() - 1, item);
    }
    findChild<QScrollArea*>("AgentAttachmentScroll")->setVisible(!m_imageAttachments.isEmpty());
    updateStatusStrip();
}

void AgentChatPanel::clearImageAttachments() {
    m_imageAttachments.clear();
    m_attachmentNotice.clear(); // 批3 复核六轮（P2）：附件清空即复位超限提示
    // 布局清理与附件条可见性统一走 rebuildAttachments()（内部含 updateStatusStrip）
    rebuildAttachments();
}

void AgentChatPanel::showToolPreview(const QList<AgentToolPreviewCard::ToolItem>& tools,
                                     const AgentToolPreviewCard::ConfirmationContext& context) {
    if (!m_messagesContainer || !m_messagesLayout || !m_emptyLabel)
        return;
    clearToolPreview();
    m_emptyLabel->hide();
    m_stopped = false;
    m_pendingToolCount = tools.size();
    m_previewCard = new AgentToolPreviewCard(tools, m_isDark, m_messagesContainer, context);
    m_messagesLayout->insertWidget(m_messagesLayout->count() - 1, m_previewCard);
    // 阶段1 审核整改 R2：批准/拒绝携带展示时绑定的 confirmationId——
    // 控制器校验其与当前批次一致,旧批次迟到事件被拒绝（零副作用）
    const QString confirmationId = context.confirmationId;
    connect(m_previewCard, &AgentToolPreviewCard::confirmed, this, [this, confirmationId]() {
        clearToolPreview();
        emit toolPreviewConfirmed(confirmationId);
    });
    connect(m_previewCard, &AgentToolPreviewCard::cancelled, this, [this, confirmationId]() {
        clearToolPreview();
        emit toolPreviewCancelled(confirmationId);
        m_inputEdit->setFocus();
    });
    updateStatusStrip();
}

void AgentChatPanel::clearToolPreview() {
    if (m_previewCard) {
        if (m_messagesLayout)
            m_messagesLayout->removeWidget(m_previewCard);
        m_previewCard->hide();
        m_previewCard->deleteLater();
        m_previewCard = nullptr;
    }
    m_pendingToolCount = 0;
    updateStatusStrip();
}

void AgentChatPanel::setThinking(bool thinking) {
    m_isThinking = thinking;
    m_isThinkingTimeout = false;
    m_error.clear();
    if (thinking) {
        m_stopped = false;
        m_isExecuting = false;
        m_thinkingTimer->start(60000);
    } else {
        m_thinkingTimer->stop();
    }
    updateStatusStrip();
}

void AgentChatPanel::setExecuting(bool executing) {
    m_isExecuting = executing;
    if (executing) {
        m_stopped = false;
        m_isThinking = false;
        m_error.clear();
        m_thinkingTimer->stop();
    }
    updateStatusStrip();
}

void AgentChatPanel::setStopped() {
    m_stopped = true;
    m_isThinking = false;
    m_isExecuting = false;
    m_isThinkingTimeout = false;
    m_error.clear();
    m_thinkingTimer->stop();
    updateStatusStrip();
}

void AgentChatPanel::updateStopButton() {
    if (!m_stopButton)
        return;
    const bool stoppable = m_isThinking || m_isExecuting || m_pendingToolCount > 0;
    m_stopButton->setVisible(stoppable);
    m_stopButton->setEnabled(stoppable);
    m_stopButton->setToolTip(tr("停止当前轮"));
}

void AgentChatPanel::setError(const QString& error) {
    setThinking(false);
    m_error = error;
    updateStatusStrip();
}

void AgentChatPanel::onThinkingTimeout() {
    m_isThinkingTimeout = true;
    updateStatusStrip();
}

void AgentChatPanel::updateSendButton() {
    const bool busy = m_isThinking || m_isExecuting || m_pendingToolCount > 0;
    const bool canCancel = (m_isThinking || m_isExecuting) && m_pendingToolCount == 0;
    const bool hasDraft = !m_inputEdit->toPlainText().trimmed().isEmpty() || !m_imageAttachments.isEmpty();
    m_sendButton->setEnabled(canCancel || (!busy && hasDraft));
    const auto icon = canCancel ? AppIconProvider::Icon::Stop : AppIconProvider::Icon::Execute;
    m_sendButton->setIcon(AppIconProvider::icon(icon, 18, m_isDark ? Qt::white : QColor("#475569")));
    m_sendButton->setToolTip(canCancel ? tr("取消 Agent 请求") : (busy ? tr("等待当前操作完成") : tr("发送消息")));
    m_sendButton->setAccessibleName(canCancel ? tr("取消 Agent 请求") : tr("发送消息"));
}

void AgentChatPanel::onSendClicked() {
    if ((m_isThinking || m_isExecuting) && m_pendingToolCount == 0) {
        emit cancelRequested();
        return;
    }
    // 待确认批次仍由确认卡管理；不可把发送键复用成绕过确认流程的取消操作。
    if (m_pendingToolCount > 0 || m_composing)
        return;
    const QString text = m_inputEdit->toPlainText().trimmed();
    const QList<QPixmap> images = m_imageAttachments; // 清空前快照
    if (text.isEmpty() && images.isEmpty())
        return;
    if (m_mentionPopup)
        m_mentionPopup->hide();
    if (text == QLatin1String("/compact") && images.isEmpty()) {
        m_inputEdit->clear();
        emit compactRequested();
        m_inputEdit->setFocus();
        return;
    }
    addMessage(AgentMessageBubble::Sender::User, text, images);
    if (!text.isEmpty()) {
        appendInputHistoryEntry(text, true);
        m_historyIndex = -1;
        m_pendingDraft.clear();
    }
    // 批3 复核四轮（P2-5，隔离树实测）：先清空再 emit——控制器同步拒绝时
    // MainWindow 接线在 emit 返回前调用 restoreDraft 回填；若清空发生在
    // emit 之后，回填的草稿会被随即清掉（旧顺序在同步拒绝路径必然丢草稿）
    m_inputEdit->clear();
    clearImageAttachments();
    scrollToBottom();
    if (images.isEmpty())
        emit userMessageSent(text);
    else
        emit userMessageWithImagesSent(text, images);
    m_inputEdit->setFocus();
}

void AgentChatPanel::scrollToBottom() {
    int value = 0;
    int maximum = 0;
    scrollToLatest(value, maximum);
}

bool AgentChatPanel::canScrollToLatest() const {
    return m_scrollArea && m_scrollArea->verticalScrollBar() && m_latestButton;
}

bool AgentChatPanel::scrollToLatest(int& scrollValue, int& scrollMaximum) {
    if (!canScrollToLatest())
        return false;

    m_followTail = true;
    QScrollBar* scrollbar = m_scrollArea->verticalScrollBar();
    scrollbar->setValue(scrollbar->maximum());
    m_latestButton->hide();
    scrollValue = scrollbar->value();
    scrollMaximum = scrollbar->maximum();
    return scrollValue == scrollMaximum;
}

bool AgentChatPanel::eventFilter(QObject* obj, QEvent* event) {
    if (obj == m_inputEdit) {
        if (event->type() == QEvent::Resize)
            QTimer::singleShot(0, this, &AgentChatPanel::updateInputHeight);
        if (event->type() == QEvent::InputMethod)
            m_composing = !static_cast<QInputMethodEvent*>(event)->preeditString().isEmpty();
        if (event->type() == QEvent::KeyPress) {
            auto* key = static_cast<QKeyEvent*>(event);
            if (m_mentionPopup && m_mentionPopup->isVisible()) {
                if (key->key() == Qt::Key_Down) {
                    const int next = qMin(m_mentionPopup->count() - 1, m_mentionPopup->currentRow() + 1);
                    m_mentionPopup->setCurrentRow(next);
                    return true;
                }
                if (key->key() == Qt::Key_Up) {
                    const int prev = qMax(0, m_mentionPopup->currentRow() - 1);
                    m_mentionPopup->setCurrentRow(prev);
                    return true;
                }
                if (key->key() == Qt::Key_Escape) {
                    m_mentionPopup->hide();
                    return true;
                }
                if (key->key() == Qt::Key_Tab || ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
                                                  !(key->modifiers() & Qt::ShiftModifier))) {
                    if (applySelectedMention())
                        return true;
                }
            }
            // ↑/↓ 翻阅输入历史（补全弹窗可见时优先走弹窗导航，见上）；
            // 输入法和 Ctrl/Alt/Shift/Meta 组合键不拦截，保留原生行为
            const bool noModifiers =
                (key->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) ==
                Qt::NoModifier;
            if (!m_composing && noModifiers && key->key() == Qt::Key_Up) {
                if (!m_inputHistory.isEmpty()) {
                    const bool browsingHistory = m_historyIndex >= 0 && m_historyIndex < m_inputHistory.size() &&
                                                 m_inputEdit->toPlainText() == m_inputHistory.at(m_historyIndex);
                    if (browsingHistory || isCursorOnFirstVisualLine()) {
                        if (m_historyIndex < 0) {
                            m_pendingDraft = m_inputEdit->toPlainText();
                            m_historyIndex = m_inputHistory.size() - 1;
                        } else if (m_historyIndex > 0) {
                            --m_historyIndex;
                        }
                        applyInputHistoryText(m_inputHistory.at(m_historyIndex));
                        return true;
                    }
                }
            } else if (!m_composing && noModifiers && key->key() == Qt::Key_Down) {
                if (m_historyIndex >= 0 && m_historyIndex < m_inputHistory.size()) {
                    const bool browsingHistory = m_inputEdit->toPlainText() == m_inputHistory.at(m_historyIndex);
                    if (browsingHistory || isCursorOnLastVisualLine()) {
                        if (m_historyIndex < m_inputHistory.size() - 1) {
                            ++m_historyIndex;
                            applyInputHistoryText(m_inputHistory.at(m_historyIndex));
                        } else {
                            m_historyIndex = -1;
                            const QString draft = m_pendingDraft;
                            m_pendingDraft.clear();
                            applyInputHistoryText(draft);
                        }
                        return true;
                    }
                }
            }
            if (key->matches(QKeySequence::Paste)) {
                const auto* mime = QApplication::clipboard()->mimeData();
                if (mime->hasImage()) {
                    addImageAttachment(QPixmap::fromImage(qvariant_cast<QImage>(mime->imageData())));
                    return true;
                }
            }
            if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
                !(key->modifiers() & Qt::ShiftModifier) && !m_composing) {
                if (m_isThinking || m_pendingToolCount > 0)
                    return true;
                onSendClicked();
                return true;
            }
        }
    }
    return QWidget::eventFilter(obj, event);
}

void AgentChatPanel::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasImage() || event->mimeData()->hasUrls())
        event->acceptProposedAction();
}

void AgentChatPanel::dropEvent(QDropEvent* event) {
    const auto* mime = event->mimeData();
    if (mime->hasImage())
        addImageAttachment(QPixmap::fromImage(qvariant_cast<QImage>(mime->imageData())));
    else if (mime->hasUrls()) {
        for (const QUrl& url : mime->urls())
            if (url.isLocalFile())
                addImageAttachment(QPixmap(url.toLocalFile()));
    }
    event->acceptProposedAction();
}

void AgentChatPanel::applyTheme(bool isDark) {
    m_isDark = isDark;
    const ChatTheme theme = isDark ? ChatTheme::dark() : ChatTheme::light();
    setStyleSheet(QString("QWidget#AgentChatPanel,QWidget#AgentMessages { background:%1; }"
                          "QScrollArea { border:0; background:%1; }"
                          "QWidget#AgentChatStatusStrip { background:%1; border-bottom:1px solid %2; }"
                          "QWidget#AgentComposer { background:%3; border-top:1px solid %2; }"
                          "QLabel { color:%4; background:transparent; font-size:11px; }"
                          "QPlainTextEdit { background:%3; color:%5; border:0; padding:3px 4px; font-size:14px; }"
                          "QPlainTextEdit:focus { background:%1; }"
                          "QToolButton { border:0; background:transparent; border-radius:4px; }"
                          "QToolButton:hover,QToolButton:focus { background:%2; }"
                          "QToolButton#AgentSendMessage { background:%6; }"
                          "QToolButton#AgentSendMessage:disabled { background:%2; }")
                      .arg(theme.windowBg.name(), theme.inputBorder.name(), theme.inlineCodeBg.name(),
                           theme.timestampColor.name(), theme.userFg.name(), theme.userName.name()));
    m_sendButton->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Execute, 18, Qt::white));
    if (m_stopButton)
        m_stopButton->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Stop, 16, theme.errorColor));
    m_attachButton->setIcon(AppIconProvider::icon(AppIconProvider::Icon::LoadImage, 18, theme.timestampColor));
    if (m_latestButton)
        m_latestButton->setIcon(AppIconProvider::icon(AppIconProvider::Icon::MoveDown, 16, theme.userName));
    if (m_messagesContainer) {
        for (auto* message : m_messagesContainer->findChildren<AgentMessageBubble*>())
            message->applyTheme(isDark);
    }
    if (m_previewCard)
        m_previewCard->applyTheme(isDark);
    if (m_streamBubble)
        m_streamBubble->applyTheme(isDark);
    rebuildAttachments();
    updateInputHeight();
    updateSendButton();
}

void AgentChatPanel::updateStatusStrip() {
    const ChatTheme theme = m_isDark ? ChatTheme::dark() : ChatTheme::light();
    const bool error = !m_error.isEmpty();
    if (m_statusLabel) {
        QColor statusColor = error ? theme.errorColor : theme.statusColor;
        if (error) {
            m_statusLabel->setText(tr("请求失败"));
        } else if (m_stopped) {
            m_statusLabel->setText(tr("已停止"));
        } else if (m_pendingToolCount > 0) {
            m_statusLabel->setText(tr("等待确认"));
        } else if (m_isThinkingTimeout) {
            m_statusLabel->setText(tr("请求超时"));
            statusColor = theme.errorColor;
        } else if (m_isExecuting) {
            m_statusLabel->setText(tr("执行中（可停止）"));
        } else if (m_isThinking) {
            m_statusLabel->setText(tr("● Agent 正在思考"));
        } else if (!m_attachmentNotice.isEmpty()) {
            // 批3 复核六轮（P2）：附件超限提示经状态条对用户可见
            m_statusLabel->setText(m_attachmentNotice);
            statusColor = theme.errorColor;
        } else {
            m_statusLabel->setText(tr("Agent 就绪"));
        }
        m_statusLabel->setToolTip(m_error);
        m_statusLabel->setStyleSheet(QString("color: %1; font-size: 12px; font-weight: 600;").arg(statusColor.name()));
    }
    if (m_messageCountLabel) {
        m_messageCountLabel->setText(tr("消息 %1").arg(m_messageCount));
        m_messageCountLabel->setVisible(m_messageCount > 0);
    }
    if (m_toolCountLabel) {
        m_toolCountLabel->setText(tr("待确认 %1").arg(m_pendingToolCount));
        m_toolCountLabel->setVisible(m_pendingToolCount > 0);
    }
    if (m_attachmentCountLabel) {
        // 批3 复核七轮（P2）：超限提示经附件计数器常显——状态条主文本在
        // 思考/超时态让位于运行状态，而用户忙碌期仍可添加附件，提示不得
        // 因状态优先级竞争而不可见（空闲态另经主文本错误色展示）
        if (!m_attachmentNotice.isEmpty())
            m_attachmentCountLabel->setText(m_attachmentNotice);
        else
            m_attachmentCountLabel->setText(tr("附件 %1").arg(m_imageAttachments.size()));
        m_attachmentCountLabel->setVisible(!m_imageAttachments.isEmpty() || !m_attachmentNotice.isEmpty());
    }
    updateStopButton();
    updateSendButton();
}

void AgentChatPanel::restoreDraft(const QString& text, const QList<QPixmap>& images) {
    // 批3 复核二轮（P2-7）/四轮（P2-5）：控制器拒绝后回填草稿（文本 + 限额内
    // 附件）。附件经公共入口 addImageAttachment 逐个回填：限额与附件条刷新
    // 复用同一实现，不依赖内部布局细节
    if (!text.isEmpty())
        m_inputEdit->setPlainText(text);
    for (const QPixmap& pixmap : images)
        addImageAttachment(pixmap);
    m_inputEdit->setFocus();
}

QString AgentChatPanel::inputDraftText() const {
    return m_inputEdit->toPlainText();
}

void AgentChatPanel::setMentionProvider(MentionProvider provider) {
    m_mentionProvider = std::move(provider);
}

void AgentChatPanel::updateMentionPopup() {
    if (!m_mentionPopup || !m_mentionProvider || !m_inputEdit) {
        if (m_mentionPopup)
            m_mentionPopup->hide();
        return;
    }
    const QTextCursor cursor = m_inputEdit->textCursor();
    const QString text = m_inputEdit->toPlainText();
    const int pos = qMin(cursor.position(), text.size());
    int triggerIdx = -1;
    QChar triggerChar;
    for (int i = pos - 1; i >= 0; --i) {
        const QChar ch = text.at(i);
        if (ch.isSpace())
            break;
        if (ch == QLatin1Char('@') || ch == QLatin1Char('#') || ch == QLatin1Char('$')) {
            if (i == 0 || text.at(i - 1).isSpace()) {
                triggerIdx = i;
                triggerChar = ch;
            }
            break;
        }
    }
    if (triggerIdx < 0) {
        m_mentionStartPos = -1;
        m_mentionPopup->hide();
        return;
    }
    const QString filter = text.mid(triggerIdx + 1, pos - triggerIdx - 1).toLower();
    const QList<MentionEntry> entries = m_mentionProvider(triggerChar);
    m_mentionPopup->clear();
    for (const MentionEntry& entry : entries) {
        if (!filter.isEmpty() && !entry.display.toLower().contains(filter) &&
            !entry.insertText.toLower().contains(filter) && !entry.detail.toLower().contains(filter)) {
            continue;
        }
        auto* item = new QListWidgetItem(
            entry.detail.isEmpty() ? entry.display : QStringLiteral("%1  —  %2").arg(entry.display, entry.detail));
        item->setData(Qt::UserRole, entry.insertText);
        m_mentionPopup->addItem(item);
    }
    if (m_mentionPopup->count() == 0) {
        m_mentionStartPos = -1;
        m_mentionPopup->hide();
        return;
    }
    m_mentionStartPos = triggerIdx;
    m_mentionPopup->setCurrentRow(0);
    const QRect cursorRect = m_inputEdit->cursorRect();
    const QPoint globalPos = m_inputEdit->mapToGlobal(cursorRect.topLeft());
    const int popupHeight = qMin(160, m_mentionPopup->sizeHintForRow(0) * m_mentionPopup->count() + 8);
    m_mentionPopup->resize(qMax(240, m_inputEdit->width() / 2), popupHeight);
    m_mentionPopup->move(globalPos.x(), globalPos.y() - popupHeight - 4);
    m_mentionPopup->show();
}

bool AgentChatPanel::applySelectedMention() {
    if (!m_mentionPopup || !m_mentionPopup->isVisible() || m_mentionStartPos < 0)
        return false;
    QListWidgetItem* item = m_mentionPopup->currentItem();
    if (!item)
        return false;
    const QString insertText = item->data(Qt::UserRole).toString();
    if (insertText.isEmpty())
        return false;
    QTextCursor cursor = m_inputEdit->textCursor();
    const int pos = cursor.position();
    if (pos < m_mentionStartPos)
        return false;
    cursor.setPosition(m_mentionStartPos);
    cursor.setPosition(pos, QTextCursor::KeepAnchor);
    cursor.insertText(insertText + QLatin1Char(' '));
    m_inputEdit->setTextCursor(cursor);
    m_mentionStartPos = -1;
    m_mentionPopup->hide();
    return true;
}

// ---------- 输入历史（↑/↓ 翻阅） ----------

void AgentChatPanel::setInputHistory(const QStringList& history) {
    QStringList normalized;
    for (const QString& raw : history) {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty() || (!normalized.isEmpty() && normalized.last() == trimmed))
            continue;
        normalized.append(trimmed);
    }
    while (normalized.size() > kMaxInputHistory)
        normalized.removeFirst();
    m_inputHistory = normalized;
    m_historyIndex = -1;
    m_pendingDraft.clear();
}

void AgentChatPanel::appendInputHistoryEntry(const QString& text, bool persist) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return;
    if (m_inputHistory.isEmpty() || m_inputHistory.last() != trimmed) {
        m_inputHistory.append(trimmed);
        while (m_inputHistory.size() > kMaxInputHistory)
            m_inputHistory.removeFirst();
    }
    if (persist && m_persistInputHistory)
        AgentSessionStore::saveInputHistory(m_inputHistory, kMaxInputHistory);
}

void AgentChatPanel::applyInputHistoryText(const QString& text) {
    if (m_mentionPopup)
        m_mentionPopup->hide();
    m_mentionStartPos = -1;
    // 程序填充历史期间抑制 onInputChanged 的补全弹窗与索引复位
    m_applyingHistory = true;
    m_inputEdit->setPlainText(text);
    QTextCursor c = m_inputEdit->textCursor();
    c.movePosition(QTextCursor::End);
    m_inputEdit->setTextCursor(c);
    m_applyingHistory = false;
}

bool AgentChatPanel::isCursorOnFirstVisualLine() const {
    if (!m_inputEdit)
        return true;
    const QTextCursor cursor = m_inputEdit->textCursor();
    const QTextBlock block = cursor.block();
    if (block.blockNumber() > 0)
        return false;
    if (const QTextLayout* layout = block.layout()) {
        const QTextLine line = layout->lineForTextPosition(cursor.positionInBlock());
        if (line.isValid())
            return line.lineNumber() == 0;
    }
    return true;
}

bool AgentChatPanel::isCursorOnLastVisualLine() const {
    if (!m_inputEdit)
        return true;
    const QTextCursor cursor = m_inputEdit->textCursor();
    const QTextBlock block = cursor.block();
    if (block.next().isValid())
        return false;
    if (const QTextLayout* layout = block.layout()) {
        const QTextLine line = layout->lineForTextPosition(cursor.positionInBlock());
        if (line.isValid())
            return line.lineNumber() == layout->lineCount() - 1;
    }
    return true;
}

void AgentChatPanel::setPlanSteps(const QJsonArray& steps) {
    m_planSteps = steps;
    if (!m_planCard || !m_planStepsLayout || !m_planHeaderLabel)
        return;
    while (QLayoutItem* item = m_planStepsLayout->takeAt(0)) {
        if (item->widget()) {
            item->widget()->hide();
            item->widget()->deleteLater();
        }
        delete item;
    }
    if (steps.isEmpty()) {
        m_planCard->hide();
        return;
    }
    int doneCount = 0;
    const ChatTheme theme = m_isDark ? ChatTheme::dark() : ChatTheme::light();
    for (const QJsonValue& val : steps) {
        const QJsonObject step = val.toObject();
        const QString title = step.value(QStringLiteral("title")).toString();
        const QString status = step.value(QStringLiteral("status")).toString();
        QString marker = QStringLiteral("○");
        QColor color = theme.timestampColor;
        if (status == QLatin1String("done")) {
            marker = QStringLiteral("✓");
            color = QColor(QStringLiteral("#16A34A"));
            ++doneCount;
        } else if (status == QLatin1String("in_progress")) {
            marker = QStringLiteral("▶");
            color = theme.userName;
        } else if (status == QLatin1String("failed")) {
            marker = QStringLiteral("×");
            color = theme.errorColor;
        } else if (status == QLatin1String("skipped")) {
            marker = QStringLiteral("–");
        }
        auto* rowLabel = new QLabel(QStringLiteral("%1 %2").arg(marker, title), m_planCard);
        rowLabel->setWordWrap(true);
        rowLabel->setStyleSheet(QStringLiteral("color:%1; font-size:11px;").arg(color.name()));
        m_planStepsLayout->addWidget(rowLabel);
    }
    m_planHeaderLabel->setText(tr("任务计划 (%1/%2)").arg(doneCount).arg(steps.size()));
    m_planHeaderLabel->setStyleSheet(
        QStringLiteral("color:%1; font-size:11px; font-weight:600;").arg(theme.statusColor.name()));
    m_planCard->setStyleSheet(QStringLiteral("QWidget#AgentPlanCard { background:%1; border-bottom:1px solid %2; }")
                                  .arg(theme.inlineCodeBg.name(), theme.inputBorder.name()));
    m_planCard->show();
}

void AgentChatPanel::setUsageStats(int promptTokens, int completionTokens, int cachedTokens, qint64 sessionPromptTokens,
                                   qint64 sessionCachedTokens) {
    Q_UNUSED(promptTokens);
    Q_UNUSED(completionTokens);
    Q_UNUSED(cachedTokens);
    m_sessionPromptTokens = sessionPromptTokens;
    m_sessionCachedTokens = sessionCachedTokens;
    if (!m_usageLabel)
        return;
    if (sessionPromptTokens <= 0) {
        m_usageLabel->hide();
        return;
    }
    // Qt6 的 qBound 为模板实现：int/qint64 混合实参触发歧义编译错误（Qt5 下可过关）——
    // 三参统一 qint64 字面量，Qt5/Qt6 双版本兼容。
    const int cachePct = static_cast<int>(qBound<qint64>(0LL, sessionCachedTokens * 100 / sessionPromptTokens, 100LL));
    m_usageLabel->setText(tr("Token %1 · 缓存 %2%").arg(sessionPromptTokens).arg(cachePct));
    m_usageLabel->show();
}

void AgentChatPanel::restoreMessages(const QList<AgentMessage>& history) {
    if (!m_messagesLayout || !m_messagesContainer || !m_emptyLabel)
        return;
    m_streamBubble = nullptr;
    m_lastAgentBubble = nullptr;
    m_streamActive = false;
    clearToolPreview();
    for (int i = m_messagesLayout->count() - 1; i >= 0; --i) {
        QLayoutItem* item = m_messagesLayout->itemAt(i);
        if (!item || !item->widget())
            continue;
        QWidget* w = item->widget();
        if (w == m_emptyLabel)
            continue;
        m_messagesLayout->takeAt(i);
        w->hide();
        w->deleteLater();
        delete item;
    }
    m_messageCount = 0;
    for (const AgentMessage& msg : history) {
        if (msg.internalAutoInjected)
            continue;
        if (msg.role == QLatin1String("user") && !msg.content.trimmed().isEmpty()) {
            addMessage(AgentMessageBubble::Sender::User, msg.content);
            // 会话恢复只并入内存历史（persist=false）：恢复路径零磁盘写入
            appendInputHistoryEntry(msg.content, false);
        } else if (msg.role == QLatin1String("assistant") && !msg.content.trimmed().isEmpty()) {
            addMessage(AgentMessageBubble::Sender::Agent, msg.content);
            if (!msg.reasoningContent.trimmed().isEmpty())
                setLastAgentReasoning(msg.reasoningContent);
        }
    }
    m_emptyLabel->setVisible(m_messageCount == 0);
    updateStatusStrip();
    m_historyIndex = -1;
}

} // namespace DeepLux

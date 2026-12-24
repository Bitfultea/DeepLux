#ifndef DEEPLUX_AGENT_CHAT_PANEL_H
#define DEEPLUX_AGENT_CHAT_PANEL_H

#include <QJsonArray>
#include <QList>
#include <QPixmap>
#include <QPointer>
#include <QStringList>
#include <QWidget>
#include <functional>

class QPlainTextEdit;
class QScrollArea;
class QVBoxLayout;
class QLabel;
class QListWidget;
class QTimer;
class QToolButton;

#include "AgentMessageBubble.h"
#include "AgentToolPreviewCard.h"

namespace DeepLux {

struct AgentMessage;

/**
 * @brief Agent 对话面板
 *
 * 单列阅读布局、Markdown 渲染和带图片附件的自适应输入。
 */
class AgentChatPanel : public QWidget {
    Q_OBJECT

public:
    explicit AgentChatPanel(QWidget* parent = nullptr);
    ~AgentChatPanel() override;

    void addMessage(AgentMessageBubble::Sender sender, const QString& text, const QList<QPixmap>& images = {});
    void appendToLastMessage(const QString& text);

    // 批3 复核二轮（P2-7）/四轮（P2-5）：附件数量上限与 AgentController
    // 附件限额对齐——在源头拦截最常见的"发送后被拒、草稿已清"路径
    static constexpr int kMaxImageAttachments = 4;

    void addImageAttachment(const QPixmap& pixmap);
    // 阶段1 审核整改 R2：确认卡携带载荷上下文（工程/摘要/副作用/confirmationId）
    void showToolPreview(const QList<AgentToolPreviewCard::ToolItem>& tools,
                         const AgentToolPreviewCard::ConfirmationContext& context = {});
    void clearToolPreview();
    void clearImageAttachments();
    QList<QPixmap> imageAttachments() const {
        return m_imageAttachments;
    }
    // 控制器拒绝发送（未初始化/无客户端/模型不支持图片/附件超限等）时由
    // 调用方回填草稿，用户可原样重试——onSendClicked 为乐观 UI，已先行清空输入
    void restoreDraft(const QString& text, const QList<QPixmap>& images);
    // 当前输入框草稿文本（供测试断言回填）
    QString inputDraftText() const;
    // 批3 复核六轮（P2）：附件超限提示（达到上限被拒时置位并经状态条展示，
    // 成功添加/清空附件后复位；访问器供测试断言）
    QString attachmentNotice() const {
        return m_attachmentNotice;
    }

    void setThinking(bool thinking);
    /// 工具执行中：状态条显示"执行中（可停止）"，发送/停止按钮联动
    void setExecuting(bool executing);
    /// 本轮被用户停止：状态条显示"已停止"（下一次活动自动复位）
    void setStopped();
    void setError(const QString& error);

    // Shared by the latest-message button and GUI-only Agent navigation tool.
    bool canScrollToLatest() const;
    bool scrollToLatest(int& scrollValue, int& scrollMaximum);
    // ---- 流式气泡（设计 §5.5；t13 可在此基础上继续，方法签名冻结）----
    void beginAgentStream(); // 创建空 Agent 气泡，标记 streaming
    bool isStreamActive() const {
        return m_streamActive;
    }
    void appendStreamContent(const QString& text);             // 每 50ms 一批追加正文
    void appendStreamReasoning(const QString& text);           // 追加 reasoning
    void finalizeStreamedMessage(const QString& finalContent); // 终态对齐（以最终文本为准）
    void failStreamedMessage(const QString& note);             // 失败：保留已收 + 标记
    void abortStreamedMessage(const QString& note);            // 中止：保留已收 + 标记
    /// R1：给最后一条 Agent 气泡设置 reasoning（非流式/回退响应展示，折叠块）
    void setLastAgentReasoning(const QString& reasoning);

    void applyTheme(bool isDark);
    void setPlanSteps(const QJsonArray& steps);
    void setUsageStats(int promptTokens, int completionTokens, int cachedTokens, qint64 sessionPromptTokens,
                       qint64 sessionCachedTokens);
    void restoreMessages(const QList<AgentMessage>& history);

    // 输入历史（↑/↓ 翻阅）：内存 + 磁盘持久化（AgentSessionStore input_history.json）
    static constexpr int kMaxInputHistory = 100;
    QStringList inputHistory() const {
        return m_inputHistory;
    }
    void setInputHistory(const QStringList& history);
    void setInputHistoryPersistenceEnabled(bool enabled) {
        m_persistInputHistory = enabled;
    }

    struct MentionEntry {
        QString display;
        QString insertText;
        QString detail;
    };
    using MentionProvider = std::function<QList<MentionEntry>(QChar trigger)>;
    void setMentionProvider(MentionProvider provider);

signals:
    void userMessageSent(const QString& message);
    void userMessageWithImagesSent(const QString& message, const QList<QPixmap>& images);
    void cancelRequested();
    void compactRequested();
    void checkpointMenuRequested(const QPoint& globalPos);
    // 阶段1 审核整改 R2：批准/拒绝携带展示时的 confirmationId——
    // 控制器校验其与当前待确认批次一致,旧批次迟到事件被拒绝（零副作用）
    void toolPreviewConfirmed(const QString& confirmationId);
    void toolPreviewCancelled(const QString& confirmationId);
    void stopRequested();

private slots:
    void onSendClicked();
    void onInputChanged();
    void onThinkingTimeout();
    void scrollToBottom();

private:
    void setupUi();
    void updateInputHeight();
    void updateStatusStrip();
    void updateStopButton();
    void insertMessage(AgentMessageBubble* bubble);
    void rebuildAttachments();
    void updateSendButton();
    void updateMentionPopup();
    bool applySelectedMention();

    // 输入历史（↑/↓ 翻阅）
    void appendInputHistoryEntry(const QString& text, bool persist);
    void applyInputHistoryText(const QString& text);
    bool isCursorOnFirstVisualLine() const;
    bool isCursorOnLastVisualLine() const;

    bool eventFilter(QObject* obj, QEvent* event) override;

    QWidget* m_statusStrip = nullptr;
    QWidget* m_planCard = nullptr;
    QLabel* m_planHeaderLabel = nullptr;
    QVBoxLayout* m_planStepsLayout = nullptr;
    QPointer<QScrollArea> m_scrollArea;
    QPointer<QWidget> m_messagesContainer;
    QPointer<QVBoxLayout> m_messagesLayout;
    QPlainTextEdit* m_inputEdit = nullptr;
    QListWidget* m_mentionPopup = nullptr;
    MentionProvider m_mentionProvider;
    int m_mentionStartPos = -1;
    QPointer<AgentToolPreviewCard> m_previewCard;
    QList<QPixmap> m_imageAttachments;
    QString m_attachmentNotice; // 批3 复核六轮（P2）：附件超限提示（空=无提示）
    QWidget* m_attachmentBar = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_usageLabel = nullptr;
    QLabel* m_messageCountLabel = nullptr;
    QLabel* m_toolCountLabel = nullptr;
    QLabel* m_attachmentCountLabel = nullptr;
    QTimer* m_thinkingTimer = nullptr;
    QToolButton* m_sendButton = nullptr;
    QToolButton* m_stopButton = nullptr;
    QToolButton* m_attachButton = nullptr;
    QToolButton* m_compactButton = nullptr;
    QToolButton* m_checkpointButton = nullptr;
    QPointer<QToolButton> m_latestButton;
    QPointer<QLabel> m_emptyLabel;
    qint64 m_sessionPromptTokens = 0;
    qint64 m_sessionCachedTokens = 0;
    QJsonArray m_planSteps;
    bool m_followTail = true;
    bool m_composing = false;
    QString m_error;

    QStringList m_inputHistory;
    int m_historyIndex = -1;
    QString m_pendingDraft;
    bool m_applyingHistory = false;
    bool m_persistInputHistory = true;

    QPointer<AgentMessageBubble> m_lastAgentBubble;
    QPointer<AgentMessageBubble> m_streamBubble;
    bool m_streamActive = false;
    bool m_isDark = false;
    bool m_isThinkingTimeout = false;
    bool m_isThinking = false;
    bool m_isExecuting = false;
    bool m_stopped = false;
    int m_messageCount = 0;
    int m_pendingToolCount = 0;

    int m_lineHeight = 20; // 单行像素高度
    int m_inputMinLines = 1;
    int m_inputMaxLines = 6;

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
};

} // namespace DeepLux

#endif // DEEPLUX_AGENT_CHAT_PANEL_H

#include "AgentActor.h"
#include "AgentAuditLog.h"
#include "AgentBridge.h"
#include "AgentController.h"
#include "AgentObserver.h"
#include "AgentToolImage.h"
#include "AnnotationSessionExport.h"
#include "AnnotationSessionTransform.h"
#include "GuiEvent.h"
#include "ILLMClient.h"
#include "ToolSchema.h"
#include "common/Logger.h"
#include "device/CameraManager.h"
#include "engine/RunEngine.h"
#include "interface/IModule.h"
#include "manager/ConfigManager.h"
#include "manager/GlobalVarManager.h"
#include "manager/PluginManager.h"
#include "manager/ProjectManager.h"
#include "model/ImageData.h"
#include "model/Project.h"
#include "platform/PathUtils.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QPixmap>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QUndoStack>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#elif defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#endif

#include "AgentControllerInternal.h"

namespace DeepLux {

using namespace AgentControllerDetail;

void AgentController::appendToolResultsForCalls(const QJsonArray& calls, const QJsonObject& result) {
    const QString content = QString(QJsonDocument(result).toJson(QJsonDocument::Compact));
    for (const QJsonValue& v : calls) {
        const QString callId = v.toObject().value(QStringLiteral("id")).toString();
        if (callId.isEmpty())
            continue; // 无 id 无法回 tool 消息（协议垃圾）
        AgentMessage tm;
        tm.role = QStringLiteral("tool");
        tm.toolCallId = callId;
        tm.content = content;
        m_conversationHistory.append(tm);
    }
    trimHistoryIfNeeded();
}

void AgentController::attachToolImages(const QJsonArray& results) {
    // 视觉可用性：模型能力 + 会话级降级记忆（设计 §6.5/§6.6）
    const bool visionAvailable = m_llmClient && m_llmClient->supportsImageInput() && !m_visionDisabledForSession;

    QStringList imageLines; // "<path> (<W>x<H>)"，磁盘原图尺寸
    QStringList notices;    // 超限/读取失败的文字说明
    QList<AgentImageAttachment> attachments;
    QSet<QString> seenPaths;
    qint64 totalBytes = 0;

    for (const QJsonValue& value : results) {
        const QJsonObject entry = value.toObject();
        const QString toolName = entry.value(QStringLiteral("tool")).toString();
        if (!isImageProducingTool(toolName))
            continue;
        const QJsonObject result = entry.value(QStringLiteral("result")).toObject();
        const QString path = result.value(QStringLiteral("imagePath")).toString();
        if (path.isEmpty() || seenPaths.contains(path))
            continue;
        if (!QFileInfo::exists(path)) {
            qWarning() << "[AgentController] tool image path does not exist:" << path;
            continue;
        }
        const QImage image(path);
        if (image.isNull()) {
            qWarning() << "[AgentController] failed to read tool image:" << path;
            continue;
        }
        seenPaths.insert(path);
        const int width = image.width();
        const int height = image.height();
        const QString imageLine = QStringLiteral("%1 (%2x%3)").arg(path).arg(width).arg(height);

        if (!visionAvailable) {
            // 视觉关闭：全部产物以文本降级说明（不占图片数量/字节预算，路径不丢）
            imageLines.append(imageLine);
            continue;
        }
        if (attachments.size() >= kMaxToolImagesPerTurn) {
            notices.append(QStringLiteral("- %1 skipped: per-turn image limit reached").arg(path));
            continue;
        }
        QImage scaled = image;
        const int maxLongEdge = m_llmClient ? m_llmClient->preferredImageLongEdge() : kMaxToolImageLongEdge;
        if (qMax(width, height) > maxLongEdge) {
            scaled = image.scaled(maxLongEdge, maxLongEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        QByteArray data;
        QBuffer pngBuffer(&data);
        QString mimeType = QStringLiteral("image/png");
        if (pngBuffer.open(QIODevice::WriteOnly) && scaled.save(&pngBuffer, "PNG")) {
            pngBuffer.close();
        } else {
            data.clear();
        }
        if (data.isEmpty() || data.size() > kMaxToolImageBytes) {
            // 降级 PNG→JPEG(q=85)，仍超限则丢弃并写文字说明
            data.clear();
            QBuffer jpegBuffer(&data);
            mimeType = QStringLiteral("image/jpeg");
            if (jpegBuffer.open(QIODevice::WriteOnly) && scaled.save(&jpegBuffer, "JPEG", 85))
                jpegBuffer.close();
            else
                data.clear();
        }
        if (data.isEmpty() || data.size() > kMaxToolImageBytes) {
            notices.append(QStringLiteral("- %1 skipped: image too large to attach").arg(path));
            continue;
        }
        if (totalBytes + data.size() > kMaxImageAttachmentBytes) {
            notices.append(QStringLiteral("- %1 skipped: per-turn image budget exhausted").arg(path));
            continue;
        }
        totalBytes += data.size();
        attachments.append({data, mimeType, path}); // description = 磁盘路径（非视觉链路兜底）
        imageLines.append(imageLine);
    }

    if (imageLines.isEmpty() && notices.isEmpty())
        return; // 无图：不产生空 user 消息，避免破坏 tool_calls 配对

    AgentMessage message;
    message.role = QStringLiteral("user");
    message.internalAutoInjected = true; // 属于原用户任务，不产生新的任务边界
    if (visionAvailable && !attachments.isEmpty()) {
        QStringList lines;
        for (const QString& line : imageLines)
            lines.append(QStringLiteral("- %1").arg(line));
        message.content = QStringLiteral("Images produced by the tool calls above (paths kept for reference):\n") +
                          lines.join(QLatin1Char('\n'));
        if (!notices.isEmpty())
            message.content += QLatin1Char('\n') + notices.join(QLatin1Char('\n'));
        message.images = attachments;
    } else {
        // 设计 §6.5：视觉关闭/非视觉模型的唯一文本降级口径（路径必须保留）
        QStringList blocks;
        for (const QString& line : imageLines) {
            blocks.append(QStringLiteral("Tool produced an image, but the configured model does not support image "
                                         "input.\nImage path: %1. If the user needs visual inspection, ask them to "
                                         "enable image input in Agent settings or switch to a vision-capable model.")
                              .arg(line));
        }
        message.content = blocks.join(QLatin1Char('\n'));
        if (!notices.isEmpty())
            message.content += QLatin1Char('\n') + notices.join(QLatin1Char('\n'));
    }
    m_conversationHistory.append(message);
    Logger::instance().addLog(QString("[AgentImages] attached %1 image(s)%2")
                                  .arg(attachments.size())
                                  .arg(visionAvailable ? QString() : QStringLiteral(" (text fallback)")),
                              LogLevel::Info, "Agent");
}

bool AgentController::stripImagesFromLastUserMessage() {
    for (int i = m_conversationHistory.size() - 1; i >= 0; --i) {
        AgentMessage& message = m_conversationHistory[i];
        if (message.role == QStringLiteral("user") && !message.images.isEmpty()) {
            message.images.clear();
            return true;
        }
    }
    return false;
}

int AgentController::contextBudgetTokens() const {
#ifdef DEEPLUX_BUILD_TESTS
    if (m_contextBudgetOverride >= 0)
        return m_contextBudgetOverride;
#endif
    const int configured = ConfigManager::instance().isInitialized()
                               ? ConfigManager::instance().groupInt("agent", "contextBudgetTokens", 128000)
                               : 128000;
    return qBound(16000, configured, 1048576);
}

int AgentController::toolResultMaxChars() const {
#ifdef DEEPLUX_BUILD_TESTS
    if (m_toolResultMaxCharsOverride >= 0)
        return m_toolResultMaxCharsOverride;
#endif
    const int configured = ConfigManager::instance().isInitialized()
                               ? ConfigManager::instance().groupInt("agent", "toolResultMaxChars", 6000)
                               : 6000;
    return qBound(1000, configured, 64000);
}

int AgentController::flowSummaryThreshold() const {
#ifdef DEEPLUX_BUILD_TESTS
    if (m_summaryThresholdOverride >= 0)
        return m_summaryThresholdOverride;
#endif
    const int configured = ConfigManager::instance().isInitialized()
                               ? ConfigManager::instance().groupInt("agent", "flowSummaryThreshold", 24)
                               : 24;
    return qBound(1, configured, 1000);
}

int AgentController::flowSummaryPreviewCount() const {
#ifdef DEEPLUX_BUILD_TESTS
    if (m_summaryPreviewOverride >= 0)
        return m_summaryPreviewOverride;
#endif
    const int configured = ConfigManager::instance().isInitialized()
                               ? ConfigManager::instance().groupInt("agent", "flowSummaryPreviewCount", 24)
                               : 24;
    return qBound(1, configured, 200);
}

#ifdef DEEPLUX_BUILD_TESTS
void AgentController::setContextLimitsForTest(int budgetTokens, int toolResultMaxChars, int summaryThreshold,
                                              int summaryPreviewCount) {
    if (budgetTokens >= 0)
        m_contextBudgetOverride = qBound(16000, budgetTokens, 1048576);
    if (toolResultMaxChars >= 0)
        m_toolResultMaxCharsOverride = qBound(1000, toolResultMaxChars, 64000);
    if (summaryThreshold >= 0)
        m_summaryThresholdOverride = qBound(1, summaryThreshold, 1000);
    if (summaryPreviewCount >= 0)
        m_summaryPreviewOverride = qBound(1, summaryPreviewCount, 200);
}
#endif

QString AgentController::truncateToolResult(const QString& json, int maxChars) {
    maxChars = qBound(1000, maxChars, 64000);
    if (json.size() <= maxChars)
        return json;
    const int head = maxChars * 2 / 3;
    const int tail = maxChars - head;
    return json.left(head) + QStringLiteral("\n…[truncated %1 chars]…\n").arg(json.size() - maxChars) +
           json.right(tail);
}

bool AgentController::echoesReasoning() const {
    if (!ConfigManager::instance().isInitialized())
        return false;
    return ConfigManager::instance().groupString("agent", "reasoningEcho", "none").trimmed().toLower() !=
           QStringLiteral("none");
}

qint64 AgentController::estimateTokensFor(const QList<AgentMessage>& messages, const QString& systemPrompt,
                                          bool countReasoning) const {
    return estimateTokensFor(messages, systemPrompt, {}, countReasoning);
}

qint64 AgentController::estimateTokensFor(const QList<AgentMessage>& messages, const QString& systemPrompt,
                                          const QList<ToolDefinition>& tools, bool countReasoning) const {
    // 每字符 ≈0.3 token，每消息 +20；reasoning 仅在回传时计入；图片按字节估算；工具 schema 亦计入真实请求预算
    qint64 estimated = static_cast<qint64>(systemPrompt.length()) * 3 / 10;
    if (!tools.isEmpty()) {
        QJsonArray arr;
        for (const ToolDefinition& tool : tools)
            arr.append(tool.toOpenAIFunction());
        estimated += static_cast<qint64>(QJsonDocument(arr).toJson(QJsonDocument::Compact).size()) * 3 / 10;
    }
    for (const AgentMessage& message : messages) {
        estimated += static_cast<qint64>(message.content.length()) * 3 / 10 + 20;
        if (!message.toolCalls.isEmpty()) {
            // tool_calls 的参数同样回传模型，必须计入预算
            estimated +=
                static_cast<qint64>(QJsonDocument(message.toolCalls).toJson(QJsonDocument::Compact).size()) * 3 / 10;
        }
        if (countReasoning && !message.reasoningContent.isEmpty())
            estimated += static_cast<qint64>(message.reasoningContent.length()) * 3 / 10;
        for (const AgentImageAttachment& image : message.images)
            estimated += m_llmClient ? m_llmClient->estimateImageTokens(image) : (image.data.size() + 2) / 3;
    }
    return estimated;
}

qint64 AgentController::estimateHistoryTokens() {
    // 与 sendPreparedContext() 使用同一预算口径（包含静态+动态上下文与激活工具 schema）
    const bool countTools = m_llmClient && m_llmClient->supportsToolCalling();
    const QList<ToolDefinition> tools = countTools ? activeToolsForRequest() : QList<ToolDefinition>{};
    return estimateTokensFor(m_conversationHistory, buildContext(), tools, echoesReasoning());
}

void AgentController::repairOrphanToolGroups() {
    QList<AgentMessage> repaired;
    repaired.reserve(m_conversationHistory.size());
    for (int i = 0; i < m_conversationHistory.size(); ++i) {
        const AgentMessage& message = m_conversationHistory.at(i);
        if (message.role == QStringLiteral("tool")) {
            // I1：tool 必须属于前一条 assistant(tool_calls) 的某个 id
            int assistantIndex = repaired.size() - 1;
            while (assistantIndex >= 0 && repaired.at(assistantIndex).role == QLatin1String("tool"))
                --assistantIndex;
            if (assistantIndex < 0 || repaired.at(assistantIndex).role != QLatin1String("assistant") ||
                repaired.at(assistantIndex).toolCalls.isEmpty()) {
                qWarning() << "[AgentController] dropping orphan tool message" << message.toolCallId;
                continue;
            }
            QSet<QString> ids;
            for (const QJsonValue& call : repaired.at(assistantIndex).toolCalls)
                ids.insert(call.toObject().value(QStringLiteral("id")).toString());
            bool duplicate = false;
            for (int j = assistantIndex + 1; j < repaired.size(); ++j)
                duplicate = duplicate || repaired.at(j).toolCallId == message.toolCallId;
            if (!ids.contains(message.toolCallId) || duplicate) {
                qWarning() << "[AgentController] dropping unmatched tool message" << message.toolCallId;
                continue;
            }
            repaired.append(message);
            continue;
        }
        if (message.role == QStringLiteral("assistant") && !message.toolCalls.isEmpty()) {
            // 末尾的 assistant(tool_calls) 是"待执行"的合法状态（onLLMResponse 在工具
            // 执行前会 trim）：保留，等工具结果写入后下一次裁剪再校验完整性。
            if (i + 1 >= m_conversationHistory.size()) {
                repaired.append(message);
                continue;
            }
            // I2：assistant(tool_calls) 的每个 id 都必须有紧邻的 tool 响应，否则整组移除
            QSet<QString> ids;
            for (const QJsonValue& call : message.toolCalls) {
                const QString id = call.toObject().value(QStringLiteral("id")).toString();
                if (!id.isEmpty())
                    ids.insert(id);
            }
            QSet<QString> found;
            int j = i + 1;
            for (; j < m_conversationHistory.size() && m_conversationHistory.at(j).role == QStringLiteral("tool");
                 ++j) {
                found.insert(m_conversationHistory.at(j).toolCallId);
            }
            if (!ids.isEmpty() && !(ids - found).isEmpty()) {
                qWarning() << "[AgentController] dropping incomplete tool group at index" << i;
                i = j - 1; // 跳过该 assistant 及其全部 tool 响应
                continue;
            }
            repaired.append(message);
            continue;
        }
        repaired.append(message);
    }
    m_conversationHistory = repaired;
}

QSet<int> AgentController::protectedHistoryIndices() const {
    QSet<int> protectedIndices;
    int lastRealUser = -1;
    for (int i = 0; i < m_conversationHistory.size(); ++i) {
        const AgentMessage& message = m_conversationHistory.at(i);
        if (message.role == QStringLiteral("user") && !message.internalAutoInjected)
            lastRealUser = i;
    }
    if (lastRealUser >= 0)
        protectedIndices.insert(lastRealUser);

    // 从尾部向前：保护在途组（缺结果）与最近一个完整工具组；后者连同其后的自动回灌消息
    bool completeGroupProtected = false;
    for (int i = m_conversationHistory.size() - 1; i >= 0; --i) {
        const AgentMessage& message = m_conversationHistory.at(i);
        if (message.role != QStringLiteral("assistant") || message.toolCalls.isEmpty())
            continue;
        QSet<QString> ids;
        for (const QJsonValue& call : message.toolCalls) {
            const QString id = call.toObject().value(QStringLiteral("id")).toString();
            if (!id.isEmpty())
                ids.insert(id);
        }
        QSet<QString> found;
        int end = i + 1;
        while (end < m_conversationHistory.size() && m_conversationHistory.at(end).role == QStringLiteral("tool")) {
            found.insert(m_conversationHistory.at(end).toolCallId);
            ++end;
        }
        if (!(ids - found).isEmpty()) {
            // 在途/不完整组：不得当作历史损坏删除
            for (int k = i; k < end; ++k)
                protectedIndices.insert(k);
            continue;
        }
        if (completeGroupProtected)
            continue;
        for (int k = i; k < end; ++k)
            protectedIndices.insert(k);
        while (end < m_conversationHistory.size() && m_conversationHistory.at(end).role == QStringLiteral("user") &&
               m_conversationHistory.at(end).internalAutoInjected) {
            protectedIndices.insert(end);
            ++end;
        }
        completeGroupProtected = true;
    }
    return protectedIndices;
}

bool AgentController::dropOldestUserTurn() {
    int firstRealUser = -1;
    int secondRealUser = -1;
    for (int i = 0; i < m_conversationHistory.size(); ++i) {
        const AgentMessage& message = m_conversationHistory.at(i);
        if (message.role != QStringLiteral("user") || message.internalAutoInjected)
            continue;
        if (firstRealUser < 0) {
            firstRealUser = i;
        } else {
            secondRealUser = i;
            break;
        }
    }
    if (secondRealUser < 0)
        return false;

    const QSet<int> protectedIndices = protectedHistoryIndices();
    for (int i = 0; i < secondRealUser; ++i) {
        if (protectedIndices.contains(i))
            return false;
    }
    m_conversationHistory = m_conversationHistory.mid(secondRealUser);
    while (!m_conversationHistory.isEmpty() && (m_conversationHistory.constFirst().role != QStringLiteral("user") ||
                                                m_conversationHistory.constFirst().internalAutoInjected))
        m_conversationHistory.removeFirst();
    return true;
}

bool AgentController::dropOldestToolGroup() {
    // 从 index=1 起，只删保护集合之外的完整工具组（含其后的自动回灌消息）
    const QSet<int> protectedIndices = protectedHistoryIndices();
    for (int i = 1; i < m_conversationHistory.size(); ++i) {
        const AgentMessage& message = m_conversationHistory.at(i);
        if (message.role != QStringLiteral("assistant") || message.toolCalls.isEmpty())
            continue;
        int end = i + 1;
        QSet<QString> ids;
        for (const QJsonValue& call : message.toolCalls) {
            const QString id = call.toObject().value(QStringLiteral("id")).toString();
            if (!id.isEmpty())
                ids.insert(id);
        }
        while (end < m_conversationHistory.size() && m_conversationHistory.at(end).role == QStringLiteral("tool")) {
            if (!ids.contains(m_conversationHistory.at(end).toolCallId))
                qWarning() << "[AgentController] tool group contains unmatched tool while dropping group";
            ++end;
        }
        while (end < m_conversationHistory.size() && m_conversationHistory.at(end).role == QStringLiteral("user") &&
               m_conversationHistory.at(end).internalAutoInjected)
            ++end;

        bool overlapsProtected = false;
        for (int k = i; k < end; ++k) {
            if (protectedIndices.contains(k)) {
                overlapsProtected = true;
                break;
            }
        }
        if (overlapsProtected)
            continue;

        for (int k = end - 1; k >= i; --k)
            m_conversationHistory.removeAt(k);
        return true;
    }
    return false;
}

void AgentController::trimHistoryIfNeeded() {
    constexpr int kMaxHistoryMessages = 64; // 既有硬上限（设计 §7.6）
    if (m_conversationHistory.isEmpty())
        return;

    repairOrphanToolGroups();

    // I5：首条必须为真实 user（system 由 systemPrompt 单独承载；自动回灌不构成边界）
    while (!m_conversationHistory.isEmpty() && (m_conversationHistory.constFirst().role != QStringLiteral("user") ||
                                                m_conversationHistory.constFirst().internalAutoInjected))
        m_conversationHistory.removeFirst();

    const int budget = contextBudgetTokens();
    int guard = 0;
    while ((estimateHistoryTokens() > budget || m_conversationHistory.size() > kMaxHistoryMessages) &&
           guard++ < 100000) {
        if (dropOldestUserTurn())
            continue;
        if (dropOldestToolGroup())
            continue;
        break; // 只剩保护集合：由发送前校验失败关闭（context_budget_exceeded）
    }

    while (!m_conversationHistory.isEmpty() && (m_conversationHistory.constFirst().role != QStringLiteral("user") ||
                                                m_conversationHistory.constFirst().internalAutoInjected))
        m_conversationHistory.removeFirst();
}

bool AgentController::historyPairsValid(QString* error) const {
    QSet<QString> pending;
    bool inGroup = false;
    for (int i = 0; i < m_conversationHistory.size(); ++i) {
        const AgentMessage& message = m_conversationHistory.at(i);
        if (message.role == QStringLiteral("assistant") && !message.toolCalls.isEmpty()) {
            if (inGroup) {
                if (error)
                    *error = QStringLiteral("tool group at message %1 is missing results").arg(i - 1);
                return false;
            }
            pending.clear();
            for (const QJsonValue& call : message.toolCalls) {
                const QString id = call.toObject().value(QStringLiteral("id")).toString();
                if (id.isEmpty()) {
                    if (error)
                        *error = QStringLiteral("assistant tool_call without id at message %1").arg(i);
                    return false;
                }
                pending.insert(id);
            }
            if (pending.isEmpty()) {
                if (error)
                    *error = QStringLiteral("empty tool_calls at message %1").arg(i);
                return false;
            }
            inGroup = true;
            continue;
        }
        if (message.role == QStringLiteral("tool")) {
            if (!inGroup || !pending.contains(message.toolCallId)) {
                if (error)
                    *error = QStringLiteral("unexpected tool result '%1' at message %2").arg(message.toolCallId).arg(i);
                return false;
            }
            pending.remove(message.toolCallId);
            if (pending.isEmpty())
                inGroup = false;
            continue;
        }
        if (inGroup) {
            if (error)
                *error = QStringLiteral("tool group interrupted at message %1").arg(i);
            return false;
        }
    }
    if (inGroup) {
        if (error)
            *error = QStringLiteral("in-flight tool group is missing results");
        return false;
    }
    return true;
}

void AgentController::failContextSend(const QString& code, const QString& detail) {
    const QString message = QStringLiteral("Context send refused (%1); no request was sent: %2").arg(code, detail);
    Logger::instance().addLog(QStringLiteral("[Context] %1").arg(message), LogLevel::Warning, "Agent");
    AgentActionLogEntry entry;
    entry.timestamp = QDateTime::currentDateTime();
    entry.actor = QStringLiteral("Agent");
    entry.action = code;
    entry.result = QStringLiteral("error");
    entry.undoable = false;
    emit actionLogEntryAdded(entry);
    transitionTo(AgentState::Idle);
    emit llmErrorOccurred(message);
}

bool AgentController::isCompactionEnabled() const {
    if (!ConfigManager::instance().isInitialized())
        return true;
    return ConfigManager::instance().groupBool("agent", "contextCompactionEnabled", true);
}

int AgentController::compactConversationNow(qint64* savedTokens) {
    repairOrphanToolGroups();
    if (m_conversationHistory.size() <= 4)
        return 0;

    const QSet<int> protectedIndices = protectedHistoryIndices();
    int firstProtected = m_conversationHistory.size();
    for (int idx : protectedIndices)
        firstProtected = qMin(firstProtected, idx);
    if (firstProtected <= 1)
        return 0;

    const qint64 beforeTokens = estimateHistoryTokens();

    QHash<QString, QString> toolNameByCallId;
    for (int i = 0; i < firstProtected; ++i) {
        const AgentMessage& msg = m_conversationHistory.at(i);
        if (msg.role == QLatin1String("assistant")) {
            for (const QJsonValue& v : msg.toolCalls) {
                const QJsonObject call = v.toObject();
                const QString id = call.value(QStringLiteral("id")).toString();
                QString name = call.value(QStringLiteral("name")).toString();
                if (name.isEmpty())
                    name = call.value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString();
                if (!id.isEmpty() && !name.isEmpty())
                    toolNameByCallId.insert(id, name);
            }
        }
    }

    QStringList userGoals;
    QStringList toolOutcomes;
    QStringList assistantNotes;
    QString priorDigest;

    for (int i = 0; i < firstProtected; ++i) {
        const AgentMessage& msg = m_conversationHistory.at(i);
        if (msg.role == QLatin1String("user")) {
            if (msg.internalAutoInjected)
                continue;
            if (msg.content.startsWith(QLatin1String("[Context Compaction Summary]"))) {
                priorDigest = msg.content.mid(QStringLiteral("[Context Compaction Summary]").size()).trimmed();
                continue;
            }
            const QString snippet = msg.content.simplified().left(180);
            if (!snippet.isEmpty())
                userGoals.append(QStringLiteral("- ") + snippet);
        } else if (msg.role == QLatin1String("tool")) {
            const QString toolName = toolNameByCallId.value(msg.toolCallId, QStringLiteral("tool"));
            const QJsonDocument doc = QJsonDocument::fromJson(msg.content.toUtf8());
            if (doc.isObject()) {
                const QJsonObject obj = doc.object();
                if (obj.contains(QStringLiteral("error")) || obj.value(QStringLiteral("success")) == false) {
                    const QString err = obj.value(QStringLiteral("error")).toString().simplified().left(120);
                    const QString code = obj.value(QStringLiteral("errorCode")).toString();
                    toolOutcomes.append(QStringLiteral("- %1 FAILED (%2): %3")
                                            .arg(toolName, code.isEmpty() ? obj.value("code").toString() : code, err));
                } else {
                    const QString status = obj.value(QStringLiteral("status")).toString(QStringLiteral("ok"));
                    const QString id = obj.value(QStringLiteral("instanceId")).toString();
                    toolOutcomes.append(id.isEmpty() ? QStringLiteral("- %1: %2").arg(toolName, status)
                                                     : QStringLiteral("- %1 (%2): %3").arg(toolName, id, status));
                }
            } else {
                toolOutcomes.append(QStringLiteral("- %1: %2").arg(toolName, msg.content.simplified().left(100)));
            }
        } else if (msg.role == QLatin1String("assistant") && !msg.content.trimmed().isEmpty()) {
            assistantNotes.append(QStringLiteral("- ") + msg.content.simplified().left(160));
        }
    }

    QStringList digestSections;
    digestSections.append(QStringLiteral("[Context Compaction Summary]"));
    if (!priorDigest.isEmpty())
        digestSections.append(priorDigest.left(1200));
    if (!userGoals.isEmpty()) {
        while (userGoals.size() > 6)
            userGoals.removeFirst();
        digestSections.append(QStringLiteral("Earlier user requests:\n") + userGoals.join(QLatin1Char('\n')));
    }
    if (!toolOutcomes.isEmpty()) {
        while (toolOutcomes.size() > 14)
            toolOutcomes.removeFirst();
        digestSections.append(QStringLiteral("Key tool outcomes:\n") + toolOutcomes.join(QLatin1Char('\n')));
    }
    if (!assistantNotes.isEmpty()) {
        while (assistantNotes.size() > 6)
            assistantNotes.removeFirst();
        digestSections.append(QStringLiteral("Prior conclusions:\n") + assistantNotes.join(QLatin1Char('\n')));
    }

    AgentMessage summaryMsg;
    summaryMsg.role = QStringLiteral("user");
    summaryMsg.content = digestSections.join(QStringLiteral("\n\n"));
    if (summaryMsg.content.size() > 4000)
        summaryMsg.content = summaryMsg.content.left(3980) + QStringLiteral("\n…[compacted]");

    for (int i = firstProtected - 1; i >= 0; --i)
        m_conversationHistory.removeAt(i);
    m_conversationHistory.prepend(summaryMsg);
    repairOrphanToolGroups();

    const qint64 afterTokens = estimateHistoryTokens();
    if (savedTokens)
        *savedTokens = qMax<qint64>(0, beforeTokens - afterTokens);
    emit contextCompacted(firstProtected, afterTokens);
    return firstProtected;
}

// ---------------- Phase 3：LLM 摘要压缩（agent/compactionMode = digest|llm） ----------------
//
// 设计约束：
// - llm 模式的压缩请求走独立身份（m_compactionRequestId），不占 m_activeLLMRequestId、
//   不写入 m_conversationHistory、不触碰客户端配置（无对话轮串扰）；
// - 异步发送不阻塞 GUI；成功回调替换早期历史（保留 [Context Compaction Summary] 前缀）；
// - 超时/取消/网络错误/空输出 → 静默回退本地 digest（compactConversationNow 重扫当前历史，
//   消息永不丢失；替换/回退后都跑 repairOrphanToolGroups 保持工具配对完整）；
// - 工程关闭/检查点回滚/会话清空发生在压缩期间 → m_waitGeneration 失配 → 丢弃迟到回调。

bool AgentController::isCompactionLlmMode() const {
    if (!m_llmClient)
        return false;
    if (!m_compactionModeOverride.isEmpty())
        return m_compactionModeOverride.compare(QLatin1String("llm"), Qt::CaseInsensitive) == 0;
    if (!ConfigManager::instance().isInitialized())
        return false;
    const QString mode = ConfigManager::instance().groupString("agent", "compactionMode", QStringLiteral("digest"));
    return mode.compare(QLatin1String("llm"), Qt::CaseInsensitive) == 0;
}

bool AgentController::isCompactionInFlight() const {
    return !m_compactionRequestId.isEmpty();
}

void AgentController::discardLlmCompactionState() {
    m_compactionRequestId.clear();
    m_compactionSnapshot.clear();
    m_compactionFirstProtected = 0;
}

bool AgentController::startLlmCompaction() {
    // 单槽客户端守卫：对话请求在途时拒发（否则压缩请求会 abort 对话请求——本末倒置）。
    // 手动按钮路径拒发后回退本地 digest；自动路径只在轮次收尾（客户端空闲）触发。
    if (!isCompactionLlmMode() || !m_compactionRequestId.isEmpty() || !m_activeLLMRequestId.isEmpty())
        return false;
    repairOrphanToolGroups();
    if (m_conversationHistory.size() <= 4)
        return false;
    const QSet<int> protectedIndices = protectedHistoryIndices();
    int firstProtected = m_conversationHistory.size();
    for (int idx : protectedIndices)
        firstProtected = qMin(firstProtected, idx);
    if (firstProtected <= 1)
        return false;

    m_compactionSnapshot = m_conversationHistory.mid(0, firstProtected);
    m_compactionFirstProtected = firstProtected;
    m_compactionWaitGeneration = m_waitGeneration;

    // 摘要请求载荷：system 指令（必须保留的语义要点）+ 早期历史渲染文本
    AgentConversation ctx;
    ctx.requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    ctx.systemPrompt = QStringLiteral(
        "You are the context-compaction assistant of the DeepLux Agent. Summarize the conversation excerpt "
        "below into dense plain text (no markdown headers, no tool calls). You MUST preserve: the project "
        "path/name if mentioned; module node ids and their key parameter changes; unresolved errors (failed "
        "tool calls, failed runs); the user's constraints and pending goals. Be factual and concise; never "
        "invent information. Output only the summary text.");
    QStringList lines;
    for (const AgentMessage& msg : m_compactionSnapshot) {
        QString line;
        if (msg.role == QLatin1String("user")) {
            line = QStringLiteral("user: ") + msg.content.simplified();
        } else if (msg.role == QLatin1String("assistant")) {
            line = QStringLiteral("assistant: ") + msg.content.simplified();
        } else if (msg.role == QLatin1String("tool")) {
            line = QStringLiteral("tool result: %1").arg(msg.content.simplified().left(400));
        } else {
            continue;
        }
        if (line.size() > 600)
            line = line.left(597) + QStringLiteral("...");
        lines.append(line);
    }
    QString excerpt = lines.join(QLatin1Char('\n'));
    if (excerpt.size() > 16000)
        excerpt = QStringLiteral("…[earlier excerpt truncated]…\n") + excerpt.right(15600);
    AgentMessage excerptMsg;
    excerptMsg.role = QStringLiteral("user");
    excerptMsg.content = QStringLiteral("Conversation excerpt to summarize:\n") + excerpt;
    ctx.messages.append(excerptMsg);

    m_compactionRequestId = ctx.requestId;
    m_llmClient->sendRequest(ctx, {});
    return true;
}

void AgentController::handleLlmCompactionResponse(const AgentResponse& resp) {
    const int waitGeneration = m_compactionWaitGeneration;
    const int firstProtected = m_compactionFirstProtected;
    const QList<AgentMessage> snapshot = m_compactionSnapshot;
    // 代际校验先行：压缩期间发生工程关闭/检查点回滚/会话清空 → 丢弃迟到回调
    if (m_waitGeneration != waitGeneration) {
        qInfo() << "[AgentController] Dropping late LLM compaction callback (wait generation changed)";
        discardLlmCompactionState();
        return;
    }
    discardLlmCompactionState(); // 身份已消费——后续错误信号幂等空转

    if (resp.promptTokens > 0 || resp.completionTokens > 0 || resp.cachedTokens > 0) {
        m_sessionPromptTokens += resp.promptTokens;
        m_sessionCompletionTokens += resp.completionTokens;
        m_sessionCachedTokens += resp.cachedTokens;
        emit usageStatsUpdated(resp.promptTokens, resp.completionTokens, resp.cachedTokens, m_sessionPromptTokens,
                               m_sessionCachedTokens);
    }

    const bool usable = resp.success && !resp.content.trimmed().isEmpty();
    // 前缀校验：在途期间早期历史被修剪/改写 → 快照失效 → 本地 digest 兜底（消息不丢）
    bool prefixIntact = usable && m_conversationHistory.size() >= firstProtected;
    if (prefixIntact) {
        for (int i = 0; i < firstProtected; ++i) {
            const AgentMessage& current = m_conversationHistory.at(i);
            const AgentMessage& expected = snapshot.at(i);
            if (current.role != expected.role || current.content != expected.content ||
                current.toolCallId != expected.toolCallId || current.toolCalls != expected.toolCalls ||
                current.internalAutoInjected != expected.internalAutoInjected) {
                prefixIntact = false;
                break;
            }
        }
    }
    if (!prefixIntact) {
        // 错误/空输出/前缀失配 → 静默回退本地 digest（重扫当前历史）
        compactConversationNow();
        return;
    }

    AgentMessage summaryMsg;
    summaryMsg.role = QStringLiteral("user");
    summaryMsg.content = QStringLiteral("[Context Compaction Summary]\n") + resp.content.trimmed().left(3900);
    for (int i = firstProtected - 1; i >= 0; --i)
        m_conversationHistory.removeAt(i);
    m_conversationHistory.prepend(summaryMsg);
    repairOrphanToolGroups();

    if (Project* proj = ProjectManager::instance().currentProject(); proj && !proj->filePath().trimmed().isEmpty()) {
        saveSessionForCurrentProject();
    }

    const qint64 afterTokens = estimateHistoryTokens();
    emit contextCompacted(firstProtected, afterTokens);
}

void AgentController::handleLlmCompactionFailure() {
    if (m_compactionRequestId.isEmpty())
        return; // 幂等：响应回调或首个错误信号已处理
    discardLlmCompactionState();
    compactConversationNow(); // 本地 digest 兜底：重扫当前历史，消息永不丢失
}

void AgentController::maybeStartBackgroundCompaction() {
    // 轮次收尾（客户端空闲）时的 llm 模式异步压缩触发点：溢出判定与 sendPreparedContext 同源。
    if (!isCompactionEnabled() || !isCompactionLlmMode() || isCompactionInFlight())
        return;
    if (!m_activeLLMRequestId.isEmpty())
        return;
    const qint64 softBudget = contextBudgetTokens() * 3 / 4;
    if (m_conversationHistory.size() <= 42 && estimateHistoryTokens() <= softBudget)
        return;
    startLlmCompaction();
}

bool AgentController::sendPreparedContext() {
    if (isCompactionEnabled()) {
        const qint64 softBudget = contextBudgetTokens() * 3 / 4;
        if (m_conversationHistory.size() > 42 || estimateHistoryTokens() > softBudget) {
            // Phase 3：llm 模式不在此同步压缩——本函数尾部 sendLLMRequest 会经单槽客户端
            // abort 刚发起的压缩请求（静默、无失败回调 → 在途状态卡死）。异步压缩由轮次
            // 收尾空闲点的 maybeStartBackgroundCompaction() 触发；此处放行（预算检查硬 guard）。
            if (!isCompactionLlmMode())
                compactConversationNow();
        }
    }
    trimHistoryIfNeeded();

    QString pairError;
    if (!historyPairsValid(&pairError)) {
        failContextSend(QStringLiteral("context_invalid_history"), pairError);
        return false;
    }

    AgentConversation ctx;
    ctx.messages = m_conversationHistory;
    // 动静分离以保 Provider 前缀缓存命中：静态指令放 systemPrompt，动态状态放 ephemeralContext（尾部注入）
    ctx.systemPrompt = staticSystemPrompt();
    const int remainingForDynamic = qMax(0, 16384 - ctx.systemPrompt.size());
    ctx.ephemeralContext = dynamicStateContext(remainingForDynamic).trimmed();
    ctx.promptCacheKey = m_conversationSessionId;

    const QList<ToolDefinition> tools = activeToolsForRequest();
    const QString fullContext = ctx.systemPrompt + QLatin1Char('\n') + ctx.ephemeralContext;
    const QString budgetPrompt = m_systemPrompt.size() > fullContext.size() ? m_systemPrompt : fullContext;
    const bool countToolsInBudget = m_llmClient && m_llmClient->supportsToolCalling();
    const qint64 estimated = estimateTokensFor(ctx.messages, budgetPrompt,
                                               countToolsInBudget ? tools : QList<ToolDefinition>{}, echoesReasoning());
    constexpr int kMaxHistoryMessages = 64;
    if (estimated > contextBudgetTokens() || ctx.messages.size() > kMaxHistoryMessages) {
        failContextSend(QStringLiteral("context_budget_exceeded"),
                        QStringLiteral("estimated %1 tokens / %2 messages, budget %3 tokens")
                            .arg(estimated)
                            .arg(ctx.messages.size())
                            .arg(contextBudgetTokens()));
        return false;
    }

    if (!m_llmClient) {
        transitionTo(AgentState::Idle);
        emit llmErrorOccurred(QStringLiteral("LLM client not configured"));
        return false;
    }
    sendLLMRequest(ctx);
    return true;
}

} // namespace DeepLux

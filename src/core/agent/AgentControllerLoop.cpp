#include "AgentActor.h"
#include "AgentAuditLog.h"
#include "AgentBridge.h"
#include "AgentController.h"
#include "AgentMemoryStore.h"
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

void AgentController::onLLMResponse(const AgentResponse& resp) {
    // Phase 3：压缩请求回调优先于对话关联判定（独立身份；不得被对话关联/状态检查拒绝）
    if (!m_compactionRequestId.isEmpty() && resp.requestId == m_compactionRequestId) {
        handleLlmCompactionResponse(resp);
        return;
    }
    const bool correlationRequired = m_llmClient && m_llmClient->supportsRequestCorrelation();
    if ((correlationRequired && resp.requestId.isEmpty()) ||
        (!resp.requestId.isEmpty() && resp.requestId != m_activeLLMRequestId)) {
        qWarning() << "[AgentController] Ignoring stale or uncorrelated LLM response" << resp.requestId;
        return;
    }
    // 阶7 Agent 评审修复（P3-12）：统一经 state() 访问器读状态（带锁），
    // 避免未来跨线程引入后直读成员造成回归
    const AgentState currentState = state();
    if (currentState != AgentState::Thinking) {
        qWarning() << "[AgentController] Unexpected onLLMResponse in state" << stateName(currentState);
        return;
    }
    m_activeLLMRequestId.clear();

    const QJsonArray toolCalls = uniqueToolCallIds(resp.toolCalls);

    m_lastResponseReasoning = resp.reasoningContent;
    if (resp.promptTokens > 0 || resp.completionTokens > 0 || resp.cachedTokens > 0) {
        m_sessionPromptTokens += resp.promptTokens;
        m_sessionCompletionTokens += resp.completionTokens;
        m_sessionCachedTokens += resp.cachedTokens;
        emit llmUsageReported(resp.promptTokens, resp.completionTokens);
        emit usageStatsUpdated(resp.promptTokens, resp.completionTokens, resp.cachedTokens, m_sessionPromptTokens,
                               m_sessionCachedTokens);
    }

    AgentMessage am;
    am.role = "assistant";
    am.content = resp.content;
    am.toolCalls = toolCalls;
    am.reasoningContent = resp.reasoningContent;
    m_conversationHistory.append(am);
    trimHistoryIfNeeded();

    // A length-truncated response may contain an incomplete tool call. Never execute
    // it; close the turn with an explicit audit record so the user can retry safely.
    if (resp.truncatedByMaxTokens) {
        AgentActionLogEntry entry;
        entry.timestamp = QDateTime::currentDateTime();
        entry.actor = QStringLiteral("Agent");
        entry.action = QStringLiteral("LLM response truncated by token limit");
        entry.result = QStringLiteral("truncated");
        emit actionLogEntryAdded(entry);
        emit agentStreamTruncated();
        if (!toolCalls.isEmpty()) {
            appendToolResultsForCalls(
                toolCalls, QJsonObject{{QStringLiteral("error"),
                                        QStringLiteral("LLM response was truncated; tool call was not executed")},
                                       {QStringLiteral("errorCode"), QStringLiteral("RESPONSE_TRUNCATED")},
                                       {QStringLiteral("retryable"), false}});
        }
        transitionTo(AgentState::Idle);
        emit llmResponseReceived(resp.content, {});
        return;
    }

    if (!toolCalls.isEmpty() && m_llmClient && !m_llmClient->supportsToolCalling()) {
        transitionTo(AgentState::Executing);
        for (const QJsonValue& value : toolCalls) {
            const QJsonObject call = value.toObject();
            const QString name = toolCallName(call);
            const QJsonObject params = toolCallParams(call);
            const QJsonObject result{
                {QStringLiteral("error"), QStringLiteral("Tool calling is disabled for the configured provider")},
                {QStringLiteral("errorCode"), QStringLiteral("TOOLS_DISABLED")},
                {QStringLiteral("retryable"), false}};

            AgentActionLogEntry entry;
            entry.timestamp = QDateTime::currentDateTime();
            entry.actor = QStringLiteral("Agent");
            entry.action = name;
            entry.params = compactAuditParams(name, params);
            entry.result = QStringLiteral("denied");
            entry.undoable = false;
            emit actionLogEntryAdded(entry);

            AgentMessage toolResult;
            toolResult.role = QStringLiteral("tool");
            toolResult.toolCallId = call.value(QStringLiteral("id")).toString();
            toolResult.content = QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
            m_conversationHistory.append(toolResult);
        }
        trimHistoryIfNeeded();
        transitionTo(AgentState::Idle);
        emit llmErrorOccurred(
            QStringLiteral("Provider returned tool calls while tool calling is disabled; no tools were executed."));
        return;
    }

    if (!toolCalls.isEmpty()) {
        // 在确认前识别非法参数；整批交给统一失败回填，不能把坏 JSON 当作 {} 执行。
        for (const QJsonValue& value : toolCalls) {
            bool valid = false;
            toolCallParams(value.toObject(), &valid);
            if (!valid) {
                transitionTo(AgentState::Executing);
                extendAgentLoop(toolCalls);
                return;
            }
        }
        // 阶段1 §2（F08）：三入口共用 evaluateToolGate——Observer 的只读工具不再被
        // 整轮丢弃，而是正常执行并继续问答；写操作在 extendAgentLoop 内逐项拒绝
        // （PERMISSION_DENIED 结果进入对话与审计，保证每个 call 恰有一个结果）。
        // Advisor/Autopilot 的确认语义不变，但确认批次绑定工程与配置版本（§4）。
        bool requiresConfirmation = false;
        int selectorFailureIndex = -1;
        QJsonObject selectorFailure;
        // Selector schema errors take precedence over semantic unavailability across the batch.
        for (int i = 0; i < toolCalls.size(); ++i) {
            const QJsonObject call = toolCalls.at(i).toObject();
            const QString name = toolCallName(call);
            const QJsonObject strictParamError = preConfirmationParameterError(name, toolCallParams(call));
            if (!strictParamError.isEmpty()) {
                selectorFailureIndex = i;
                selectorFailure = strictParamError;
                break;
            }
            if (evaluateToolGate(name, toolCallParams(call)) == ToolGate::Deny)
                continue;
            const QJsonObject preflight = m_actor->flowSelectorPreflight(name, toolCallParams(call));
            if (preflight.value(QStringLiteral("errorCode")).toString() == QLatin1String("INVALID_PARAM")) {
                selectorFailureIndex = i;
                selectorFailure = preflight;
                break;
            }
        }
        if (selectorFailureIndex < 0) {
            for (int i = 0; i < toolCalls.size(); ++i) {
                const QJsonObject call = toolCalls.at(i).toObject();
                const QString name = toolCallName(call);
                if (evaluateToolGate(name, toolCallParams(call)) == ToolGate::Deny)
                    continue;
                QJsonObject preflight;
                if (name == QLatin1String("run_flow"))
                    preflight = cameraCycleBatchPreflight(toolCalls);
                if (preflight.isEmpty())
                    preflight = cameraCyclePreflight(name, toolCallParams(call));
                if (preflight.isEmpty())
                    preflight = cameraSessionPreflight(name);
                if (preflight.isEmpty())
                    preflight = m_actor->flowSelectorPreflight(name, toolCallParams(call));
                if (preflight.isEmpty())
                    preflight = unresolvedFileTargetPreflight(name);
                if (preflight.isEmpty() && name == QLatin1String("edit_active_annotation_masks"))
                    preflight =
                        executeDataSourceViewAction(QStringLiteral("__sam_mask_edit_preflight"), toolCallParams(call));
                if (preflight.isEmpty() && name == QLatin1String("edit_active_annotation_categories"))
                    preflight = executeDataSourceViewAction(QStringLiteral("__sam_category_edit_preflight"),
                                                            toolCallParams(call));
                if (preflight.isEmpty() && name == QLatin1String("cancel_active_annotation_prompt"))
                    preflight = executeDataSourceViewAction(QStringLiteral("__sam_prompt_cancel_preflight"),
                                                            toolCallParams(call));
                if (preflight.isEmpty() && name == QLatin1String("save_active_annotation_session"))
                    preflight = executeDataSourceViewAction(QStringLiteral("__sam_session_save_preflight"),
                                                            toolCallParams(call));
                if (preflight.isEmpty() && name == QLatin1String("open_active_annotation_session"))
                    preflight = executeDataSourceViewAction(QStringLiteral("__sam_session_open_preflight"),
                                                            toolCallParams(call));
                if (!preflight.isEmpty()) {
                    selectorFailureIndex = i;
                    selectorFailure = preflight;
                    break;
                }
            }
        }
        if (selectorFailureIndex >= 0) {
            transitionTo(AgentState::Executing);
            QList<ToolOutcome> outcomes;
            const QString failedCallId = toolCalls.at(selectorFailureIndex).toObject().value("id").toString();
            for (int i = 0; i < toolCalls.size(); ++i) {
                const QJsonObject call = toolCalls.at(i).toObject();
                const QString name = toolCallName(call);
                const QString callId = call.value("id").toString();
                const QJsonObject params = toolCallParams(call);
                const bool denied = evaluateToolGate(name, params) == ToolGate::Deny;
                QJsonObject result;
                if (denied) {
                    result = deniedToolResult(name, permissionLevelName(m_permissionLevel), m_actor, params);
                } else if (i == selectorFailureIndex) {
                    result = selectorFailure;
                } else {
                    result = QJsonObject{{"error", QStringLiteral("Batch rejected before execution")},
                                         {"errorCode", QStringLiteral("SKIPPED_DUE_TO_PREVIOUS_ERROR")},
                                         {"retryable", false},
                                         {"details", QJsonObject{{"failedCallId", failedCallId}}}};
                }
                AgentMessage message;
                message.role = "tool";
                message.toolCallId = callId;
                message.content = QString(QJsonDocument(result).toJson(QJsonDocument::Compact));
                m_conversationHistory.append(message);
                AgentActionLogEntry entry;
                entry.timestamp = QDateTime::currentDateTime();
                entry.actor = QStringLiteral("Agent");
                entry.action = name;
                entry.params = compactAuditParams(name, params);
                const QString errorCode = result.value(QStringLiteral("errorCode")).toString();
                entry.result =
                    denied ? QStringLiteral("denied")
                           : (errorCode == QLatin1String("SKIPPED_DUE_TO_PREVIOUS_ERROR") ? QStringLiteral("skipped")
                                                                                          : QStringLiteral("error"));
                emit actionLogEntryAdded(entry);
                outcomes.append({callId, name, result, false, denied});
            }
            trimHistoryIfNeeded();
            transitionTo(AgentState::Idle);
            const QString failureReason =
                selectorFailure.value(QStringLiteral("errorCode")) == QLatin1String("INVALID_PARAM")
                    ? QStringLiteral("批次未执行（工具参数无效）")
                    : QStringLiteral("批次未执行（flow selector 不可用）");
            emit llmErrorOccurred(batchFailureSummary(failureReason, outcomes, false));
            return;
        }

        for (const QJsonValue& v : toolCalls) {
            if (evaluateToolGate(toolCallName(v.toObject()), toolCallParams(v.toObject())) ==
                ToolGate::RequireConfirmation) {
                requiresConfirmation = true;
                break;
            }
        }
        if (requiresConfirmation) {
            beginPendingConfirmation(toolCalls, resp.content, true);
            return;
        }
        // 允许项直接执行 + 闭环
        transitionTo(AgentState::Executing);
        extendAgentLoop(toolCalls);
        return;
    }

    // 纯文本回复 — 终态。涉及运行结果的结论必须带本轮真实工具依据；未确认状态由控制器给出。
    const QString finalContent = finalizeTextReply(resp.content);
    if (!m_conversationHistory.isEmpty() && m_conversationHistory.last().role == QLatin1String("assistant"))
        m_conversationHistory.last().content = finalContent;
    transitionTo(AgentState::Idle);
    // 会话自动持久化（重启上下文恢复的前提）：轮次收尾即绑定 .dproj 保存会话；
    // 工程未落盘（无 filePath）时静默跳过。手动「保存当前会话」菜单不受影响。
    if (ConfigManager::instance().groupBool("agent", "sessionPersistence", true)) {
        saveSessionForCurrentProject();
    }
    emit llmResponseReceived(finalContent, {});
    // Phase 3：轮次收尾（客户端已空闲）——llm 模式异步压缩的安全触发点。
    // 不能在 sendPreparedContext 内触发：其尾部 sendLLMRequest 会经单槽客户端 abort 刚发起的压缩请求。
    maybeStartBackgroundCompaction();
}

QString AgentController::finalizeTextReply(const QString& content) const {
    struct Evidence {
        QString callId;
        QString toolName;
        QString targetInstanceId;
        QJsonObject result;
    };
    const QSet<QString> relevantTools{QStringLiteral("run_flow"), QStringLiteral("wait_for_run"),
                                      QStringLiteral("get_run_results"), QStringLiteral("get_module_output")};
    int currentUserIndex = -1;
    for (int i = m_conversationHistory.size() - 1; i >= 0; --i) {
        if (m_conversationHistory.at(i).role == QLatin1String("user")) {
            currentUserIndex = i;
            break;
        }
    }
    if (currentUserIndex < 0)
        return content;

    QHash<QString, QString> toolNamesByCallId;
    QHash<QString, QString> targetInstancesByCallId;
    QStringList relevantCallIds;
    QList<Evidence> evidence;
    bool moduleOutputRequested = false;
    QString latestModuleOutputCallId;
    for (int i = currentUserIndex + 1; i < m_conversationHistory.size(); ++i) {
        const AgentMessage& message = m_conversationHistory.at(i);
        if (message.role == QLatin1String("assistant")) {
            for (const QJsonValue& callValue : message.toolCalls) {
                const QJsonObject call = callValue.toObject();
                const QString name = toolCallName(call);
                const QString callId = call.value(QStringLiteral("id")).toString();
                if (!callId.isEmpty() && relevantTools.contains(name)) {
                    toolNamesByCallId.insert(callId, name);
                    relevantCallIds.append(callId);
                    if (name == QLatin1String("get_module_output")) {
                        const QJsonObject params = toolCallParams(call);
                        targetInstancesByCallId.insert(callId, params.value(QStringLiteral("instanceId")).toString());
                    }
                    if (name == QLatin1String("get_module_output")) {
                        moduleOutputRequested = true;
                        latestModuleOutputCallId = callId;
                    }
                }
            }
        } else if (message.role == QLatin1String("tool")) {
            const QString toolName = toolNamesByCallId.value(message.toolCallId);
            if (toolName.isEmpty())
                continue;
            evidence.append({message.toolCallId, toolName, targetInstancesByCallId.value(message.toolCallId),
                             QJsonDocument::fromJson(message.content.toUtf8()).object()});
        }
    }
    if (relevantCallIds.isEmpty())
        return content;
    QSet<QString> resultCallIds;
    for (const Evidence& item : evidence)
        resultCallIds.insert(item.callId);
    for (const QString& callId : relevantCallIds) {
        if (!resultCallIds.contains(callId)) {
            evidence.append({callId,
                             toolNamesByCallId.value(callId),
                             targetInstancesByCallId.value(callId),
                             {{QStringLiteral("status"), QStringLiteral("missing")},
                              {QStringLiteral("errorCode"), QStringLiteral("MISSING_TOOL_RESULT")}}});
        }
    }

    const Evidence& latest = evidence.last();
    const QString status = latest.result.value(QStringLiteral("status")).toString();
    const QSet<QString> unresolvedStatuses{
        QStringLiteral("started"),     QStringLiteral("pending"),   QStringLiteral("running"),
        QStringLiteral("paused"),      QStringLiteral("stopping"),  QStringLiteral("failed"),
        QStringLiteral("timeout"),     QStringLiteral("uncertain"), QStringLiteral("cancelled"),
        QStringLiteral("unavailable"), QStringLiteral("truncated"), QStringLiteral("idle"),
        QStringLiteral("missing")};
    const bool unresolved = latest.result.isEmpty() || latest.result.contains(QStringLiteral("error")) ||
                            latest.result.contains(QStringLiteral("errorCode")) ||
                            latest.result.value(QStringLiteral("stale")).toBool() ||
                            unresolvedStatuses.contains(status);
    bool hasMeasuredValue = false;
    for (const Evidence& item : evidence) {
        if (item.toolName == QLatin1String("get_module_output") && item.callId == latestModuleOutputCallId &&
            item.result.value(QStringLiteral("status")) == QLatin1String("available") &&
            item.result.contains(QStringLiteral("value")) &&
            (!item.result.value(QStringLiteral("key")).toString().isEmpty() ||
             !item.result.value(QStringLiteral("port")).toString().isEmpty())) {
            hasMeasuredValue = true;
        }
    }

    QStringList evidenceLines;
    const int firstEvidence = qMax(0, evidence.size() - 4);
    for (int i = firstEvidence; i < evidence.size(); ++i) {
        const Evidence& item = evidence.at(i);
        QJsonObject selected;
        for (const QString& key :
             {QStringLiteral("status"), QStringLiteral("runId"), QStringLiteral("sessionId"),
              QStringLiteral("instanceId"), QStringLiteral("key"), QStringLiteral("port"), QStringLiteral("value"),
              QStringLiteral("type"), QStringLiteral("source"), QStringLiteral("successRuns"),
              QStringLiteral("failedRuns"), QStringLiteral("sideEffectStatus"), QStringLiteral("error"),
              QStringLiteral("errorCode"), QStringLiteral("stale")}) {
            const QJsonValue value = item.result.value(key);
            if (value.isUndefined())
                continue;
            if (key == QLatin1String("value") &&
                QJsonDocument(QJsonObject{{QStringLiteral("value"), value}}).toJson(QJsonDocument::Compact).size() >
                    512) {
                selected.insert(key, QStringLiteral("<实际返回值过长，未展开>"));
            } else {
                selected.insert(key, value);
            }
        }
        if (!item.targetInstanceId.isEmpty() && !selected.contains(QStringLiteral("instanceId")))
            selected.insert(QStringLiteral("instanceId"), item.targetInstanceId);
        const QString json = QString::fromUtf8(QJsonDocument(selected).toJson(QJsonDocument::Compact)).left(700);
        evidenceLines.append(QStringLiteral("- %1（callId=%2）：%3").arg(item.toolName, item.callId, json));
    }
    const QString evidenceText = QStringLiteral("工具依据：\n%1").arg(evidenceLines.join(QLatin1Char('\n')));

    if (unresolved) {
        return QStringLiteral("本轮工具结果未能确认成功，不能报告为成功。\n%1").arg(evidenceText);
    }
    if ((moduleOutputRequested && !hasMeasuredValue) ||
        (!moduleOutputRequested && evidence.last().toolName != QLatin1String("get_module_output"))) {
        return QStringLiteral("工具返回了运行状态，但本轮没有取得可引用的模块测量值；不能据此断言测量成功。\n%1")
            .arg(evidenceText);
    }

    const QString reply = content.trimmed();
    return (reply.isEmpty() ? QStringLiteral("本轮实际测量结果如下。") : reply) + QStringLiteral("\n\n") + evidenceText;
}

// ========== Tool Confirm (通过 QueuedConnection 入队，避免阻塞按钮信号链) ==========

bool AgentController::confirmPendingTools(const QString& confirmationId) {
    const AgentState currentState = state();
    if (currentState != AgentState::Confirming) {
        qWarning() << "[AgentController] confirmPendingTools called in state" << stateName(currentState);
        return false;
    }
    // 阶段1 审核整改 R2 + 复审2 R1：批准必须绑定到用户所看到的批次——
    // 空 id 与错配（旧批次迟到事件）一律拒绝,零副作用,当前批次保持待确认
    if (confirmationId.isEmpty() || confirmationId != m_pendingConfirmationId) {
        Logger::instance().warning(QStringLiteral("[AgentController] 确认被拒绝（id 为空或错配）: 提交=%1 当前=%2")
                                       .arg(confirmationId, m_pendingConfirmationId),
                                   QStringLiteral("Agent"));
        return false;
    }
    if (m_pendingToolCalls.isEmpty()) {
        transitionTo(AgentState::Idle);
        return false;
    }
    if (m_dispatchQueued)
        return false;

    // 执行放到事件队列中，避免确认按钮槽同步执行插件或阻塞 GUI；排队窗口内
    // 仍保留批次快照，以便撤销、工程切换和权限变更先行取消/拒绝该确认。
    m_dispatchQueued = true;
    m_queuedContinueAfterPending = m_continueAfterPendingTools;
    QMetaObject::invokeMethod(
        this,
        [this, confirmationId]() {
            if (!m_dispatchQueued || state() != AgentState::Confirming || confirmationId != m_pendingConfirmationId)
                return;

            const QJsonArray calls = m_pendingToolCalls;
            const bool continueAfter = m_queuedContinueAfterPending;
            m_dispatchQueued = false;
            m_pendingToolCalls = QJsonArray();
            m_pendingConfirmationId.clear();
            m_continueAfterPendingTools = continueAfter;
            doConfirmPendingTools(calls, confirmationId);
            m_pendingFileTargetPaths = QJsonObject();
            m_pendingFileTargetsCaptured = false;
            m_continueAfterPendingTools = true;
        },
        Qt::QueuedConnection);
    return true;
}

void AgentController::doConfirmPendingTools(QJsonArray calls, const QString& confirmationId) {
    const AgentState currentState = state();
    if (currentState != AgentState::Confirming) {
        qWarning() << "[AgentController] doConfirmPendingTools: state changed to" << stateName(currentState);
        return;
    }

    auto auditBatch = [this](const QJsonArray& batch, const QString& outcome) {
        for (const QJsonValue& v : batch) {
            const QJsonObject tc = v.toObject();
            AgentActionLogEntry e;
            e.timestamp = QDateTime::currentDateTime();
            e.actor = "Agent";
            e.action = toolCallName(tc);
            e.params = compactAuditParams(e.action, toolCallParams(tc));
            e.result = outcome;
            e.undoable = false;
            emit actionLogEntryAdded(e);
        }
    };
    auto clearResumeSnapshot = [this]() {
        if (m_actor)
            m_actor->clearConfirmedResumeSnapshot();
        m_pendingResumeSnapshotValid = false;
        m_pendingResumeRunId.clear();
        m_pendingResumeSessionId.clear();
        m_pendingResumeState = 0;
        m_pendingResumeLifecycleGeneration = 0;
    };

    // 阶段1 §4：确认绑定工程与配置版本——窗口期内目标变化则整批拒绝，零副作用，
    // 不凭陈旧确认执行
    QString staleReason;
    if (!confirmationContextStillValid(calls, &staleReason)) {
        m_pendingToolCalls = QJsonArray();
        m_pendingFileTargetPaths = QJsonObject();
        m_pendingFileTargetsCaptured = false;
        clearResumeSnapshot();
        auditBatch(calls, QStringLiteral("expired"));
        // 仅聊天路径的历史中存在 assistant tool_calls；Bridge 路径无此消息，
        // 补 tool 结果反而会制造孤立 tool 消息
        if (m_continueAfterPendingTools) {
            appendToolResultsForCalls(
                calls, QJsonObject{{"status", QStringLiteral("rejected")},
                                   {"errorCode", QStringLiteral("CONFIRMATION_EXPIRED")},
                                   {"error", QStringLiteral("Confirmation expired: %1").arg(staleReason)},
                                   {"retryable", false}});
        }
        transitionTo(AgentState::Idle);
        emit llmResponseReceived(QStringLiteral("确认已失效（%1），未执行任何操作").arg(staleReason), {});
        return;
    }
    // 阶段1 §2：执行前复验权限——确认窗口内权限降级不产生未批准操作
    QString deniedToolName;
    QJsonObject deniedToolParams;
    for (const QJsonValue& v : calls) {
        if (evaluateToolGate(toolCallName(v.toObject()), toolCallParams(v.toObject())) == ToolGate::Deny) {
            deniedToolName = toolCallName(v.toObject());
            deniedToolParams = toolCallParams(v.toObject());
            break;
        }
    }
    if (!deniedToolName.isEmpty()) {
        m_pendingToolCalls = QJsonArray();
        m_pendingFileTargetPaths = QJsonObject();
        m_pendingFileTargetsCaptured = false;
        clearResumeSnapshot();
        auditBatch(calls, QStringLiteral("denied"));
        if (m_continueAfterPendingTools) {
            const QJsonObject userPermissionError =
                m_actor ? m_actor->userPermissionPreflight(deniedToolName, deniedToolParams) : QJsonObject();
            QJsonObject details = userPermissionError.value(QStringLiteral("details")).toObject();
            appendToolResultsForCalls(
                calls, QJsonObject{{"status", QStringLiteral("rejected")},
                                   {"errorCode", QStringLiteral("PERMISSION_DENIED")},
                                   {"error", QStringLiteral("User or Agent permission changed before execution")},
                                   {"retryable", false},
                                   {"details", details}});
        }
        transitionTo(AgentState::Idle);
        emit llmResponseReceived(QStringLiteral("用户或 Agent 权限已变化，确认批次被拒绝，未执行任何操作"), {});
        return;
    }

    transitionTo(AgentState::Executing);
    if (m_pendingResumeSnapshotValid)
        m_actor->bindConfirmedResumeSnapshot(m_pendingResumeRunId, m_pendingResumeSessionId, m_pendingResumeState,
                                             m_pendingResumeLifecycleGeneration);
    if (m_continueAfterPendingTools) {
        extendAgentLoop(calls, confirmationId);
        clearResumeSnapshot();
        return;
    }

    // Bridge/手动确认路径：携带原始 callId 执行，逐 call 恰有一条审计
    QList<AgentActor::ToolInvocation> tools;
    for (int callIndex = 0; callIndex < calls.size(); ++callIndex) {
        QJsonObject tc = calls.at(callIndex).toObject();
        const QString name = toolCallName(tc);
        const QString callId = tc.value(QStringLiteral("id")).toString();
        if (!name.isEmpty()) {
            const QJsonObject cameraSnapshot =
                m_pendingFileTargetPaths.value(QStringLiteral("camera-call:") + callId).toObject();
            const QJsonObject variableSnapshot =
                m_pendingFileTargetPaths.value(variableSnapshotKey(callIndex)).toObject();
            const QJsonObject importSnapshot =
                m_pendingFileTargetPaths.value(QStringLiteral("data-source-import:%1").arg(callIndex)).toObject();
            const QJsonObject annotationExportSnapshot =
                m_pendingFileTargetPaths.value(QStringLiteral("annotation-export:") + callId).toObject();
            const QJsonObject annotationTransformSnapshot =
                m_pendingFileTargetPaths.value(QStringLiteral("annotation-transform:") + callId).toObject();
            tools.append({callId, name, toolCallParams(tc), cameraSnapshot,
                          executionSideEffectAuthorization(tc, confirmationId, m_pendingFileTargetPaths),
                          variableSnapshot, importSnapshot, annotationExportSnapshot, annotationTransformSnapshot});
        }
    }
    QJsonObject batchResult = m_actor->executeTools(tools, QString("Confirmed Agent tools"));
    clearResumeSnapshot();
    QJsonArray resultsArray = batchResult["results"].toArray();
    for (int i = 0; i < resultsArray.size() && i < tools.size(); ++i) {
        QJsonObject result = resultsArray[i].toObject()["result"].toObject();
        AgentActionLogEntry e;
        e.timestamp = QDateTime::currentDateTime();
        e.actor = "Agent";
        e.action = tools[i].tool;
        e.params = compactAuditResultParams(e.action, tools[i].params, result);
        e.result = confirmedToolAuditOutcome(result);
        // 阶段1 §6：undoable = 本次成功且确属可撤销的工程编辑命令
        e.undoable = isUndoableChange(tools[i].tool, result);
        emit actionLogEntryAdded(e);
    }
    transitionTo(AgentState::Idle);
}

bool AgentController::rejectPendingTools(const QString& confirmationId) {
    const AgentState currentState = state();
    if (currentState != AgentState::Confirming) {
        qWarning() << "[AgentController] rejectPendingTools called in state" << stateName(currentState);
        return false;
    }
    // 阶段1 审核整改 R2 + 复审2 R1：与 confirm 同口径——空 id 或错配一律忽略
    if (confirmationId.isEmpty() || confirmationId != m_pendingConfirmationId) {
        Logger::instance().warning(QStringLiteral("[AgentController] 拒绝请求被忽略（id 为空或错配）: 提交=%1 当前=%2")
                                       .arg(confirmationId, m_pendingConfirmationId),
                                   QStringLiteral("Agent"));
        return false;
    }
    // 阶段1 §4：拒绝零副作用且可追踪——每个待确认 call 记一条 rejected 审计
    const QJsonArray calls = m_pendingToolCalls;
    Project* currentProject = ProjectManager::instance().currentProject();
    for (const QJsonValue& v : calls) {
        const QJsonObject tc = v.toObject();
        AgentActionLogEntry e;
        e.timestamp = QDateTime::currentDateTime();
        e.actor = "Agent";
        e.action = toolCallName(tc);
        e.params = compactAuditParams(e.action, toolCallParams(tc));
        e.result = QStringLiteral("rejected");
        e.undoable = false;
        emit actionLogEntryAdded(e);

        // Phase 1（负向约束自动沉淀）：用户拒绝待确认工具调用 → 记录 Candidate 纠正记忆
        if (currentProject && !e.action.isEmpty()) {
            AgentMemoryEntry neg;
            neg.scope = MemoryScope::Project;
            neg.kind = MemoryKind::Correction;
            neg.status = MemoryStatus::Candidate;
            neg.source = QStringLiteral("confirm_reject");
            neg.conflictKey = QStringLiteral("reject:") + e.action.toLower();
            neg.tools = QStringList{e.action};
            neg.rule = QStringLiteral("执行 %1 前需谨慎核对并尊重用户拒绝偏好（上次被拒参数：%2）")
                           .arg(e.action, e.params.left(180));
            neg.rationale = QStringLiteral("User rejected pending confirmation for tool '%1'").arg(e.action);
            AgentMemoryStore::upsertEntry(currentProject, neg);
        }
    }
    // assistant 的 tool_calls 已在聊天历史中；拒绝也必须逐 call 回一条 tool 结果，
    // 否则下一次请求会触发 OpenAI 协议错误（insufficient tool messages）。
    // Bridge 路径没有 assistant tool_calls，不能补 tool 消息。
    const bool fromChat = m_continueAfterPendingTools;
    m_pendingToolCalls = QJsonArray();
    m_pendingConfirmationId.clear();
    m_dispatchQueued = false;
    m_pendingFileTargetPaths = QJsonObject();
    m_pendingFileTargetsCaptured = false;
    if (m_actor)
        m_actor->clearConfirmedResumeSnapshot();
    m_pendingResumeSnapshotValid = false;
    m_pendingResumeRunId.clear();
    m_pendingResumeSessionId.clear();
    m_pendingResumeState = 0;
    m_pendingResumeLifecycleGeneration = 0;
    m_continueAfterPendingTools = true;
    if (fromChat) {
        appendToolResultsForCalls(calls, QJsonObject{{"status", QStringLiteral("rejected")},
                                                     {"errorCode", QStringLiteral("USER_REJECTED")},
                                                     {"error", QStringLiteral("User rejected the tool call")},
                                                     {"retryable", false}});
    }
    transitionTo(AgentState::Idle);
    emit llmResponseReceived("Tool execution cancelled by user.", {});
    return true;
}

// ========== Agent Loop Core ==========

void AgentController::extendAgentLoop(const QJsonArray& toolCalls, const QString& confirmationId) {
    const AgentState currentState = state();
    if (currentState != AgentState::Executing) {
        qWarning() << "[AgentController] Unexpected extendAgentLoop in state" << stateName(currentState);
        return;
    }
    // 中止代号：工具执行（可能含嵌套运行等待）返回后据此判定本轮是否已被用户中止
    const quint64 turn = m_turnGeneration;
    // 阶段1 审核整改 R3：超限路径也必须保证"每个原始 call ID 恰有一个结果"——
    // assistant 消息（含 tool_calls）已入历史,若不逐 call 补结构化失败结果,
    // 对话将留下孤立 tool_calls（违反 OpenAI 协议与计划 §12.5 对话合法性）
    auto appendLimitResults = [this](const QJsonArray& calls, const QString& errorCode, const QString& message) {
        for (const QJsonValue& v : calls) {
            const QJsonObject tc = v.toObject();
            const QJsonObject result{{"error", message}, {"errorCode", errorCode}, {"retryable", false}};
            AgentActionLogEntry e;
            e.timestamp = QDateTime::currentDateTime();
            e.actor = "Agent";
            e.action = toolCallName(tc);
            e.params = compactAuditParams(e.action, toolCallParams(tc));
            e.result = QStringLiteral("skipped");
            e.undoable = false;
            emit actionLogEntryAdded(e);

            const QString callId = tc.value(QStringLiteral("id")).toString();
            if (callId.isEmpty())
                continue; // 无 id 无法回 tool 消息（协议垃圾,审计已留痕）
            AgentMessage tm;
            tm.role = "tool";
            tm.toolCallId = callId;
            tm.content = QString(QJsonDocument(result).toJson(QJsonDocument::Compact));
            m_conversationHistory.append(tm);
        }
        trimHistoryIfNeeded();
    };
    // L9 检查点 1：超时批次不执行，并为原始调用补齐协议结果。
    if (turnDeadlineExceeded()) {
#ifdef DEEPLUX_BUILD_TESTS
        const int deadline = m_turnDeadlineOverride >= 0 ? m_turnDeadlineOverride : turnDeadlineMs();
#else
        const int deadline = turnDeadlineMs();
#endif
        const QString message = QStringLiteral("已超过单轮总时长上限（%1 ms），本轮已中止").arg(deadline);
        appendLimitResults(toolCalls, QStringLiteral("TURN_DEADLINE_EXCEEDED"), message);
        endTurnWithReason(message, message, false);
        return;
    }
    if (toolCalls.size() > kMaxToolCallsPerTurn) {
        appendLimitResults(toolCalls, QStringLiteral("BATCH_LIMIT_EXCEEDED"),
                           QStringLiteral("已达到单轮工具数量上限（%1），本批次未执行").arg(kMaxToolCallsPerTurn));
        transitionTo(AgentState::Idle);
        emit llmErrorOccurred("已达到单轮工具数量上限");
        return;
    }
    if (m_agentTurnCount >= kMaxAgentToolTurns) {
        appendLimitResults(toolCalls, QStringLiteral("TURN_LIMIT_EXCEEDED"),
                           QStringLiteral("已达到自动执行轮数上限（%1），本批次未执行").arg(kMaxAgentToolTurns));
        transitionTo(AgentState::Idle);
        emit llmErrorOccurred("已达到自动执行轮数上限");
        return;
    }

    int invalidIndex = -1;
    for (int i = 0; i < toolCalls.size(); ++i) {
        const QJsonObject call = toolCalls.at(i).toObject();
        const QString name = toolCallName(call);
        // Observer 的写操作优先返回 PERMISSION_DENIED，即使模型给了非法参数。
        if (evaluateToolGate(name, toolCallParams(call)) == ToolGate::Deny)
            continue;
        bool valid = false;
        toolCallParams(call, &valid);
        if (!valid) {
            invalidIndex = i;
            break;
        }
    }
    if (invalidIndex >= 0) {
        QList<ToolOutcome> outcomes;
        outcomes.reserve(toolCalls.size());
        for (int i = 0; i < toolCalls.size(); ++i) {
            const QJsonObject call = toolCalls.at(i).toObject();
            const QString name = toolCallName(call);
            const bool denied = evaluateToolGate(name, toolCallParams(call)) == ToolGate::Deny;
            const bool malformed = i == invalidIndex;
            const QJsonObject result =
                denied ? deniedToolResult(name, permissionLevelName(m_permissionLevel), m_actor, toolCallParams(call))
                       : QJsonObject{{"error", malformed ? QStringLiteral("Malformed tool arguments")
                                                         : QStringLiteral("Batch skipped due to invalid arguments")},
                                     {"errorCode", malformed ? QStringLiteral("INVALID_PARAM")
                                                             : QStringLiteral("SKIPPED_DUE_TO_PREVIOUS_ERROR")},
                                     {"retryable", false}};
            outcomes.append({call.value(QStringLiteral("id")).toString(), name, result, false, denied});
            AgentActionLogEntry entry;
            entry.timestamp = QDateTime::currentDateTime();
            entry.actor = "Agent";
            entry.action = name;
            entry.params = compactAuditParams(name, toolCallParams(call));
            entry.result =
                denied ? QStringLiteral("denied") : (malformed ? QStringLiteral("error") : QStringLiteral("skipped"));
            entry.undoable = false;
            emit actionLogEntryAdded(entry);

            const QString callId = call.value(QStringLiteral("id")).toString();
            if (!callId.isEmpty()) {
                AgentMessage message;
                message.role = "tool";
                message.toolCallId = callId;
                message.content = QString(QJsonDocument(result).toJson(QJsonDocument::Compact));
                m_conversationHistory.append(message);
            }
        }
        trimHistoryIfNeeded();
        transitionTo(AgentState::Idle);
        emit llmErrorOccurred(batchFailureSummary(QStringLiteral("批次未执行（工具参数格式无效）"), outcomes, false));
        return;
    }
    ++m_agentTurnCount;

    // 解析 tool_calls（阶段1 §7：保留原始 callId；§2：逐项权限门禁——被拒绝的
    // 调用不进入 Actor（零副作用），但同样获得结构化结果，保证对话合法性：
    // 每个原始 tool call 恰有一条 tool 消息与一条审计）
    struct ParsedCall {
        QString id;
        QString name;
        QJsonObject params;
        int callIndex = -1;
        bool denied = false;
    };
    QList<ParsedCall> parsed;
    QList<AgentActor::ToolInvocation> allowed;
    QList<int> allowedPositions;
    for (int callIndex = 0; callIndex < toolCalls.size(); ++callIndex) {
        const QJsonValue& v = toolCalls.at(callIndex);
        QJsonObject tc = v.toObject();
        ParsedCall pc;
        pc.id = tc["id"].toString();
        pc.name = toolCallName(tc);
        pc.params = toolCallParams(tc);
        pc.callIndex = callIndex;
        if (pc.name.isEmpty()) {
            if (pc.id.isEmpty())
                continue;     // 无名无 id 的协议垃圾：无法路由也无法回消息
            pc.denied = true; // 有名缺失但有 id → UNKNOWN_TOOL 结果回给模型
        } else if (evaluateToolGate(pc.name, pc.params) == ToolGate::Deny) {
            pc.denied = true;
        } else {
            const QJsonObject cameraSnapshot =
                m_pendingFileTargetPaths.value(QStringLiteral("camera-call:") + pc.id).toObject();
            const QJsonObject variableSnapshot =
                m_pendingFileTargetPaths.value(variableSnapshotKey(pc.callIndex)).toObject();
            const QJsonObject importSnapshot =
                m_pendingFileTargetPaths.value(QStringLiteral("data-source-import:%1").arg(pc.callIndex)).toObject();
            const QJsonObject annotationExportSnapshot =
                m_pendingFileTargetPaths.value(QStringLiteral("annotation-export:") + pc.id).toObject();
            const QJsonObject annotationTransformSnapshot =
                m_pendingFileTargetPaths.value(QStringLiteral("annotation-transform:") + pc.id).toObject();
            allowed.append({pc.id, pc.name, pc.params, cameraSnapshot,
                            executionSideEffectAuthorization(v.toObject(), confirmationId, m_pendingFileTargetPaths),
                            variableSnapshot, importSnapshot, annotationExportSnapshot, annotationTransformSnapshot});
            allowedPositions.append(parsed.size());
        }
        parsed.append(pc);
    }
    if (parsed.isEmpty()) {
        transitionTo(AgentState::Idle);
        emit llmErrorOccurred("No valid tool calls to execute");
        return;
    }

    // 批量执行允许项（callId 贯通；遇错停止后未执行项由 Actor 补 SKIPPED 结果）
    QJsonObject batchResult;
    if (!allowed.isEmpty())
        batchResult = m_actor->executeTools(allowed, QString("Agent turn %1").arg(m_agentTurnCount));

    // 按原始顺序归并结果：执行项取 Actor 结果,被拒项取 PERMISSION_DENIED/UNKNOWN_TOOL
    QJsonArray resultsArray = batchResult["results"].toArray();
    QMap<int, QJsonObject> resultByPosition;
    QMap<int, bool> executedByPosition;
    for (int i = 0; i < resultsArray.size() && i < allowedPositions.size(); ++i) {
        resultByPosition[allowedPositions[i]] = resultsArray[i].toObject()["result"].toObject();
        executedByPosition[allowedPositions[i]] = resultsArray[i].toObject().value(QStringLiteral("executed")).toBool();
    }

    QList<ToolOutcome> outcomes;
    outcomes.reserve(parsed.size());
    for (int i = 0; i < parsed.size(); ++i) {
        QJsonObject result = parsed[i].denied ? deniedToolResult(parsed[i].name, permissionLevelName(m_permissionLevel),
                                                                 m_actor, parsed[i].params)
                                              : resultByPosition.value(i);
        const int durationMs = takeElapsedMs(result);
        outcomes.append({parsed[i].id, parsed[i].name, result, executedByPosition.value(i, false), parsed[i].denied});
        AgentActionLogEntry e;
        e.timestamp = QDateTime::currentDateTime();
        e.actor = "Agent";
        e.action = parsed[i].name;
        e.params = compactAuditResultParams(e.action, parsed[i].params, result);
        e.result = parsed[i].denied ? QStringLiteral("denied") : confirmedToolAuditOutcome(result);
        e.durationMs = durationMs;
        // 阶段1 §6：undoable = 本次成功且确属可撤销的工程编辑命令
        e.undoable = !parsed[i].denied && isUndoableChange(parsed[i].name, result);
        emit actionLogEntryAdded(e);

        AgentMessage tm;
        tm.role = "tool";
        tm.toolCallId = parsed[i].id;
        tm.content = QString(QJsonDocument(result).toJson(QJsonDocument::Compact));
        m_conversationHistory.append(tm);
        if (!parsed[i].denied && result.value(QStringLiteral("status")) == QLatin1String("pending") &&
            (parsed[i].name == QLatin1String("wait_for_run") || parsed[i].name == QLatin1String("get_module_output"))) {
            QJsonObject boundParams = parsed[i].params;
            boundParams["runId"] = result.value(QStringLiteral("runId"));
            m_pendingQueries.append({parsed[i].id, parsed[i].name, boundParams});
        }
    }
    // 中止后仍保留审计与 tool 消息（保持 assistant.tool_calls 配对），但不续跑 LLM
    if (turn != m_turnGeneration || state() != AgentState::Executing) {
        qWarning() << "[AgentController] tool batch finished after abort; dropping continuation";
        return;
    }
    attachToolImages(resultsArray);
    // L9 检查点 2：等待类工具可能跨过 deadline
    if (turnDeadlineExceeded()) {
#ifdef DEEPLUX_BUILD_TESTS
        const int deadline = m_turnDeadlineOverride >= 0 ? m_turnDeadlineOverride : turnDeadlineMs();
#else
        const int deadline = turnDeadlineMs();
#endif
        const QString message = QStringLiteral("已超过单轮总时长上限（%1 ms），本轮已中止").arg(deadline);
        endTurnWithReason(message, message, false);
        return;
    }
    trimHistoryIfNeeded();

    // 已经执行过任一工具的批次不自动重试。只有全批预校验零执行、明确可修正的参数错误
    // 才回传给模型；相同工具/错误码/有效参数重复两次或达到纠错上限时终止。
    if (batchResult["status"].toString() == "partial_failed") {
        if (batchResult.value(QStringLiteral("failedTool")).toString() == QLatin1String("validate_flow") &&
            batchResult.value(QStringLiteral("errorCode")).toString() == QLatin1String("ENGINE_OUT_OF_SYNC")) {
            m_parameterFailureSignatures.clear();
            cancelPendingQueries(QStringLiteral("batch_failed"));
            continueAgentLoop();
            return;
        }
        if (batchResult.value(QStringLiteral("errorCode")).toString() == QLatin1String("PROJECT_SWITCHED")) {
            m_parameterFailureSignatures.clear();
            continueAgentLoop();
            return;
        }
        cancelPendingQueries(QStringLiteral("batch_failed"));
        bool attemptedAny = false;
        bool parameterCorrectionEligible =
            batchResult.value(QStringLiteral("executed")).toInt() == 0 && !outcomes.isEmpty();
        bool repeatedParameterFailure = false;
        bool hasParameterFailure = false;
        QSet<QString> currentFailureSignatures;
        for (const ToolOutcome& outcome : outcomes) {
            attemptedAny |= outcome.executed;
            if (outcome.executed || outcome.denied) {
                parameterCorrectionEligible = false;
                continue;
            }
            const QString errorCode = outcome.result.value(QStringLiteral("errorCode")).toString();
            if (errorCode == QLatin1String("SKIPPED_DUE_TO_PREVIOUS_ERROR"))
                continue;
            if ((errorCode != QLatin1String("INVALID_PARAM") && errorCode != QLatin1String("MISSING_PARAM") &&
                 errorCode != QLatin1String("UNKNOWN_TOOL")) ||
                !outcome.result.value(QStringLiteral("retryable")).toBool()) {
                parameterCorrectionEligible = false;
                continue;
            }

            hasParameterFailure = true;
            const auto parsedCall = std::find_if(parsed.cbegin(), parsed.cend(), [&outcome](const ParsedCall& call) {
                return call.id == outcome.callId;
            });
            if (parsedCall == parsed.cend()) {
                parameterCorrectionEligible = false;
                continue;
            }
            const QString signature =
                outcome.toolName + QLatin1Char('|') + errorCode + QLatin1Char('|') +
                QString::fromUtf8(QJsonDocument(parsedCall->params).toJson(QJsonDocument::Compact));
            repeatedParameterFailure |= m_parameterFailureSignatures.contains(signature);
            currentFailureSignatures.insert(signature);
        }

        if (parameterCorrectionEligible && hasParameterFailure && !repeatedParameterFailure &&
            m_parameterCorrectionRetries < kMaxParameterCorrectionRetries) {
            // Compare only with the immediately previous correction batch. A→B→A
            // is still progress between attempts; only consecutive repeats stop.
            m_parameterFailureSignatures = currentFailureSignatures;
            ++m_parameterCorrectionRetries;
            continueAgentLoop();
            return;
        }

        QString heading =
            attemptedAny ? QStringLiteral("批次部分失败") : QStringLiteral("批次未执行（参数校验未通过）");
        if (parameterCorrectionEligible && hasParameterFailure) {
            heading =
                repeatedParameterFailure
                    ? QStringLiteral("连续两次相同参数错误，已停止自动纠错")
                    : QStringLiteral("参数纠错次数达到上限（%1），已停止自动纠错").arg(kMaxParameterCorrectionRetries);
        }
        transitionTo(AgentState::Idle);
        emit llmErrorOccurred(batchFailureSummary(heading, outcomes, attemptedAny));
        return;
    }

    Logger::instance().addLog(QString("[AgentLoop] Executed %1 tool(s)").arg(resultsArray.size()), LogLevel::Debug,
                              "Agent");

    // A successful batch breaks the sequence of consecutive validation failures.
    m_parameterFailureSignatures.clear();
    if (!m_pendingQueries.isEmpty()) {
        m_pendingQueryDeadline = QDateTime::currentDateTimeUtc().addSecs(30);
        const int generation = ++m_waitGeneration;
        QTimer::singleShot(50, this, [this, generation]() { pollPendingQueries(generation); });
        return;
    }
    continueAgentLoop();
}

void AgentController::cancelPendingQueries(const QString& reason) {
    for (const PendingQuery& query : m_pendingQueries) {
        const QJsonObject result{{"status", QStringLiteral("cancelled")},
                                 {"runId", query.params.value(QStringLiteral("runId"))},
                                 {"reason", reason},
                                 {"retryable", false}};
        for (int i = m_conversationHistory.size() - 1; i >= 0; --i) {
            AgentMessage& message = m_conversationHistory[i];
            if (message.role == QLatin1String("tool") && message.toolCallId == query.callId) {
                message.content = QString(QJsonDocument(result).toJson(QJsonDocument::Compact));
                break;
            }
        }
        AgentActionLogEntry audit;
        audit.timestamp = QDateTime::currentDateTime();
        audit.actor = QStringLiteral("Agent");
        audit.action = query.name;
        audit.params = compactAuditParams(audit.action, query.params);
        audit.result = QStringLiteral("cancelled");
        emit actionLogEntryAdded(audit);
    }
    m_pendingQueries.clear();
}

void AgentController::pollPendingQueries(int generation) {
    if (generation != m_waitGeneration || state() != AgentState::Executing)
        return;
    const bool expired = QDateTime::currentDateTimeUtc() >= m_pendingQueryDeadline;
    for (int i = m_pendingQueries.size() - 1; i >= 0; --i) {
        const PendingQuery query = m_pendingQueries.at(i);
        if (!expired &&
            !RunEngine::instance().runObservation(query.params.value(QStringLiteral("runId")).toString()).finished)
            continue;
        QJsonObject result = m_actor->executeTool(query.name, query.params);
        if (!expired && result.value(QStringLiteral("status")) == QLatin1String("pending"))
            continue;
        if (expired && result.value(QStringLiteral("status")) == QLatin1String("pending"))
            result = QJsonObject{{"status", QStringLiteral("timeout")},
                                 {"runId", result.value(QStringLiteral("runId"))},
                                 {"retryable", true}};
        for (int j = m_conversationHistory.size() - 1; j >= 0; --j) {
            AgentMessage& message = m_conversationHistory[j];
            if (message.role == QLatin1String("tool") && message.toolCallId == query.callId) {
                message.content = QString(QJsonDocument(result).toJson(QJsonDocument::Compact));
                break;
            }
        }
        AgentActionLogEntry audit;
        audit.timestamp = QDateTime::currentDateTime();
        audit.actor = QStringLiteral("Agent");
        audit.action = query.name;
        audit.params = compactAuditParams(audit.action, query.params);
        const QString status = result.value(QStringLiteral("status")).toString();
        audit.result = result.contains(QStringLiteral("error"))
                           ? QStringLiteral("error")
                           : ((status == QLatin1String("timeout") || status == QLatin1String("failed") ||
                               status == QLatin1String("uncertain") || status == QLatin1String("cancelled") ||
                               status == QLatin1String("unavailable"))
                                  ? status
                                  : QStringLiteral("success"));
        emit actionLogEntryAdded(audit);
        m_pendingQueries.removeAt(i);
    }
    if (!m_pendingQueries.isEmpty()) {
        QTimer::singleShot(50, this, [this, generation]() { pollPendingQueries(generation); });
        return;
    }
    continueAgentLoop();
}

void AgentController::continueAgentLoop() {
    // 内部等待不发起新 LLM 轮次，也不消耗工具轮数；结果就绪后再续接协议。
    emit agentLoopIterating();
    if (!m_llmClient) {
        m_parameterCorrectionRetries = 0;
        m_parameterFailureSignatures.clear();
        transitionTo(AgentState::Idle);
        emit llmErrorOccurred("LLM disconnected during agent loop");
        return;
    }
    if (turnDeadlineExceeded()) {
#ifdef DEEPLUX_BUILD_TESTS
        const int deadline = m_turnDeadlineOverride >= 0 ? m_turnDeadlineOverride : turnDeadlineMs();
#else
        const int deadline = turnDeadlineMs();
#endif
        const QString message = QStringLiteral("已超过单轮总时长上限（%1 ms），本轮已中止").arg(deadline);
        endTurnWithReason(message, message, false);
        return;
    }
    transitionTo(AgentState::Thinking);
    sendPreparedContext();
}

void AgentController::sendLLMRequest(AgentConversation ctx) {
    if (!m_llmClient)
        return;
    // Phase 3：单槽客户端 sendRequest 会 abort 一切在途请求——压缩在途时被静默杀死
    // （无失败回调）。立即清理压缩状态防在途标志卡死；迟到回调由 requestId 失配拒绝。
    if (!m_compactionRequestId.isEmpty())
        discardLlmCompactionState();
    ctx.requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_activeLLMRequestId = ctx.requestId;
    m_llmClient->sendRequest(ctx, activeToolsForRequest());
}

// ========== Helpers ==========

} // namespace DeepLux

#include "AgentController.h"

#include "AgentActor.h"
#include "AgentAuditLog.h"
#include "AgentBridge.h"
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

AgentController::AgentController(QObject* parent)
    : QObject(parent), m_observer(new AgentObserver(this)), m_actor(new AgentActor(this)) {}

AgentController::~AgentController() = default;

AgentController& AgentController::instance() {
    static AgentController instance;
    return instance;
}

bool AgentController::initialize() {
    if (m_initialized)
        return true;
    qRegisterMetaType<AgentResponse>("AgentResponse");
    qRegisterMetaType<AgentResponse>("DeepLux::AgentResponse");
    qRegisterMetaType<AgentActionLogEntry>("AgentActionLogEntry");
    qRegisterMetaType<AgentActionLogEntry>("DeepLux::AgentActionLogEntry");
    ToolSchema::instance().registerDefaultTools();
    if (!m_observer->initialize()) {
        qWarning() << "AgentController: Failed to initialize AgentObserver";
        return false;
    }
    connect(m_observer, &AgentObserver::guiEventOccurred, this, &AgentController::onGuiEvent);
    AgentBridge::instance().setToolCallCallback(
        [this](const QString& n, const QJsonObject& p) { return handleToolCall(n, p); });
    connect(m_actor, &AgentActor::toolExecuted, this,
            [this](const QString& t, const QJsonObject& r) { emit agentActionCompleted(t, r); });
    connect(m_actor, &AgentActor::toolError, this, [this](const QString& t, const QString& e) {
        emit agentActionCompleted(t, {{"error", e}});
    });
    m_systemPrompt = ConfigManager::instance().groupString("agent", "systemPrompt", defaultSystemPrompt());
    m_initialized = true;
    AgentAuditLog::instance().initialize(this);
    AgentToolImage::cleanupOlderThanDays(7);
    return true;
}

void AgentController::registerDataSourceViewHandler(QObject* owner, DataSourceViewHandler handler) {
    if (!owner || !handler || owner->thread() != thread()) {
        m_dataSourceViewOwner.clear();
        m_dataSourceViewHandler = {};
        return;
    }
    if (m_dataSourceViewOwner && m_dataSourceViewOwner != owner && m_dataSourceViewHandler) {
        const QJsonObject terminal = m_dataSourceViewHandler(QStringLiteral("__quick_measurement_owner_destroyed"), {});
        if (!terminal.value(QStringLiteral("requestId")).toString().isEmpty())
            m_lastQuickMeasurementStatus = terminal;
    }
    m_dataSourceViewOwner = owner;
    m_dataSourceViewHandler = std::move(handler);
}

void AgentController::unregisterDataSourceViewHandler(QObject* owner) {
    if (owner && m_dataSourceViewOwner == owner) {
        if (m_dataSourceViewHandler) {
            const QJsonObject terminal =
                m_dataSourceViewHandler(QStringLiteral("__quick_measurement_owner_destroyed"), {});
            if (!terminal.value(QStringLiteral("requestId")).toString().isEmpty())
                m_lastQuickMeasurementStatus = terminal;
        }
        m_dataSourceViewOwner.clear();
        m_dataSourceViewHandler = {};
    }
}

QJsonObject AgentController::executeDataSourceViewAction(const QString& toolName, const QJsonObject& params) const {
    if (QThread::currentThread() != thread())
        return {{QStringLiteral("error"), QStringLiteral("GUI display action must run on the owner thread")},
                {QStringLiteral("errorCode"), QStringLiteral("THREAD_AFFINITY")},
                {QStringLiteral("retryable"), false}};
    if (!m_dataSourceViewOwner || !m_dataSourceViewHandler) {
        if (toolName == QLatin1String("list_active_annotation_objects") ||
            toolName == QLatin1String("edit_active_annotation_masks") ||
            toolName == QLatin1String("list_active_annotation_categories") ||
            toolName == QLatin1String("edit_active_annotation_categories") ||
            toolName == QLatin1String("get_active_annotation_prompt_status") ||
            toolName == QLatin1String("cancel_active_annotation_prompt") ||
            toolName == QLatin1String("save_active_annotation_session") ||
            toolName == QLatin1String("open_active_annotation_session") ||
            toolName == QLatin1String("__sam_mask_edit_preflight") ||
            toolName == QLatin1String("__sam_prompt_cancel_confirmation_snapshot") ||
            toolName == QLatin1String("__sam_prompt_cancel_preflight") ||
            toolName.startsWith(QLatin1String("__sam_session_open_")))
            return {{QStringLiteral("error"), QStringLiteral("The SAM annotation dialog is not open")},
                    {QStringLiteral("errorCode"), QStringLiteral("SAM_DIALOG_NOT_OPEN")},
                    {QStringLiteral("retryable"), false}};
        if (toolName == QLatin1String("get_quick_measurement_status")) {
            const QString requestId = params.value(QStringLiteral("requestId")).toString();
            if (m_lastQuickMeasurementStatus.value(QStringLiteral("requestId")).toString() == requestId &&
                !requestId.isEmpty())
                return m_lastQuickMeasurementStatus;
            if (!m_lastQuickMeasurementStatus.isEmpty())
                return {{QStringLiteral("error"), QStringLiteral("Unknown or replaced quick measurement request")},
                        {QStringLiteral("errorCode"), QStringLiteral("QUICK_MEASURE_REQUEST_NOT_FOUND")},
                        {QStringLiteral("retryable"), false}};
        }
        return {{QStringLiteral("error"), QStringLiteral("Data source display requires an open GUI window")},
                {QStringLiteral("errorCode"), QStringLiteral("REQUIRES_GUI")},
                {QStringLiteral("retryable"), false}};
    }
    if (m_dataSourceViewOwner->thread() != QThread::currentThread())
        return {{QStringLiteral("error"), QStringLiteral("GUI display action must run on the owner thread")},
                {QStringLiteral("errorCode"), QStringLiteral("THREAD_AFFINITY")},
                {QStringLiteral("retryable"), false}};
    const QJsonObject result = m_dataSourceViewHandler(toolName, params);
    if (toolName == QLatin1String("begin_quick_measurement") &&
        result.value(QStringLiteral("status")) == QLatin1String("awaiting_user_input")) {
        m_lastQuickMeasurementStatus = result;
    } else if (toolName == QLatin1String("get_quick_measurement_status") ||
               toolName == QLatin1String("cancel_quick_measurement")) {
        const QString requestId = params.value(QStringLiteral("requestId")).toString();
        if (result.value(QStringLiteral("requestId")).toString() == requestId &&
            !result.value(QStringLiteral("errorCode")).toString().size())
            m_lastQuickMeasurementStatus = result;
        else if (result.value(QStringLiteral("errorCode")) == QLatin1String("QUICK_MEASURE_REQUEST_NOT_FOUND") &&
                 m_lastQuickMeasurementStatus.value(QStringLiteral("requestId")).toString() == requestId)
            return m_lastQuickMeasurementStatus;
    } else if (toolName == QLatin1String("__quick_measurement_owner_destroyed") &&
               !result.value(QStringLiteral("requestId")).toString().isEmpty()) {
        m_lastQuickMeasurementStatus = result;
    }
    return result;
}

QJsonObject AgentController::confirmedActiveAnnotationSessionSaveSnapshot(const QString& outputPath) const {
    if (state() != AgentState::Executing || outputPath.isEmpty())
        return {};
    const QString snapshotKey = QStringLiteral("sam-session-save-path:") + QDir::cleanPath(outputPath);
    const QJsonObject snapshot = m_pendingFileTargetPaths.value(snapshotKey).toObject();
    if (!snapshot.value(QStringLiteral("available")).toBool())
        return {};
    return snapshot;
}

QJsonObject AgentController::confirmedActiveAnnotationSessionOpenSnapshot(const QString& sessionPath) const {
    if (state() != AgentState::Executing || sessionPath.isEmpty())
        return {};
    const QString snapshotKey = QStringLiteral("sam-session-open-path:") + QDir::cleanPath(sessionPath);
    const QJsonObject snapshot = m_pendingFileTargetPaths.value(snapshotKey).toObject();
    if (!snapshot.value(QStringLiteral("available")).toBool())
        return {};
    return snapshot;
}

void AgentController::shutdown() {
    if (!m_initialized)
        return;
    if (m_llmClient && !m_activeLLMRequestId.isEmpty())
        m_llmClient->cancelRequest();
    m_activeLLMRequestId.clear();
    AgentBridge::instance().setToolCallCallback(nullptr);
    if (m_observer)
        m_observer->shutdown();
    if (m_llmClient)
        disconnect(m_llmClient, nullptr, this, nullptr);
    // 阶7 Agent 评审修复（P3-10）：清空客户端与待确认工具，避免 shutdown 后
    // sendUserMessage 仍向已断开客户端发请求或残留待确认状态
    m_llmClient = nullptr;
    m_pendingToolCalls = QJsonArray();
    m_pendingConfirmationId.clear();
    m_dispatchQueued = false;
    m_pendingFileTargetPaths = QJsonObject();
    m_pendingFileTargetsCaptured = false;
    cancelPendingQueries(QStringLiteral("controller_shutdown"));
    ++m_waitGeneration;
    m_initialized = false;
    AgentAuditLog::instance().shutdown();
    transitionTo(AgentState::Idle);
}

void AgentController::setPermissionLevel(PermissionLevel level) {
    if (m_permissionLevel == level)
        return;
    m_permissionLevel = level;
    emit permissionLevelChanged(level);
}

void AgentController::setLLMClient(ILLMClient* client) {
    if (m_llmClient && m_llmClient != client && !m_activeLLMRequestId.isEmpty())
        m_llmClient->cancelRequest();
    if (m_llmClient != client) {
        m_activeLLMRequestId.clear();
        if (state() == AgentState::Thinking)
            transitionTo(AgentState::Idle);
    }
    if (m_llmClient)
        disconnect(m_llmClient, nullptr, this, nullptr);
    m_llmClient = client;
    if (m_llmClient) {
        connect(m_llmClient, &ILLMClient::responseReceived, this, &AgentController::onLLMResponse,
                Qt::QueuedConnection);
        if (m_llmClient->supportsRequestCorrelation()) {
            connect(m_llmClient, &ILLMClient::requestFailed, this, &AgentController::onLLMRequestFailed,
                    Qt::QueuedConnection);
            connect(m_llmClient, &ILLMClient::errorOccurredClassifiedForRequest, this,
                    &AgentController::onLLMErrorClassifiedForRequest, Qt::QueuedConnection);
            connect(
                m_llmClient, &ILLMClient::streamStartedForRequest, this,
                [this](const QString& id) {
                    if (id == m_activeLLMRequestId)
                        onStreamStarted();
                },
                Qt::QueuedConnection);
            connect(
                m_llmClient, &ILLMClient::streamContentDeltaForRequest, this,
                [this](const QString& id, const QString& value) {
                    if (id == m_activeLLMRequestId)
                        onStreamContentDelta(value);
                },
                Qt::QueuedConnection);
            connect(
                m_llmClient, &ILLMClient::streamReasoningDeltaForRequest, this,
                [this](const QString& id, const QString& value) {
                    if (id == m_activeLLMRequestId)
                        onStreamReasoningDelta(value);
                },
                Qt::QueuedConnection);
            connect(
                m_llmClient, &ILLMClient::streamFinishedForRequest, this,
                [this](const QString& id) {
                    if (id == m_activeLLMRequestId)
                        onStreamFinished();
                },
                Qt::QueuedConnection);
            connect(
                m_llmClient, &ILLMClient::streamFailedForRequest, this,
                [this](const QString& id) {
                    if (id == m_activeLLMRequestId)
                        onStreamFailed();
                },
                Qt::QueuedConnection);
            connect(
                m_llmClient, &ILLMClient::streamFallbackForRequest, this,
                [this](const QString& id, const QString& why) {
                    if (id == m_activeLLMRequestId)
                        onStreamFallback(why);
                },
                Qt::QueuedConnection);
        } else {
            connect(m_llmClient, &ILLMClient::errorOccurred, this, &AgentController::onLLMError, Qt::QueuedConnection);
            connect(m_llmClient, &ILLMClient::errorOccurredClassified, this, &AgentController::onLLMErrorClassified,
                    Qt::QueuedConnection);
            connect(m_llmClient, &ILLMClient::streamStarted, this, &AgentController::onStreamStarted,
                    Qt::QueuedConnection);
            connect(m_llmClient, &ILLMClient::streamContentDelta, this, &AgentController::onStreamContentDelta,
                    Qt::QueuedConnection);
            connect(m_llmClient, &ILLMClient::streamReasoningDelta, this, &AgentController::onStreamReasoningDelta,
                    Qt::QueuedConnection);
            connect(m_llmClient, &ILLMClient::streamFinished, this, &AgentController::onStreamFinished,
                    Qt::QueuedConnection);
            connect(m_llmClient, &ILLMClient::streamFailed, this, &AgentController::onStreamFailed,
                    Qt::QueuedConnection);
            connect(m_llmClient, &ILLMClient::streamFallback, this, &AgentController::onStreamFallback,
                    Qt::QueuedConnection);
        }
    }
}

void AgentController::setSystemPrompt(const QString& prompt) {
    m_systemPrompt = prompt.trimmed();
    if (m_systemPrompt.isEmpty())
        m_systemPrompt = defaultSystemPrompt();
}

void AgentController::logAction(const AgentActionLogEntry& entry) {
    emit actionLogEntryAdded(entry);
}

void AgentController::clearConversation() {
    m_resumeAfterLoginPending = false;
    if (!m_activeLLMRequestId.isEmpty() && m_llmClient)
        m_llmClient->cancelRequest();
    m_activeLLMRequestId.clear();
    cancelPendingQueries(QStringLiteral("conversation_cleared"));
    m_conversationHistory.clear();
    ++m_waitGeneration;
    m_pendingToolCalls = QJsonArray();
    m_dispatchQueued = false;
    m_pendingFileTargetPaths = QJsonObject();
    m_pendingFileTargetsCaptured = false;
    m_continueAfterPendingTools = true;
    // 阶段1 §4：清理对话即丢弃待确认批次（零副作用）,快照与确认 id 一并复位
    m_pendingConfirmationId.clear();
    m_pendingHasProject = false;
    m_pendingProjectPath.clear();
    m_pendingProjectName.clear();
    m_pendingProjectFingerprint.clear();
    m_pendingDataSourceEpochCaptured = false;
    m_pendingDataSourceProjectIdentity = 0;
    m_pendingDataSourceGeneration = 0;
    m_pendingDataSourceViewOwnerCaptured = false;
    m_pendingDataSourceViewOwner.clear();
    m_pendingDataSourceViewOwnerIdentity = 0;
    m_pendingUndoIndex = -1;
    m_pendingUndoCount = -1;
    m_pendingResumeSnapshotValid = false;
    m_pendingResumeRunId.clear();
    m_pendingResumeSessionId.clear();
    m_pendingResumeState = 0;
    m_pendingResumeLifecycleGeneration = 0;
    m_agentTurnCount = 0;
    m_parameterCorrectionRetries = 0;
    m_parameterFailureSignatures.clear();
    transitionTo(AgentState::Idle);
}

bool AgentController::undoLastAgentAction() {
    if (!m_actor || !m_actor->undoStack() || !m_actor->undoStack()->canUndo())
        return false;
    if (RunEngine::instance().isBusy())
        return false;
    if (m_actor->undoBlockedByBarrier()) {
        AgentActionLogEntry e;
        e.timestamp = QDateTime::currentDateTime();
        e.actor = "User";
        e.action = "undo";
        e.result = QStringLiteral("blocked_by_undo_barrier");
        e.undoable = false;
        emit actionLogEntryAdded(e);
        emit undoRejected(QStringLiteral("最近一次不可撤销操作之前的 Agent 编辑不能撤销"));
        return false;
    }
    const bool applied = m_actor->undoLastAction();
    if (!applied && RunEngine::instance().isBusy())
        return false;
    AgentActionLogEntry e;
    e.timestamp = QDateTime::currentDateTime();
    e.actor = "User";
    e.action = "undo";
    e.result = applied ? QStringLiteral("success") : QStringLiteral("expired");
    e.undoable = false;
    emit actionLogEntryAdded(e);
    return applied;
}

// ========== State Machine ==========

void AgentController::transitionTo(AgentState newState) {
    {
        QMutexLocker locker(&m_stateMutex);
        if (m_state == newState)
            return;
        qDebug() << "[AgentState]" << stateName(m_state) << "->" << stateName(newState);
        m_state = newState;
    }
    if (newState == AgentState::Idle && m_resumeAfterLoginPending)
        QTimer::singleShot(0, this, &AgentController::startLoginContinuationIfIdle);
}

void AgentController::resumeAfterLogin() {
    if (!m_initialized || !m_llmClient || m_resumeAfterLoginPending)
        return;
    m_resumeAfterLoginPending = true;
    if (state() == AgentState::Idle)
        QTimer::singleShot(0, this, &AgentController::startLoginContinuationIfIdle);
}

void AgentController::startLoginContinuationIfIdle() {
    if (!m_resumeAfterLoginPending || state() != AgentState::Idle)
        return;
    m_resumeAfterLoginPending = false;
    sendUserMessage(QStringLiteral("用户已完成登录，请继续完成此前未完成的请求。"
                                   "若仍缺少操作权限，请说明具体权限；不要重复打开登录窗口。"));
}

bool AgentController::tryTransitionTo(AgentState expected, AgentState newState) {
    QMutexLocker locker(&m_stateMutex);
    if (m_state != expected)
        return false;
    if (m_state == newState)
        return true;
    qDebug() << "[AgentState]" << stateName(m_state) << "->" << stateName(newState);
    m_state = newState;
    return true;
}

QString AgentController::stateName(AgentState state) {
    switch (state) {
    case AgentState::Idle:
        return "Idle";
    case AgentState::Thinking:
        return "Thinking";
    case AgentState::Confirming:
        return "Confirming";
    case AgentState::Executing:
        return "Executing";
    }
    return "Unknown";
}

// ========== Context ==========

QString AgentController::buildContext() {
    QString ctx = m_systemPrompt;
    Project* proj = ProjectManager::instance().currentProject();
    if (proj) {
        ctx += QString("\n\n## Current State\n- Project: %1\n- Modules (%2): ")
                   .arg(proj->name())
                   .arg(proj->modules().size());
        const QList<ModuleInstance> modules = proj->modules();
        QStringList modNames;
        const int previewCount =
            modules.size() >= flowSummaryThreshold() ? qMin(flowSummaryPreviewCount(), modules.size()) : modules.size();
        for (int i = 0; i < previewCount; ++i) {
            const ModuleInstance& m = modules.at(i);
            modNames.append(QString("%1(id=%2)").arg(m.moduleId).arg(m.id));
        }
        ctx += modNames.join(", ");
        if (previewCount < modules.size())
            ctx += QString(" (+%1 more; call get_flow_state for the full list)").arg(modules.size() - previewCount);
        ctx += QString("\n- Connections: %1\n- RunEngine: %2\n")
                   .arg(proj->connections().size())
                   .arg(RunEngine::instance().isRunning() ? "Running" : "Idle");
    } else {
        ctx += "\n\n## Current State\n- No project opened.\n";
    }
    if (m_llmClient && !m_llmClient->supportsToolCalling()) {
        ctx += "\n## Tool Availability\nTool calling is disabled for this request. Do not claim to inspect or change "
               "the project, run a workflow, or access external devices. Answer from the supplied conversation and "
               "context only, and state clearly when the request requires enabling tools.\n";
    }
    QList<GuiEvent> recent = m_observer->recentEvents(5);
    if (!recent.isEmpty()) {
        ctx += "\n## Recent Events\n";
        for (const GuiEvent& e : recent) {
            ctx += QString("[%1] %2").arg(e.timestamp.toString("hh:mm:ss")).arg(e.typeString());
            if (e.type == GuiEventType::RunFinished && !e.details.value(QStringLiteral("success")).toBool()) {
                for (const QString& key :
                     {QStringLiteral("moduleId"), QStringLiteral("port"), QStringLiteral("errorCode"),
                      QStringLiteral("error"), QStringLiteral("diagnostics")}) {
                    const QString value = e.details.value(key).toVariant().toString().left(256);
                    if (!value.isEmpty())
                        ctx += QStringLiteral(" %1=%2").arg(key, value);
                }
            }
            ctx += QLatin1Char('\n');
        }
    }
    constexpr int kMaxContextChars = 16384;
    const QString truncationMarker = QStringLiteral("…[context truncated]");
    if (ctx.size() > kMaxContextChars) {
        ctx.truncate(kMaxContextChars - truncationMarker.size());
        ctx += truncationMarker;
    }
    return ctx;
}

// ========== User Input ==========

void AgentController::sendUserMessage(const QString& message) {
    if (!m_initialized) {
        emit llmErrorOccurred("Agent not initialized");
        return;
    }
    if (!m_llmClient) {
        emit llmErrorOccurred("LLM client not configured");
        return;
    }
    if (!tryTransitionTo(AgentState::Idle, AgentState::Thinking)) {
        emit llmResponseReceived("Agent is busy processing a previous request. Please wait.", {});
        return;
    }
    AgentMessage m;
    m.role = "user";
    m.content = message;
    m_conversationHistory.append(m);
    trimHistoryIfNeeded();
    m_agentTurnCount = 0;
    m_parameterCorrectionRetries = 0;
    m_parameterFailureSignatures.clear();
    m_turnTimer.start();
    ++m_turnGeneration;
    m_visionRetryDone = false;
    m_suppressNextLlmError = false;
    m_lastErrorCategory.clear();
    sendPreparedContext();
}

void AgentController::sendUserMessageWithImages(const QString& message, const QList<QPixmap>& images) {
    // 批3 复核五轮（P2-4）：附件上限（与 AgentChatPanel::kMaxImageAttachments
    // 同一契约，测试断言两者相等）——参数校验先于状态/客户端校验，超限在
    // 任何控制器状态下都得到明确反馈；UI 侧另有源头限额
    if (images.size() > kMaxImageAttachments) {
        emit llmErrorOccurred(QString("Too many image attachments (maximum %1)").arg(kMaxImageAttachments));
        return;
    }
    if (!m_initialized) {
        emit llmErrorOccurred("Agent not initialized");
        return;
    }
    if (!m_llmClient) {
        emit llmErrorOccurred("LLM client not configured");
        return;
    }
    if (!m_llmClient->supportsImageInput()) {
        emit llmErrorOccurred("The configured model does not support image input");
        return;
    }
    if (images.size() > kMaxImageAttachments) {
        emit llmErrorOccurred(QString("Too many image attachments (maximum %1)").arg(kMaxImageAttachments));
        return;
    }
    if (!tryTransitionTo(AgentState::Idle, AgentState::Thinking)) {
        emit llmResponseReceived("Agent is busy processing a previous request. Please wait.", {});
        return;
    }

    AgentMessage msg;
    msg.role = "user";
    msg.content = message.isEmpty() ? QStringLiteral("Analyze the attached image.") : message;
    qint64 totalBytes = 0;
    for (const QPixmap& image : images) {
        if (image.isNull())
            continue;

        QByteArray data;
        QBuffer buffer(&data);
        if (buffer.open(QIODevice::WriteOnly) && image.save(&buffer, "PNG")) {
            totalBytes += data.size();
            if (totalBytes > kMaxImageAttachmentBytes) {
                transitionTo(AgentState::Idle);
                emit llmErrorOccurred("Image attachments exceed the 8 MB request limit");
                return;
            }
            msg.images.append({data, QStringLiteral("image/png"), QString()});
        }
    }
    if (msg.images.isEmpty()) {
        transitionTo(AgentState::Idle);
        emit llmErrorOccurred("No valid image attachment");
        return;
    }

    m_conversationHistory.append(msg);
    trimHistoryIfNeeded();
    m_agentTurnCount = 0;
    m_parameterCorrectionRetries = 0;
    m_parameterFailureSignatures.clear();
    m_turnTimer.start();
    ++m_turnGeneration;
    m_visionRetryDone = false;
    m_suppressNextLlmError = false;
    m_lastErrorCategory.clear();
    sendPreparedContext();
}

bool AgentController::cancelCurrentRequest() {
    const AgentState current = state();
    if (current == AgentState::Thinking && m_llmClient) {
        m_llmClient->cancelRequest();
        m_activeLLMRequestId.clear();
        ++m_waitGeneration;
        m_parameterCorrectionRetries = 0;
        m_parameterFailureSignatures.clear();
        transitionTo(AgentState::Idle);
        emit llmResponseReceived(QStringLiteral("已取消当前 Agent 请求。"), {});
        return true;
    }
    if (current == AgentState::Executing && !m_pendingQueries.isEmpty()) {
        ++m_waitGeneration;
        cancelPendingQueries(QStringLiteral("agent_request_cancelled"));
        m_activeLLMRequestId.clear();
        m_parameterCorrectionRetries = 0;
        m_parameterFailureSignatures.clear();
        transitionTo(AgentState::Idle);
        emit llmResponseReceived(QStringLiteral("已取消 Agent 的等待。已启动的工作流会继续运行。"), {});
        return true;
    }
    return false;
}

void AgentController::endTurnWithReason(const QString& responseText, const QString& errorText,
                                        bool suppressClientError) {
    if (state() == AgentState::Idle)
        return;
    const bool chatConfirmation = state() == AgentState::Confirming &&
                                  (m_dispatchQueued ? m_queuedContinueAfterPending : m_continueAfterPendingTools);
    if (chatConfirmation) {
        QJsonArray calls = m_pendingToolCalls;
        if (calls.isEmpty() && !m_conversationHistory.isEmpty() &&
            m_conversationHistory.constLast().role == QLatin1String("assistant"))
            calls = m_conversationHistory.constLast().toolCalls;
        appendToolResultsForCalls(calls, QJsonObject{{QStringLiteral("error"), QStringLiteral("User cancelled")},
                                                     {QStringLiteral("errorCode"), QStringLiteral("USER_CANCELLED")},
                                                     {QStringLiteral("retryable"), false}});
    }
    ++m_turnGeneration;
    ++m_waitGeneration;
    m_pendingToolCalls = QJsonArray();
    m_continueAfterPendingTools = true;
    m_dispatchQueued = false;
    m_activeLLMRequestId.clear();
    m_suppressNextLlmError = suppressClientError;
    cancelPendingQueries(QStringLiteral("turn_ended"));
    flushStreamPending();
    if (m_llmClient)
        m_llmClient->abortRequest();
    if (m_actor)
        m_actor->abortRunningTool();
    transitionTo(AgentState::Idle);
    if (m_streamActive) {
        m_streamActive = false;
        emit agentStreamAborted();
    }
    emit llmResponseReceived(responseText, {});
    if (!errorText.isEmpty()) {
        m_lastErrorCategory = llmErrorCategoryName(LLMErrorCategory::Timeout);
        emit llmErrorOccurred(errorText);
    }
    m_turnTimer.invalidate();
    emit agentTurnAborted();
}

int AgentController::turnDeadlineMs() const {
    int configured = ConfigManager::instance().isInitialized()
                         ? ConfigManager::instance().groupInt("agent", "turnDeadlineMs", 600000)
                         : 600000;
#ifdef DEEPLUX_BUILD_TESTS
    if (m_turnDeadlineConfigOverride >= 0)
        configured = m_turnDeadlineConfigOverride;
#endif
    return qBound(10000, configured, 3600000);
}

#ifdef DEEPLUX_BUILD_TESTS
void AgentController::setTurnDeadlineMsForTest(int ms) {
    m_turnDeadlineOverride = ms;
}

void AgentController::setTurnDeadlineConfigForTest(int ms) {
    m_turnDeadlineConfigOverride = ms;
}
#endif

bool AgentController::turnDeadlineExceeded() const {
    if (!m_turnTimer.isValid())
        return false;
    int deadline = turnDeadlineMs();
#ifdef DEEPLUX_BUILD_TESTS
    if (m_turnDeadlineOverride >= 0)
        deadline = m_turnDeadlineOverride;
#endif
    return deadline > 0 && m_turnTimer.elapsed() >= deadline;
}

// ========== LLM Response ==========

void AgentController::abortCurrentTurn() {
    const AgentState previous = state();
    if (previous == AgentState::Idle)
        return;
    ++m_turnGeneration;
    ++m_waitGeneration;
    cancelPendingQueries(QStringLiteral("user_cancelled"));
    if (m_llmClient && !m_activeLLMRequestId.isEmpty())
        m_llmClient->cancelRequest();
    m_activeLLMRequestId.clear();
    if (m_actor)
        m_actor->abortRunningTool();
    if (m_streamActive) {
        m_streamActive = false;
        emit agentStreamAborted();
    }
    if (previous == AgentState::Confirming) {
        if (m_dispatchQueued)
            endTurnWithReason(QStringLiteral("Stopped by user."), {}, true);
        else
            rejectPendingTools(m_pendingConfirmationId);
    } else {
        if (previous == AgentState::Executing && !m_pendingToolCalls.isEmpty() && m_continueAfterPendingTools)
            appendToolResultsForCalls(
                m_pendingToolCalls,
                QJsonObject{{QStringLiteral("errorCode"), QStringLiteral("USER_CANCELLED")},
                            {QStringLiteral("error"), QStringLiteral("Tool execution cancelled by user")},
                            {QStringLiteral("retryable"), false}});
        m_pendingToolCalls = QJsonArray();
        m_pendingFileTargetPaths = QJsonObject();
        m_pendingFileTargetsCaptured = false;
        transitionTo(AgentState::Idle);
        if (previous == AgentState::Thinking)
            emit llmResponseReceived(QStringLiteral("Stopped by user."), {});
    }
    emit agentTurnAborted();
}

void AgentController::flushStreamPending() {
    if (m_streamFlushTimer)
        m_streamFlushTimer->stop();
    if (!m_pendingContent.isEmpty()) {
        const QString text = m_pendingContent;
        m_pendingContent.clear();
        emit agentStreamContentDelta(text);
    }
    if (!m_pendingReasoning.isEmpty()) {
        const QString text = m_pendingReasoning;
        m_pendingReasoning.clear();
        emit agentStreamReasoningDelta(text);
    }
}

void AgentController::resetStreamBuffer() {
    if (m_streamFlushTimer)
        m_streamFlushTimer->stop();
    m_pendingContent.clear();
    m_pendingReasoning.clear();
    m_streamActive = false;
}

void AgentController::onStreamStarted() {
    m_streamActive = true;
    m_pendingContent.clear();
    m_pendingReasoning.clear();
    emit agentStreamStarted();
}

void AgentController::onStreamContentDelta(const QString& text) {
    if (text.isEmpty())
        return;
    m_pendingContent += text;
    if (m_streamFlushTimer && !m_streamFlushTimer->isActive())
        m_streamFlushTimer->start();
}

void AgentController::onStreamReasoningDelta(const QString& text) {
    if (text.isEmpty())
        return;
    m_pendingReasoning += text;
    if (m_streamFlushTimer && !m_streamFlushTimer->isActive())
        m_streamFlushTimer->start();
}

void AgentController::onStreamFinished() {
    const QString reasoning = m_pendingReasoning;
    flushStreamPending();
    if (!m_streamActive)
        return;
    m_streamActive = false;
    m_lastResponseReasoning = reasoning;
    emit agentStreamFinished();
}

void AgentController::onStreamFailed() {
    flushStreamPending();
    m_streamActive = false;
}

void AgentController::onStreamFallback(const QString& reason) {
    flushStreamPending();
    m_streamActive = false;
    Logger::instance().addLog(QStringLiteral("[AgentStream] fallback: %1").arg(reason), LogLevel::Info, "Agent");
    AgentActionLogEntry entry;
    entry.timestamp = QDateTime::currentDateTime();
    entry.actor = QStringLiteral("System");
    entry.action = QStringLiteral("LLM stream fallback");
    entry.params = reason;
    entry.result = QStringLiteral("success");
    entry.undoable = false;
    emit actionLogEntryAdded(entry);
    emit agentStreamFallback(reason);
}

void AgentController::onLLMErrorClassified(const LLMErrorInfo& info) {
    m_lastErrorCategory = llmErrorCategoryName(info.category);
}

void AgentController::onLLMErrorClassifiedForRequest(const QString& requestId, const LLMErrorInfo& info) {
    if (!requestId.isEmpty() && requestId == m_activeLLMRequestId)
        onLLMErrorClassified(info);
}

void AgentController::onLLMError(const QString& error) {
    m_activeLLMRequestId.clear();
    m_parameterCorrectionRetries = 0;
    m_parameterFailureSignatures.clear();
    m_pendingToolCalls = QJsonArray();
    m_pendingFileTargetPaths = QJsonObject();
    m_pendingFileTargetsCaptured = false;
    cancelPendingQueries(QStringLiteral("llm_error"));
    ++m_waitGeneration;
    transitionTo(AgentState::Idle);
    emit llmErrorOccurred(error);
    m_lastErrorCategory.clear();
    m_turnTimer.invalidate();
}

void AgentController::onLLMRequestFailed(const QString& requestId, const QString& error) {
    if (requestId.isEmpty() || requestId != m_activeLLMRequestId)
        return;
    onLLMError(error);
}

QString AgentController::defaultSystemPrompt() {
    return QString(
        "You are DeepLux Agent, an AI assistant embedded in DeepLux Vision "
        "(an industrial machine vision software).\n\n"
        "Your tool-enabled capabilities:\n"
        "- Create and manage vision inspection projects\n"
        "- Add/remove/configure image processing modules\n"
        "- Connect modules into execution flows, run flows, interpret results, and inspect the viewport with "
        "capture_viewport_image\n\n"
        "Knowledge Base: When tools are available, use read_documentation(topic) to learn about modules and "
        "workflows.\n"
        "Topics: module names, 'workflow', 'params', 'all'.\n\n"
        "Critical rules:\n"
        "1. When tools are available, if get_flow_state returns \"No project opened\", you MUST call "
        "create_project first.\n"
        "   Never call get_flow_state again without creating a project — it will keep returning the same error.\n"
        "2. When tools are available, use them for actions and facts that require current application state; never "
        "describe pseudo-code as if it had been executed.\n"
        "3. When you have completed all the user's requests, respond in plain text (no more tool calls).\n"
        "4. If the user only asked a question or gave a simple instruction that is already fulfilled, do NOT call "
        "additional tools just to verify — respond directly.\n"
        "5. When tools are available, use read_documentation when unsure about module parameters.\n"
        "6. After editing a flow, call validate_workflow before running. Do not call validate_flow on an edited "
        "project: it only checks an already-synchronized runtime and can return ENGINE_OUT_OF_SYNC. If "
        "validate_flow returns that error, continue with validate_workflow without repeating prior edits. If "
        "validate_workflow returns ok=false, fix the reported issues instead of running.\n"
        "7. run_flow wait defaults to true for a single run; use wait=false to return immediately with runId, then "
        "wait_for_run for completion. Cycle mode always returns immediately.\n"
        "   After a run, use get_node_runtime_outputs or get_execution_logs to inspect per-node results and "
        "diagnostics before explaining failures.\n"
        "   At most 2 tool images are attached per turn.\n"
        "8. When tools are available, for quick measurement, list viewports and begin one exact request. Explain its "
        "listed manual pick/drag "
        "steps and then wait for the user; query only after the user reports the picks are done. Use the same "
        "requestId, cancel only when asked, and never claim a numeric result that the status tool does not return.\n"
        "9. When tools are available and a tool returns INVALID_PARAM or MISSING_PARAM, correct the parameters using "
        "its schema and error "
        "details. Never repeat an unchanged failing call; permission denials, user rejections, and uncertain side "
        "effects are final and must not be retried. The controller allows at most three parameter corrections.\n"
        "10. Be concise. Industrial users prefer direct answers.\n");
}

} // namespace DeepLux

#pragma once

#include "ILLMClient.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace DeepLux {

class Project;

/**
 * @brief Agent 会话持久化与工程级检查点存储
 *
 * 按工程（filePath 或 projectId）将对话消息、工具规划步骤与轻量 .dproj 快照
 * 保存在 <AppData>/agent_sessions/ 下；自动遵循 DEEPLUX_APP_DATA_DIR 测试隔离。
 */
// 会话持久化只落盘消息文本与 imageRefs（附件的描述文本），不持久化附件图片本体
// （AgentImageAttachment::data）——会话恢复后附件图片按缺失处理。
class AgentSessionStore {
public:
    struct SessionData {
        QString sessionId;
        QString projectKey;
        QList<AgentMessage> messages;
        QJsonArray planSteps;
        qint64 promptTokens = 0;
        qint64 cachedTokens = 0;
        qint64 completionTokens = 0;
    };

    struct CheckpointInfo {
        QString id;
        QString label;
        QString timestamp;
        int moduleCount = 0;
        int connectionCount = 0;
    };

    // 历史会话列表条目（来源：<scopeKey>/session.json 与 <scopeKey>/sessions/*.json）。
    struct SessionSummary {
        QString sessionId;
        QString title;
        QString updatedAt;
        int messageCount = 0;
        qint64 promptTokens = 0;
    };

    // 每个 scopeKey 下保留的多会话归档上限；输入历史默认保留条数。
    static constexpr int kMaxSavedSessionsPerScope = 50;
    static constexpr int kDefaultMaxInputHistory = 100;

    static QString sessionDirectory();
    static QString projectKeyFor(const Project* project);

    // scopeKey 辅助：工程级 key（projectKeyFor）；未保存 .dproj 且 allowGlobalFallback 时
    // 回退到工作区级 "_workspace"。自动保存/自动恢复仍只作用于已保存工程（不走回退）。
    static QString workspaceScopeKey();
    static QString scopeKeyFor(const Project* project, bool allowGlobalFallback = false);

    static bool saveSession(const Project* project, const SessionData& session);
    static bool loadSession(const Project* project, SessionData* outSession);

    // 按 scopeKey 的会话持久化：saveSessionForKey 额外把非空会话归档到 sessions/<id>.json
    // （每 scopeKey 最多保留 kMaxSavedSessionsPerScope 份）。
    static bool saveSessionForKey(const QString& scopeKey, const SessionData& session);
    static bool loadSessionForKey(const QString& scopeKey, SessionData* outSession);

    // 多会话管理：列表 / 按 id 加载 / 删除。所有 id 均经路径合法性校验（拒绝分隔符与 ".."）。
    static QList<SessionSummary> listSessionsForKey(const QString& scopeKey, int maxCount = 20);
    static QList<SessionSummary> listSessions(const Project* project, int maxCount = 20,
                                              bool allowGlobalFallback = false);
    static bool loadSessionByIdForKey(const QString& scopeKey, const QString& sessionId, SessionData* outSession);
    static bool loadSessionById(const Project* project, const QString& sessionId, SessionData* outSession,
                                bool allowGlobalFallback = false);
    static bool deleteSessionForKey(const QString& scopeKey, const QString& sessionId);
    static bool deleteSession(const Project* project, const QString& sessionId, bool allowGlobalFallback = false);

    static QString saveCheckpoint(const QString& label, const Project* project, const QList<AgentMessage>& history);
    static QList<CheckpointInfo> listCheckpoints(const Project* project);
    static bool loadCheckpoint(const Project* project, const QString& checkpointId, QJsonObject* outProjectJson,
                               QList<AgentMessage>* outHistory);

    // 输入历史持久化（<sessionDirectory>/input_history.json，QSaveFile 原子写）。
    static QString inputHistoryFilePath();
    static QStringList loadInputHistory(int maxCount = kDefaultMaxInputHistory);
    static bool saveInputHistory(const QStringList& history, int maxCount = kDefaultMaxInputHistory);
};

} // namespace DeepLux

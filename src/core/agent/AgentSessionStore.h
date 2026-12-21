#pragma once

#include "ILLMClient.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

namespace DeepLux {

class Project;

/**
 * @brief Agent 会话持久化与工程级检查点存储
 *
 * 按工程（filePath 或 projectId）将对话消息、工具规划步骤与轻量 .dproj 快照
 * 保存在 <AppData>/agent_sessions/ 下；自动遵循 DEEPLUX_APP_DATA_DIR 测试隔离。
 */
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

    static QString sessionDirectory();
    static QString projectKeyFor(const Project* project);

    static bool saveSession(const Project* project, const SessionData& session);
    static bool loadSession(const Project* project, SessionData* outSession);

    static QString saveCheckpoint(const QString& label, const Project* project, const QList<AgentMessage>& history);
    static QList<CheckpointInfo> listCheckpoints(const Project* project);
    static bool loadCheckpoint(const Project* project, const QString& checkpointId, QJsonObject* outProjectJson,
                               QList<AgentMessage>* outHistory);
};

} // namespace DeepLux

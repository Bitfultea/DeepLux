#include "AgentSessionStore.h"

#include "model/Project.h"
#include "platform/PathUtils.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>
#include <algorithm>

namespace DeepLux {

namespace {
QJsonObject serializeMessage(const AgentMessage& msg) {
    QJsonObject obj;
    obj.insert(QStringLiteral("role"), msg.role);
    obj.insert(QStringLiteral("content"), msg.content);
    if (!msg.toolCalls.isEmpty())
        obj.insert(QStringLiteral("toolCalls"), msg.toolCalls);
    if (!msg.toolCallId.isEmpty())
        obj.insert(QStringLiteral("toolCallId"), msg.toolCallId);
    if (!msg.reasoningContent.isEmpty())
        obj.insert(QStringLiteral("reasoningContent"), msg.reasoningContent);
    if (msg.internalAutoInjected)
        obj.insert(QStringLiteral("internalAutoInjected"), true);
    if (!msg.images.isEmpty()) {
        QStringList refs;
        for (const AgentImageAttachment& img : msg.images) {
            if (!img.description.isEmpty())
                refs.append(img.description);
        }
        if (!refs.isEmpty())
            obj.insert(QStringLiteral("imageRefs"), QJsonArray::fromStringList(refs));
    }
    return obj;
}

AgentMessage deserializeMessage(const QJsonObject& obj) {
    AgentMessage msg;
    msg.role = obj.value(QStringLiteral("role")).toString();
    msg.content = obj.value(QStringLiteral("content")).toString();
    msg.toolCalls = obj.value(QStringLiteral("toolCalls")).toArray();
    msg.toolCallId = obj.value(QStringLiteral("toolCallId")).toString();
    msg.reasoningContent = obj.value(QStringLiteral("reasoningContent")).toString();
    msg.internalAutoInjected = obj.value(QStringLiteral("internalAutoInjected")).toBool();
    return msg;
}

QJsonObject readJsonFile(const QString& path, bool* ok = nullptr) {
    if (ok)
        *ok = false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    if (ok)
        *ok = true;
    return doc.object();
}

bool writeJsonFile(const QString& path, const QJsonObject& obj) {
    const QFileInfo info(path);
    QDir().mkpath(info.absolutePath());
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

QList<AgentMessage> deserializeMessages(const QJsonArray& arr) {
    QList<AgentMessage> messages;
    for (const QJsonValue& val : arr)
        messages.append(deserializeMessage(val.toObject()));
    return messages;
}

// id 可安全用作路径片段：非空、不含路径分隔符 / 遍历段 ".." / 空字符，且长度受限。
bool isValidId(const QString& id) {
    if (id.isEmpty() || id.size() > 128 || id == QLatin1String("."))
        return false;
    if (id.contains(QLatin1Char('/')) || id.contains(QLatin1Char('\\')) || id.contains(QStringLiteral("..")) ||
        id.contains(QLatin1Char('\0')))
        return false;
    return true;
}

// 会话标题：第一条「真实」user 消息（排除内部自动注入）的首个非空行，截断至 60 字符。
QString deriveSessionTitle(const QList<AgentMessage>& messages) {
    for (const AgentMessage& msg : messages) {
        if (msg.role != QLatin1String("user") || msg.internalAutoInjected)
            continue;
        const QString content = msg.content.trimmed();
        if (content.isEmpty())
            continue;
        const QStringList lines = content.split(QLatin1Char('\n'));
        for (const QString& line : lines) {
            const QString trimmed = line.trimmed();
            if (trimmed.isEmpty())
                continue;
            return trimmed.size() > 60 ? trimmed.left(60) + QStringLiteral("...") : trimmed;
        }
    }
    return QStringLiteral("未命名会话");
}

// 输入历史归一化：逐项 trim、丢弃空项、合并连续重复；maxCount > 0 时仅保留末尾 maxCount 项
// （列表本身保持旧→新顺序）。
QStringList normalizeInputHistory(const QStringList& history, int maxCount) {
    QStringList result;
    for (const QString& raw : history) {
        const QString item = raw.trimmed();
        if (item.isEmpty())
            continue;
        if (!result.isEmpty() && result.last() == item)
            continue;
        result.append(item);
    }
    if (maxCount > 0 && result.size() > maxCount)
        result = result.mid(result.size() - maxCount);
    return result;
}

// 由会话 JSON 对象填充 SessionData（loadSessionForKey / loadSessionByIdForKey 共用）。
void fillSessionData(const QJsonObject& root, const QString& scopeKey, AgentSessionStore::SessionData* out) {
    AgentSessionStore::SessionData data;
    data.sessionId = root.value(QStringLiteral("sessionId")).toString();
    data.projectKey = scopeKey;
    data.planSteps = root.value(QStringLiteral("planSteps")).toArray();
    data.promptTokens = static_cast<qint64>(root.value(QStringLiteral("promptTokens")).toDouble());
    data.cachedTokens = static_cast<qint64>(root.value(QStringLiteral("cachedTokens")).toDouble());
    data.completionTokens = static_cast<qint64>(root.value(QStringLiteral("completionTokens")).toDouble());
    data.messages = deserializeMessages(root.value(QStringLiteral("messages")).toArray());
    *out = std::move(data);
}

// 仅保留 <scopeKey>/sessions/ 下最新的 maxArchives 份归档（按 updatedAt 降序，缺失时回退文件
// mtime），删除更旧的。调用方须保证 scopeKey 已通过 isValidId 校验。
void pruneOldSessionArchives(const QString& scopeKey, int maxArchives) {
    if (maxArchives <= 0)
        return;
    const QDir sessionsDir(
        QDir(QDir(AgentSessionStore::sessionDirectory()).filePath(scopeKey)).filePath(QStringLiteral("sessions")));
    if (!sessionsDir.exists())
        return;
    const QFileInfoList files = sessionsDir.entryInfoList({QStringLiteral("*.json")}, QDir::Files);
    if (files.size() <= maxArchives)
        return;

    struct ArchiveEntry {
        QString path;
        QString sortKey; // ISO-8601 UTC：优先 updatedAt，缺失/不可解析时回退文件 mtime
    };
    QList<ArchiveEntry> entries;
    entries.reserve(files.size());
    for (const QFileInfo& fi : files) {
        ArchiveEntry entry;
        entry.path = fi.absoluteFilePath();
        bool ok = false;
        const QJsonObject obj = readJsonFile(entry.path, &ok);
        const QString updatedAt = ok ? obj.value(QStringLiteral("updatedAt")).toString() : QString();
        entry.sortKey = updatedAt.isEmpty()
                            ? QDateTime::fromMSecsSinceEpoch(fi.lastModified().toMSecsSinceEpoch(), Qt::UTC)
                                  .toString(Qt::ISODateWithMs)
                            : updatedAt;
        entries.append(std::move(entry));
    }
    std::sort(entries.begin(), entries.end(),
              [](const ArchiveEntry& a, const ArchiveEntry& b) { return a.sortKey > b.sortKey; });
    for (int i = maxArchives; i < static_cast<int>(entries.size()); ++i)
        QFile::remove(entries.at(i).path);
}

// 会话摘要构造：sessionId 缺失时用 fallbackSessionId（归档文件名 / "latest"）；
// title 缺失时从 messages 推导；messageCount 缺失/非法时回退 messages.size()。
AgentSessionStore::SessionSummary makeSessionSummary(const QJsonObject& obj, const QString& fallbackSessionId) {
    AgentSessionStore::SessionSummary summary;
    summary.sessionId = obj.value(QStringLiteral("sessionId")).toString();
    if (summary.sessionId.isEmpty())
        summary.sessionId = fallbackSessionId;
    summary.updatedAt = obj.value(QStringLiteral("updatedAt")).toString();
    summary.promptTokens = static_cast<qint64>(obj.value(QStringLiteral("promptTokens")).toDouble());
    const QList<AgentMessage> messages = deserializeMessages(obj.value(QStringLiteral("messages")).toArray());
    summary.title = obj.value(QStringLiteral("title")).toString();
    if (summary.title.isEmpty())
        summary.title = deriveSessionTitle(messages);
    summary.messageCount = obj.value(QStringLiteral("messageCount")).toInt();
    if (summary.messageCount <= 0)
        summary.messageCount = static_cast<int>(messages.size());
    return summary;
}

// 按 sessionId 去重插入摘要：已存在时仅当新条目 updatedAt 更新才替换（ISO-8601 UTC 字符串可直接
// 字典序比较）。
void insertSummaryDeduplicated(QList<AgentSessionStore::SessionSummary>* summaries, QHash<QString, int>* indexById,
                               const AgentSessionStore::SessionSummary& summary) {
    const auto it = indexById->constFind(summary.sessionId);
    if (it == indexById->constEnd()) {
        indexById->insert(summary.sessionId, static_cast<int>(summaries->size()));
        summaries->append(summary);
        return;
    }
    const int idx = it.value();
    if (summary.updatedAt > summaries->at(idx).updatedAt)
        (*summaries)[idx] = summary;
}
} // namespace

QString AgentSessionStore::sessionDirectory() {
    return QDir(PathUtils::appDataPath()).filePath(QStringLiteral("agent_sessions"));
}

QString AgentSessionStore::projectKeyFor(const Project* project) {
    if (!project)
        return {};
    const QString basis =
        project->filePath().trimmed().isEmpty()
            ? QStringLiteral("id:%1").arg(project->id())
            : QStringLiteral("path:%1").arg(QFileInfo(project->filePath()).canonicalFilePath().isEmpty()
                                                ? project->filePath()
                                                : QFileInfo(project->filePath()).canonicalFilePath());
    const QByteArray hash = QCryptographicHash::hash(basis.toUtf8(), QCryptographicHash::Sha1).toHex();
    return QString::fromLatin1(hash.left(16));
}

QString AgentSessionStore::workspaceScopeKey() {
    return QStringLiteral("_workspace");
}

QString AgentSessionStore::scopeKeyFor(const Project* project, bool allowGlobalFallback) {
    if (project && !project->filePath().trimmed().isEmpty())
        return projectKeyFor(project);
    if (allowGlobalFallback)
        return workspaceScopeKey();
    return {};
}

bool AgentSessionStore::saveSession(const Project* project, const SessionData& session) {
    return saveSessionForKey(projectKeyFor(project), session);
}

bool AgentSessionStore::loadSession(const Project* project, SessionData* outSession) {
    return loadSessionForKey(projectKeyFor(project), outSession);
}

bool AgentSessionStore::saveSessionForKey(const QString& scopeKey, const SessionData& session) {
    if (!isValidId(scopeKey))
        return false;

    // 有效会话 id：优先沿用调用方 id（trim 后仍需通过合法性校验），否则生成无括号 UUID。
    const QString trimmedId = session.sessionId.trimmed();
    const QString effectiveSessionId =
        isValidId(trimmedId) ? trimmedId : QUuid::createUuid().toString(QUuid::WithoutBraces);

    QJsonArray msgs;
    for (const AgentMessage& msg : session.messages)
        msgs.append(serializeMessage(msg));

    const QJsonObject root{{QStringLiteral("version"), 1},
                           {QStringLiteral("sessionId"), effectiveSessionId},
                           {QStringLiteral("projectKey"), scopeKey},
                           {QStringLiteral("title"), deriveSessionTitle(session.messages)},
                           {QStringLiteral("updatedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
                           {QStringLiteral("messageCount"), static_cast<int>(session.messages.size())},
                           {QStringLiteral("promptTokens"), static_cast<double>(session.promptTokens)},
                           {QStringLiteral("cachedTokens"), static_cast<double>(session.cachedTokens)},
                           {QStringLiteral("completionTokens"), static_cast<double>(session.completionTokens)},
                           {QStringLiteral("planSteps"), session.planSteps},
                           {QStringLiteral("messages"), msgs}};

    const QDir scopeDir(QDir(sessionDirectory()).filePath(scopeKey));
    if (!writeJsonFile(scopeDir.filePath(QStringLiteral("session.json")), root))
        return false;

    // 非空会话额外写入多会话归档并裁剪超量旧档；空会话只刷新活动 session.json。
    if (!session.messages.isEmpty()) {
        const QString archivePath = scopeDir.filePath(QStringLiteral("sessions/%1.json").arg(effectiveSessionId));
        if (!writeJsonFile(archivePath, root))
            return false;
        pruneOldSessionArchives(scopeKey, kMaxSavedSessionsPerScope);
    }
    return true;
}

bool AgentSessionStore::loadSessionForKey(const QString& scopeKey, SessionData* outSession) {
    if (!outSession || !isValidId(scopeKey))
        return false;

    const QString path = QDir(sessionDirectory()).filePath(QStringLiteral("%1/session.json").arg(scopeKey));
    bool ok = false;
    const QJsonObject root = readJsonFile(path, &ok);
    if (!ok)
        return false;

    fillSessionData(root, scopeKey, outSession);
    return true;
}

QList<AgentSessionStore::SessionSummary> AgentSessionStore::listSessionsForKey(const QString& scopeKey, int maxCount) {
    QList<SessionSummary> result;
    if (!isValidId(scopeKey) || maxCount <= 0)
        return result;

    const QDir scopeDir(QDir(sessionDirectory()).filePath(scopeKey));
    QHash<QString, int> indexById; // sessionId -> result 下标（去重，保留 updatedAt 较新者）

    // 1) 多会话归档 sessions/*.json（文件名即会话 id 的回退来源）。
    const QDir sessionsDir(scopeDir.filePath(QStringLiteral("sessions")));
    if (sessionsDir.exists()) {
        const QFileInfoList files = sessionsDir.entryInfoList({QStringLiteral("*.json")}, QDir::Files);
        for (const QFileInfo& fi : files) {
            bool ok = false;
            const QJsonObject obj = readJsonFile(fi.absoluteFilePath(), &ok);
            if (!ok)
                continue;
            insertSummaryDeduplicated(&result, &indexById, makeSessionSummary(obj, fi.baseName()));
        }
    }

    // 2) 兼容旧版单会话 session.json：仅当消息非空时纳入；空 sessionId 以 "latest" 别名呈现。
    bool ok = false;
    const QJsonObject active = readJsonFile(scopeDir.filePath(QStringLiteral("session.json")), &ok);
    if (ok && !active.value(QStringLiteral("messages")).toArray().isEmpty())
        insertSummaryDeduplicated(&result, &indexById, makeSessionSummary(active, QStringLiteral("latest")));

    // ISO-8601 UTC 时间戳可直接按字符串字典序降序排列；截断到 maxCount。
    std::stable_sort(result.begin(), result.end(),
                     [](const SessionSummary& a, const SessionSummary& b) { return a.updatedAt > b.updatedAt; });
    if (result.size() > maxCount)
        result = result.mid(0, maxCount);
    return result;
}

QList<AgentSessionStore::SessionSummary> AgentSessionStore::listSessions(const Project* project, int maxCount,
                                                                         bool allowGlobalFallback) {
    return listSessionsForKey(scopeKeyFor(project, allowGlobalFallback), maxCount);
}

bool AgentSessionStore::loadSessionByIdForKey(const QString& scopeKey, const QString& sessionId,
                                              SessionData* outSession) {
    if (!outSession || !isValidId(scopeKey) || !isValidId(sessionId))
        return false;

    const QDir scopeDir(QDir(sessionDirectory()).filePath(scopeKey));

    // 1) 优先按 id 读取归档文件。
    bool ok = false;
    const QJsonObject archive = readJsonFile(scopeDir.filePath(QStringLiteral("sessions/%1.json").arg(sessionId)), &ok);
    if (ok) {
        fillSessionData(archive, scopeKey, outSession);
        return true;
    }

    // 2) 回退活动 session.json：sessionId 匹配，或旧版空 id 以 "latest" 别名匹配。
    const QJsonObject active = readJsonFile(scopeDir.filePath(QStringLiteral("session.json")), &ok);
    if (ok) {
        const QString storedId = active.value(QStringLiteral("sessionId")).toString();
        const bool matches = storedId == sessionId || (storedId.isEmpty() && sessionId == QLatin1String("latest"));
        if (matches) {
            fillSessionData(active, scopeKey, outSession);
            return true;
        }
    }
    return false;
}

bool AgentSessionStore::loadSessionById(const Project* project, const QString& sessionId, SessionData* outSession,
                                        bool allowGlobalFallback) {
    return loadSessionByIdForKey(scopeKeyFor(project, allowGlobalFallback), sessionId, outSession);
}

bool AgentSessionStore::deleteSessionForKey(const QString& scopeKey, const QString& sessionId) {
    if (!isValidId(scopeKey) || !isValidId(sessionId))
        return false;

    const QDir scopeDir(QDir(sessionDirectory()).filePath(scopeKey));
    bool removed = false;

    const QString archivePath = scopeDir.filePath(QStringLiteral("sessions/%1.json").arg(sessionId));
    if (QFile::exists(archivePath) && QFile::remove(archivePath))
        removed = true;

    // 活动 session.json 若正是该会话（或旧版空 id 的 "latest" 别名），一并删除。
    bool ok = false;
    const QJsonObject active = readJsonFile(scopeDir.filePath(QStringLiteral("session.json")), &ok);
    if (ok) {
        const QString storedId = active.value(QStringLiteral("sessionId")).toString();
        const bool matches = storedId == sessionId || (storedId.isEmpty() && sessionId == QLatin1String("latest"));
        if (matches && QFile::remove(scopeDir.filePath(QStringLiteral("session.json"))))
            removed = true;
    }
    return removed;
}

bool AgentSessionStore::deleteSession(const Project* project, const QString& sessionId, bool allowGlobalFallback) {
    return deleteSessionForKey(scopeKeyFor(project, allowGlobalFallback), sessionId);
}

QString AgentSessionStore::inputHistoryFilePath() {
    return QDir(sessionDirectory()).filePath(QStringLiteral("input_history.json"));
}

QStringList AgentSessionStore::loadInputHistory(int maxCount) {
    QFile file(inputHistoryFilePath());
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};

    QStringList raw;
    for (const QJsonValue& val : doc.object().value(QStringLiteral("items")).toArray())
        raw.append(val.toString());
    return normalizeInputHistory(raw, maxCount);
}

bool AgentSessionStore::saveInputHistory(const QStringList& history, int maxCount) {
    const QStringList normalized = normalizeInputHistory(history, maxCount);
    QJsonArray items;
    for (const QString& item : normalized)
        items.append(item);
    const QJsonObject root{{QStringLiteral("version"), 1}, {QStringLiteral("items"), items}};
    return writeJsonFile(inputHistoryFilePath(), root);
}

QString AgentSessionStore::saveCheckpoint(const QString& label, const Project* project,
                                          const QList<AgentMessage>& history) {
    if (!project)
        return {};
    const QString key = projectKeyFor(project);
    if (key.isEmpty())
        return {};

    const QString checkpointId = QStringLiteral("cp_%1_%2")
                                     .arg(QDateTime::currentMSecsSinceEpoch())
                                     .arg(QUuid::createUuid().toString(QUuid::Id128).left(6));
    QJsonArray msgs;
    for (const AgentMessage& msg : history)
        msgs.append(serializeMessage(msg));

    const QJsonObject payload{
        {QStringLiteral("id"), checkpointId},
        {QStringLiteral("label"), label.trimmed().isEmpty() ? QStringLiteral("Checkpoint") : label},
        {QStringLiteral("timestamp"), QDateTime::currentDateTime().toString(Qt::ISODate)},
        {QStringLiteral("moduleCount"), project->modules().size()},
        {QStringLiteral("connectionCount"), project->connections().size()},
        {QStringLiteral("project"), project->toJson()},
        {QStringLiteral("messages"), msgs}};
    const QString path =
        QDir(sessionDirectory()).filePath(QStringLiteral("%1/checkpoints/%2.json").arg(key, checkpointId));
    return writeJsonFile(path, payload) ? checkpointId : QString();
}

QList<AgentSessionStore::CheckpointInfo> AgentSessionStore::listCheckpoints(const Project* project) {
    const QString key = projectKeyFor(project);
    if (key.isEmpty())
        return {};
    const QDir cpDir(QDir(sessionDirectory()).filePath(QStringLiteral("%1/checkpoints").arg(key)));
    if (!cpDir.exists())
        return {};
    const QFileInfoList files = cpDir.entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Time);
    QList<CheckpointInfo> result;
    for (const QFileInfo& fi : files) {
        bool ok = false;
        const QJsonObject obj = readJsonFile(fi.absoluteFilePath(), &ok);
        if (!ok)
            continue;
        CheckpointInfo info;
        info.id = obj.value(QStringLiteral("id")).toString(fi.baseName());
        info.label = obj.value(QStringLiteral("label")).toString();
        info.timestamp = obj.value(QStringLiteral("timestamp")).toString();
        info.moduleCount = obj.value(QStringLiteral("moduleCount")).toInt();
        info.connectionCount = obj.value(QStringLiteral("connectionCount")).toInt();
        result.append(std::move(info));
    }
    return result;
}

bool AgentSessionStore::loadCheckpoint(const Project* project, const QString& checkpointId, QJsonObject* outProjectJson,
                                       QList<AgentMessage>* outHistory) {
    const QString key = projectKeyFor(project);
    if (key.isEmpty() || checkpointId.isEmpty() || checkpointId.contains(QLatin1Char('/')) ||
        checkpointId.contains(QLatin1Char('\\')) || checkpointId.contains(QStringLiteral(".."))) {
        return false;
    }
    const QString path =
        QDir(sessionDirectory()).filePath(QStringLiteral("%1/checkpoints/%2.json").arg(key, checkpointId));
    bool ok = false;
    const QJsonObject obj = readJsonFile(path, &ok);
    if (!ok)
        return false;
    if (outProjectJson)
        *outProjectJson = obj.value(QStringLiteral("project")).toObject();
    if (outHistory) {
        outHistory->clear();
        for (const QJsonValue& val : obj.value(QStringLiteral("messages")).toArray())
            outHistory->append(deserializeMessage(val.toObject()));
    }
    return true;
}

} // namespace DeepLux

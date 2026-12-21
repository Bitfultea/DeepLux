#include "AgentSessionStore.h"

#include "model/Project.h"
#include "platform/PathUtils.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>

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

bool AgentSessionStore::saveSession(const Project* project, const SessionData& session) {
    const QString key = projectKeyFor(project);
    if (key.isEmpty())
        return false;

    QJsonArray msgs;
    for (const AgentMessage& msg : session.messages)
        msgs.append(serializeMessage(msg));

    const QJsonObject root{{QStringLiteral("version"), 1},
                           {QStringLiteral("sessionId"), session.sessionId},
                           {QStringLiteral("projectKey"), key},
                           {QStringLiteral("updatedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                           {QStringLiteral("promptTokens"), static_cast<double>(session.promptTokens)},
                           {QStringLiteral("cachedTokens"), static_cast<double>(session.cachedTokens)},
                           {QStringLiteral("completionTokens"), static_cast<double>(session.completionTokens)},
                           {QStringLiteral("planSteps"), session.planSteps},
                           {QStringLiteral("messages"), msgs}};
    const QString path = QDir(sessionDirectory()).filePath(QStringLiteral("%1/session.json").arg(key));
    return writeJsonFile(path, root);
}

bool AgentSessionStore::loadSession(const Project* project, SessionData* outSession) {
    if (!outSession)
        return false;
    const QString key = projectKeyFor(project);
    if (key.isEmpty())
        return false;

    const QString path = QDir(sessionDirectory()).filePath(QStringLiteral("%1/session.json").arg(key));
    bool ok = false;
    const QJsonObject root = readJsonFile(path, &ok);
    if (!ok)
        return false;

    SessionData data;
    data.sessionId = root.value(QStringLiteral("sessionId")).toString();
    data.projectKey = key;
    data.planSteps = root.value(QStringLiteral("planSteps")).toArray();
    data.promptTokens = static_cast<qint64>(root.value(QStringLiteral("promptTokens")).toDouble());
    data.cachedTokens = static_cast<qint64>(root.value(QStringLiteral("cachedTokens")).toDouble());
    data.completionTokens = static_cast<qint64>(root.value(QStringLiteral("completionTokens")).toDouble());
    for (const QJsonValue& val : root.value(QStringLiteral("messages")).toArray())
        data.messages.append(deserializeMessage(val.toObject()));
    *outSession = std::move(data);
    return true;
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

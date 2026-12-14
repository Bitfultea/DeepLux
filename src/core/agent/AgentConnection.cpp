#include "AgentConnection.h"

#include <QDebug>
#include <QJsonDocument>
#include <QJsonParseError>

namespace DeepLux {

namespace {
// 阶7 Agent 评审修复（P2-5）：入站消息上限——单行 1MB、缓冲 8MB，
// 超限即断开，防止故障/恶意对端以超大数据行耗尽内存
constexpr qint64 kMaxLineBytes = 1 * 1024 * 1024;
constexpr qint64 kMaxBufferBytes = 8 * 1024 * 1024;
} // namespace

void AgentConnection::forceClose() {
    if (m_socket)
        m_socket->abort();
}

AgentConnection::AgentConnection(QLocalSocket* socket, const QString& clientId, QObject* parent)
    : QObject(parent), m_socket(socket), m_clientId(clientId) {
    connect(m_socket, &QLocalSocket::readyRead, this, &AgentConnection::onReadyRead);
    connect(m_socket, &QLocalSocket::disconnected, this, &AgentConnection::onDisconnected);
    connect(m_socket, &QLocalSocket::errorOccurred, this, &AgentConnection::onError);
}

AgentConnection::~AgentConnection() {
    if (m_socket) {
        m_socket->disconnect();
        m_socket->deleteLater();
    }
}

void AgentConnection::send(const QJsonObject& msg) {
    if (!m_socket || m_socket->state() != QLocalSocket::ConnectedState) {
        return;
    }

    QJsonDocument doc(msg);
    QByteArray data = doc.toJson(QJsonDocument::Compact) + "\n";
    m_socket->write(data);
    m_socket->flush();
}

void AgentConnection::onReadyRead() {
    if (!m_socket)
        return;

    // 限制单次读入量，避免恶意/异常客户端发送超大流在上限校验前耗尽内存。
    const qint64 remaining = static_cast<qint64>(kMaxBufferBytes) - m_buffer.size() + 1;
    if (remaining <= 0) {
        qWarning() << "Agent inbound buffer overflow; dropping connection:" << m_clientId;
        m_buffer.clear();
        forceClose();
        return;
    }
    m_buffer.append(m_socket->read(remaining));
    if (m_buffer.size() > kMaxBufferBytes) {
        qWarning() << "Agent inbound buffer overflow; dropping connection:" << m_clientId;
        m_buffer.clear();
        forceClose();
        return;
    }

    // 解析 JSON 行（每行一个 JSON 对象）
    parseBuffer();
}

void AgentConnection::onDisconnected() {
    qDebug() << "Agent connection disconnected:" << m_clientId;
    emit disconnected(m_clientId);
}

void AgentConnection::onError(QLocalSocket::LocalSocketError socketError) {
    Q_UNUSED(socketError);
    qWarning() << "Agent connection error:" << m_socket->errorString();
    emit error(m_socket->errorString());
}

void AgentConnection::parseBuffer() {
    // 按行分割，解析 JSON；若某条消息处理中触发了强制断连（如鉴权失败），立即停止解析后续粘包行。
    while (isConnected() && m_buffer.contains('\n')) {
        int newlineIndex = m_buffer.indexOf('\n');
        if (newlineIndex > kMaxLineBytes) {
            qWarning() << "Agent inbound message exceeds size limit; dropping connection:" << m_clientId;
            m_buffer.clear();
            forceClose();
            return;
        }
        QByteArray line = m_buffer.left(newlineIndex);
        m_buffer = m_buffer.mid(newlineIndex + 1);

        if (line.isEmpty())
            continue;

        QJsonParseError parseError;
        QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);

        if (parseError.error == QJsonParseError::NoError) {
            emit messageReceived(m_clientId, doc.object());
            if (!isConnected()) {
                m_buffer.clear();
                return;
            }
        } else {
            qWarning() << "Failed to parse JSON from agent:" << parseError.errorString();
        }
    }
}

} // namespace DeepLux

#include "platform/PortalBridge.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLocalSocket>
#include <QStringList>

#include <sys/stat.h>
#include <unistd.h>

namespace lerp::shell {

namespace {

constexpr qsizetype kMaxBufferBytes = 1024 * 1024;

QString jsonString(const QJsonValue& value) {
    if (value.isString()) {
        return value.toString();
    }
    if (value.isDouble()) {
        return QString::number(value.toInteger());
    }
    return {};
}

} // namespace

PortalBridge::PortalBridge(QObject* parent)
    : QObject(parent) {
    qRegisterMetaType<ShortcutBinding>();
    qRegisterMetaType<QVector<ShortcutBinding>>();
    connect(&m_server, &QLocalServer::newConnection, this, &PortalBridge::onNewConnection);
}

PortalBridge::~PortalBridge() {
    stop();
}

QString PortalBridge::defaultSocketPath() {
    const QString xdgRuntime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!xdgRuntime.isEmpty()) {
        return xdgRuntime + QStringLiteral("/lerp-globalshortcuts.sock");
    }
    QString cacheHome = qEnvironmentVariable("XDG_CACHE_HOME");
    if (cacheHome.isEmpty()) {
        cacheHome = QDir::homePath() + QStringLiteral("/.cache");
    }
    return cacheHome + QStringLiteral("/lerp/runtime/lerp-globalshortcuts.sock");
}

bool PortalBridge::start(const QString& socketPath) {
    stop();
    m_socketPath = socketPath.isEmpty() ? defaultSocketPath() : socketPath;

    const QFileInfo sockInfo(m_socketPath);
    const QString parentDir = sockInfo.dir().absolutePath();
    if (!parentDir.isEmpty()) {
        if (!QDir().exists(parentDir) && !QDir().mkpath(parentDir)) {
            return false;
        }
        if (parentDir != QLatin1StringView("/tmp") && parentDir != QLatin1StringView("/var/tmp")) {
            struct stat st {};
            const QByteArray dirBytes = parentDir.toUtf8();
            if (::stat(dirBytes.constData(), &st) == 0 && st.st_uid == ::getuid()) {
                ::chmod(dirBytes.constData(), 0700);
            }
        }
    }

    QLocalServer::removeServer(m_socketPath);
    m_server.setSocketOptions(QLocalServer::UserAccessOption);

    if (!m_server.listen(m_socketPath)) {
        return false;
    }

    QFile::setPermissions(m_socketPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

void PortalBridge::stop() {
    const QList<QLocalSocket*> clients = m_buffers.keys();
    m_buffers.clear();
    m_requestSockets.clear();
    m_portalSocket = nullptr;

    for (QLocalSocket* client : clients) {
        if (!client) {
            continue;
        }
        client->disconnect(this);
        client->abort();
        client->deleteLater();
    }

    if (m_server.isListening()) {
        m_server.close();
    }
    if (!m_socketPath.isEmpty()) {
        QLocalServer::removeServer(m_socketPath);
    }
}

bool PortalBridge::sendEvent(const QString& appId, const QString& shortcutId, bool pressed) {
    const QJsonObject obj{
        {QStringLiteral("type"), QStringLiteral("event")},
        {QStringLiteral("appId"), appId},
        {QStringLiteral("shortcutId"), shortcutId},
        {QStringLiteral("pressed"), pressed},
        {QStringLiteral("timestamp"), QDateTime::currentMSecsSinceEpoch()},
    };
    return sendJson(obj, m_portalSocket.data());
}

bool PortalBridge::sendScreenShareResult(const QString& requestId,
                                         bool accepted,
                                         const QString& selection,
                                         bool remember) {
    QLocalSocket* sock = takeRequestSocket(requestId, true);
    const QJsonObject obj{
        {QStringLiteral("type"), QStringLiteral("screencast_result")},
        {QStringLiteral("requestId"), requestId},
        {QStringLiteral("accepted"), accepted},
        {QStringLiteral("selection"), selection},
        {QStringLiteral("remember"), remember},
    };
    return sendJson(obj, sock);
}

bool PortalBridge::sendAppChooserResult(const QString& requestId,
                                        bool accepted,
                                        const QString& appId,
                                        bool remember) {
    QLocalSocket* sock = takeRequestSocket(requestId, true);
    const QJsonObject obj{
        {QStringLiteral("type"), QStringLiteral("appchooser_result")},
        {QStringLiteral("requestId"), requestId},
        {QStringLiteral("accepted"), accepted},
        {QStringLiteral("appId"), appId},
        {QStringLiteral("remember"), remember},
    };
    return sendJson(obj, sock);
}

bool PortalBridge::sendScreenshotResult(const QString& requestId,
                                        bool accepted,
                                        const QString& uri) {
    QLocalSocket* sock = takeRequestSocket(requestId, true);
    const QJsonObject obj{
        {QStringLiteral("type"), QStringLiteral("screenshot_result")},
        {QStringLiteral("requestId"), requestId},
        {QStringLiteral("accepted"), accepted},
        {QStringLiteral("uri"), uri},
    };
    return sendJson(obj, sock);
}

bool PortalBridge::sendPickColorResult(const QString& requestId,
                                       bool accepted,
                                       double r,
                                       double g,
                                       double b) {
    QLocalSocket* sock = takeRequestSocket(requestId, true);
    const QJsonObject obj{
        {QStringLiteral("type"), QStringLiteral("pickcolor_result")},
        {QStringLiteral("requestId"), requestId},
        {QStringLiteral("accepted"), accepted},
        {QStringLiteral("r"), r},
        {QStringLiteral("g"), g},
        {QStringLiteral("b"), b},
    };
    return sendJson(obj, sock);
}

bool PortalBridge::sendShortcutsResult(const QString& requestId,
                                       bool accepted,
                                       const QJsonObject& triggers) {
    QLocalSocket* sock = takeRequestSocket(requestId, true);
    const QJsonObject obj{
        {QStringLiteral("type"), QStringLiteral("prompt_result")},
        {QStringLiteral("requestId"), requestId},
        {QStringLiteral("accepted"), accepted},
        {QStringLiteral("triggers"), triggers},
    };
    return sendJson(obj, sock);
}

bool PortalBridge::sendRemoteResult(const QString& requestId, bool accepted, bool remember) {
    QLocalSocket* sock = takeRequestSocket(requestId, true);
    const QJsonObject obj{
        {QStringLiteral("type"), QStringLiteral("remote_result")},
        {QStringLiteral("requestId"), requestId},
        {QStringLiteral("accepted"), accepted},
        {QStringLiteral("remember"), remember},
    };
    return sendJson(obj, sock);
}

bool PortalBridge::sendDialogResult(const QString& requestId, const QString& button) {
    QLocalSocket* sock = takeRequestSocket(requestId, false);
    if (!sock) {
        return false;
    }
    const QJsonObject obj{
        {QStringLiteral("type"), QStringLiteral("dialog_result")},
        {QStringLiteral("requestId"), requestId},
        {QStringLiteral("button"), button},
    };
    return sendJson(obj, sock);
}

void PortalBridge::onNewConnection() {
    while (QLocalSocket* client = m_server.nextPendingConnection()) {
        m_buffers.insert(client, QByteArray{});

        connect(client, &QLocalSocket::readyRead, this, [this, client]() {
            onClientReadyRead(client);
        });
        connect(client, &QLocalSocket::disconnected, this, [this, client]() {
            onClientDisconnected(client);
        });

        client->write(QByteArrayLiteral("{\"type\":\"hello\"}\n"));
        client->flush();
    }
}

void PortalBridge::onClientReadyRead(QLocalSocket* client) {
    auto it = m_buffers.find(client);
    if (it == m_buffers.end()) {
        return;
    }

    QByteArray& buf = it.value();
    buf.append(client->readAll());

    QVector<QByteArray> lines;
    while (true) {
        const qsizetype nl = buf.indexOf('\n');
        if (nl < 0) {
            break;
        }
        lines.push_back(buf.left(nl).trimmed());
        buf.remove(0, nl + 1);
    }

    if (buf.size() > kMaxBufferBytes) {
        buf.clear();
        client->disconnectFromServer();
        return;
    }

    const QPointer<QLocalSocket> guard(client);
    for (const QByteArray& line : lines) {
        if (!guard) {
            break;
        }
        handleLine(line, guard.data());
    }
}

void PortalBridge::onClientDisconnected(QLocalSocket* client) {
    m_buffers.remove(client);

    if (m_portalSocket == client) {
        m_portalSocket = nullptr;
    }

    QStringList orphaned;
    for (auto it = m_requestSockets.begin(); it != m_requestSockets.end();) {
        if (it.value() == client || it.value().isNull()) {
            orphaned.push_back(it.key());
            it = m_requestSockets.erase(it);
        } else {
            ++it;
        }
    }

    client->deleteLater();

    for (const QString& reqId : orphaned) {
        emit promptClosed(reqId);
    }
}

void PortalBridge::handleLine(const QByteArray& line, QLocalSocket* sourceSock) {
    if (line.isEmpty()) {
        return;
    }

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return;
    }

    const QJsonObject msg = doc.object();
    const QString type = msg.value(QStringLiteral("type")).toString();
    const QString reqId = jsonString(msg.value(QStringLiteral("requestId")));

    if (type == QLatin1StringView("sync") && msg.value(QStringLiteral("bindings")).isArray()) {
        if (sourceSock) {
            m_portalSocket = sourceSock;
        }
        const QJsonArray arr = msg.value(QStringLiteral("bindings")).toArray();
        QVector<ShortcutBinding> parsed;
        parsed.reserve(arr.size());
        for (const QJsonValue& val : arr) {
            if (!val.isObject()) {
                continue;
            }
            const QJsonObject b = val.toObject();
            parsed.push_back(ShortcutBinding{
                .key = b.value(QStringLiteral("key")).toString(),
                .appId = b.value(QStringLiteral("appId")).toString(),
                .shortcutId = b.value(QStringLiteral("shortcutId")).toString(),
                .description = b.value(QStringLiteral("description")).toString(),
            });
        }
        m_activeBindings = std::move(parsed);
        emit bindingsSynced(m_activeBindings);
    } else if (type == QLatin1StringView("prompt")) {
        recordRequestSocket(reqId, sourceSock);
        emit promptRequested(msg);
    } else if (type == QLatin1StringView("remote_prompt")) {
        recordRequestSocket(reqId, sourceSock);
        emit remotePromptRequested(msg);
    } else if (type == QLatin1StringView("screencast_prompt")) {
        recordRequestSocket(reqId, sourceSock);
        emit screenShareRequested(msg);
    } else if (type == QLatin1StringView("appchooser_prompt")) {
        recordRequestSocket(reqId, sourceSock);
        emit appChooserRequested(msg);
    } else if (type == QLatin1StringView("screenshot_prompt")) {
        recordRequestSocket(reqId, sourceSock);
        emit screenshotRequested(msg);
    } else if (type == QLatin1StringView("pickcolor_prompt")) {
        recordRequestSocket(reqId, sourceSock);
        emit pickColorRequested(msg);
    } else if (type == QLatin1StringView("dialog_prompt")) {
        recordRequestSocket(reqId, sourceSock);
        emit dialogPromptRequested(msg);
    } else if (type == QLatin1StringView("close_prompt")) {
        removeRequestSocket(reqId);
        emit promptClosed(reqId);
    }
}

void PortalBridge::recordRequestSocket(const QString& requestId, QLocalSocket* sourceSock) {
    if (requestId.isEmpty() || !sourceSock) {
        return;
    }
    m_requestSockets.insert(requestId, sourceSock);
}

void PortalBridge::removeRequestSocket(const QString& requestId) {
    if (requestId.isEmpty()) {
        return;
    }
    m_requestSockets.remove(requestId);
}

QLocalSocket* PortalBridge::takeRequestSocket(const QString& requestId, bool allowPortalFallback) {
    if (!requestId.isEmpty()) {
        const auto it = m_requestSockets.find(requestId);
        if (it != m_requestSockets.end()) {
            QLocalSocket* sock = it.value().data();
            m_requestSockets.erase(it);
            if (sock) {
                return sock;
            }
        }
    }
    return allowPortalFallback ? m_portalSocket.data() : nullptr;
}

bool PortalBridge::sendJson(const QJsonObject& obj, QLocalSocket* targetSock) {
    if (!targetSock || targetSock->state() != QLocalSocket::ConnectedState) {
        return false;
    }
    QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    payload.append('\n');
    const qint64 written = targetSock->write(payload);
    targetSock->flush();
    return written == payload.size();
}

} // namespace lerp::shell

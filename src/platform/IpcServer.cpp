#include "platform/IpcServer.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>

#include <algorithm>
#include <memory>

namespace lerp::shell {

namespace {

constexpr qsizetype kMaxLineBytes = 64 * 1024;

QStringList tokenizeCommand(const QString& line) {
    QStringList tokens;
    QString current;
    bool inSingle = false;
    bool inDouble = false;
    bool escaping = false;
    bool hasToken = false;

    for (const QChar ch : line) {
        if (escaping) {
            current.append(ch);
            hasToken = true;
            escaping = false;
            continue;
        }
        if (ch == u'\\' && !inSingle) {
            hasToken = true;
            escaping = true;
            continue;
        }
        if (ch == u'\'' && !inDouble) {
            inSingle = !inSingle;
            hasToken = true;
            continue;
        }
        if (ch == u'"' && !inSingle) {
            inDouble = !inDouble;
            hasToken = true;
            continue;
        }
        if (ch.isSpace() && !inSingle && !inDouble) {
            if (hasToken) {
                tokens.push_back(std::move(current));
                current.clear();
                hasToken = false;
            }
            continue;
        }
        current.append(ch);
        hasToken = true;
    }
    if (hasToken) {
        tokens.push_back(std::move(current));
    }
    return tokens;
}

QByteArray encodeResponse(const IpcResult& result) {
    if (result.has_value()) {
        QString payload = *result;
        payload.replace(u'\n', u' ');
        payload.replace(u'\r', u' ');
        if (payload.isEmpty()) {
            return QByteArrayLiteral("OK\n");
        }
        return "OK " + payload.toUtf8() + '\n';
    }
    QString msg = result.error();
    msg.replace(u'\n', u' ');
    msg.replace(u'\r', u' ');
    if (msg.isEmpty()) {
        msg = QStringLiteral("error");
    }
    return "ERR " + msg.toUtf8() + '\n';
}

QString formatTargetsJson(const QVector<IpcTargetInfo>& targets) {
    QJsonArray arr;
    for (const IpcTargetInfo& target : targets) {
        QJsonObject obj;
        obj.insert(QStringLiteral("name"), target.name);
        obj.insert(QStringLiteral("description"), target.description);
        arr.push_back(obj);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

} // namespace

IpcServer::IpcServer(QObject* parent)
    : QObject(parent) {
    registerHandler(
        QStringLiteral("ping"),
        [](const QStringList&) -> IpcResult { return QStringLiteral("pong"); },
        QStringLiteral("Health check; returns pong"));

    registerHandler(
        QStringLiteral("targets"),
        [this](const QStringList&) -> IpcResult {
            return formatTargetsJson(registeredTargets());
        },
        QStringLiteral("List all registered IPC targets (shell + active plugins) as JSON"));

    registerHandler(
        QStringLiteral("help"),
        [this](const QStringList& args) -> IpcResult {
            if (args.isEmpty()) {
                return formatTargetsJson(registeredTargets());
            }
            const QString target = args.join(u' ').trimmed();
            if (!m_handlers.contains(target)) {
                return std::unexpected(QStringLiteral("unknown target: ") + target);
            }
            if (const auto it = m_descriptions.find(target); it != m_descriptions.end()) {
                return it->second;
            }
            return QString();
        },
        QStringLiteral("Show available IPC targets or description for a specific target"));

    connect(&m_server, &QLocalServer::newConnection, this, &IpcServer::onNewConnection);
}

IpcServer::~IpcServer() {
    stop();
}

QString IpcServer::defaultSocketPath() {
    const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!runtimeDir.isEmpty()) {
        return runtimeDir + QStringLiteral("/lerp-shell.sock");
    }
    return QStringLiteral("/tmp/lerp-shell.sock");
}

bool IpcServer::start(const QString& socketPath) {
    stop();
    const QString targetPath = socketPath.isEmpty() ? defaultSocketPath() : socketPath;

    // Never unlink a live listener belonging to another running instance.
    if (QFile::exists(targetPath)) {
        QLocalSocket probe;
        probe.connectToServer(targetPath);
        if (probe.waitForConnected(50)) {
            probe.abort();
            return false;
        }
        probe.abort();
    }

    m_socketPath = targetPath;

    // Clean up any stale socket left by a prior crash.
    QLocalServer::removeServer(m_socketPath);
    m_server.setSocketOptions(QLocalServer::UserAccessOption);

    if (!m_server.listen(m_socketPath)) {
        m_socketPath.clear();
        return false;
    }

    QFile::setPermissions(m_socketPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

void IpcServer::stop() {
    if (m_server.isListening()) {
        m_server.close();
    }
    if (!m_socketPath.isEmpty()) {
        QLocalServer::removeServer(m_socketPath);
    }
}

void IpcServer::registerHandler(const QString& key, IpcHandler handler, const QString& description) {
    const QString trimmed = key.trimmed();
    m_handlers[trimmed] = std::move(handler);
    if (!description.isEmpty()) {
        m_descriptions[trimmed] = description;
    } else {
        m_descriptions.erase(trimmed);
    }
}

void IpcServer::registerHandler(const QString& target, const QString& action, IpcHandler handler,
                                const QString& description) {
    registerHandler(target.trimmed() + u' ' + action.trimmed(), std::move(handler), description);
}

void IpcServer::unregisterHandler(const QString& key) {
    const QString trimmed = key.trimmed();
    m_handlers.erase(trimmed);
    m_descriptions.erase(trimmed);
}

void IpcServer::unregisterHandler(const QString& target, const QString& action) {
    unregisterHandler(target.trimmed() + u' ' + action.trimmed());
}

bool IpcServer::hasHandler(const QString& key) const noexcept {
    return m_handlers.contains(key.trimmed());
}

QVector<IpcTargetInfo> IpcServer::registeredTargets() const {
    QVector<IpcTargetInfo> targets;
    targets.reserve(static_cast<qsizetype>(m_handlers.size()));
    for (const auto& [name, handler] : m_handlers) {
        Q_UNUSED(handler);
        QString desc;
        if (const auto it = m_descriptions.find(name); it != m_descriptions.end()) {
            desc = it->second;
        }
        targets.push_back(IpcTargetInfo{name, std::move(desc)});
    }
    std::ranges::sort(targets, {}, &IpcTargetInfo::name);
    return targets;
}

IpcResult IpcServer::dispatchLine(const QString& line) const {
    const QStringList tokens = tokenizeCommand(line.trimmed());
    if (tokens.isEmpty()) {
        return std::unexpected(QStringLiteral("empty command"));
    }

    if (tokens.size() >= 2) {
        const QString compoundKey = tokens[0] + u' ' + tokens[1];
        if (const auto it = m_handlers.find(compoundKey); it != m_handlers.end()) {
            return it->second(tokens.sliced(2));
        }
    }

    if (const auto it = m_handlers.find(tokens[0]); it != m_handlers.end()) {
        return it->second(tokens.sliced(1));
    }

    return std::unexpected(QStringLiteral("unknown command: ") + tokens.join(u' '));
}

void IpcServer::onNewConnection() {
    while (QLocalSocket* client = m_server.nextPendingConnection()) {
        auto buffer = std::make_shared<QByteArray>();
        auto handled = std::make_shared<bool>(false);

        connect(client, &QLocalSocket::readyRead, this, [this, client, buffer, handled]() {
            if (*handled) {
                return;
            }
            buffer->append(client->readAll());
            if (buffer->size() > kMaxLineBytes) {
                *handled = true;
                client->write("ERR command too large\n");
                client->flush();
                client->disconnectFromServer();
                return;
            }
            const qsizetype nl = buffer->indexOf('\n');
            if (nl < 0) {
                return;
            }
            *handled = true;
            handleClientData(client, *buffer);
        });

        connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
    }
}

void IpcServer::handleClientData(QLocalSocket* client, QByteArray& buffer) {
    const qsizetype nl = buffer.indexOf('\n');
    const QByteArray rawLine = nl >= 0 ? buffer.left(nl) : buffer;
    const IpcResult result = dispatchLine(QString::fromUtf8(rawLine));
    client->write(encodeResponse(result));
    client->flush();
    client->disconnectFromServer();
}

} // namespace lerp::shell

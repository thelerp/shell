#include "platform/HyprClient.hpp"

#include <QJsonObject>
#include <QJsonValue>
#include <algorithm>
#include <memory>

namespace lerp::shell {

namespace {

constexpr int kMinBackoffMs = 100;
constexpr int kMaxBackoffMs = 5000;
constexpr int kRefreshDebounceMs = 25;
constexpr int kSyncEvalTimeoutMs = 150;
constexpr int kAsyncEvalTimeoutMs = 2000;

bool jsonFullscreenFlag(const QJsonValue& value) {
    if (value.isBool()) {
        return value.toBool();
    }
    if (value.isDouble()) {
        // Hyprland fullscreen modes: 0 = none, 1 = maximized, 2 = true fullscreen.
        return value.toInt(0) == 2;
    }
    return false;
}

bool jsonMaximizedFlag(const QJsonValue& fullscreenVal, const QJsonValue& fullscreenClientVal) {
    if (fullscreenVal.isDouble() && fullscreenVal.toInt(0) == 1) return true;
    if (fullscreenClientVal.isDouble() && fullscreenClientVal.toInt(0) == 1) return true;
    return false;
}

QByteArray formatDispatchPayload(const QString& command) {
    const QString trimmed = command.trimmed();
    if (trimmed.startsWith(QLatin1StringView("dispatch "))) {
        return trimmed.toUtf8();
    }
    return (QStringLiteral("dispatch ") + trimmed).toUtf8();
}

} // namespace

HyprClient::HyprClient(QObject* parent)
    : QObject(parent) {
    m_reconnectTimer.setSingleShot(true);
    connect(&m_reconnectTimer, &QTimer::timeout, this, [this]() {
        if (m_wantConnected && !m_eventSocketPath.isEmpty()) {
            m_eventSocket.connectToServer(m_eventSocketPath, QIODevice::ReadOnly);
        }
    });

    m_refreshTimer.setSingleShot(true);
    m_refreshTimer.setInterval(kRefreshDebounceMs);
    connect(&m_refreshTimer, &QTimer::timeout, this, &HyprClient::refreshNow);

    connect(&m_eventSocket, &QLocalSocket::connected, this, &HyprClient::onSocketConnected);
    connect(&m_eventSocket, &QLocalSocket::disconnected, this, &HyprClient::onSocketDisconnected);
    connect(&m_eventSocket, &QLocalSocket::readyRead, this, &HyprClient::onSocketReadyRead);
    connect(&m_eventSocket, &QLocalSocket::errorOccurred, this, &HyprClient::onSocketError);
}

HyprClient::~HyprClient() {
    disconnectFromHyprland();
}

void HyprClient::setSocketPaths(const QString& eventSocketPath, const QString& requestSocketPath) {
    m_eventSocketPath = eventSocketPath;
    m_requestSocketPath = requestSocketPath;
}

void HyprClient::resolveDefaultSocketPaths() {
    if (!m_eventSocketPath.isEmpty() && !m_requestSocketPath.isEmpty()) {
        return;
    }
    const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    const QString sig = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE").trimmed();
    if (runtimeDir.isEmpty() || sig.isEmpty()
        || sig.contains(u'/') || sig.contains(u'\\')
        || sig == QLatin1StringView(".") || sig == QLatin1StringView("..")) {
        return;
    }
    const QString base = runtimeDir + QStringLiteral("/hypr/") + sig;
    if (m_eventSocketPath.isEmpty()) {
        m_eventSocketPath = base + QStringLiteral("/.socket2.sock");
    }
    if (m_requestSocketPath.isEmpty()) {
        m_requestSocketPath = base + QStringLiteral("/.socket.sock");
    }
}

void HyprClient::connectToHyprland() {
    resolveDefaultSocketPaths();
    m_wantConnected = true;
    m_reconnectTimer.stop();
    if (m_eventSocketPath.isEmpty()) {
        return;
    }
    if (m_eventSocket.state() != QLocalSocket::UnconnectedState) {
        m_eventSocket.abort();
    }
    m_readBuffer.clear();
    m_eventSocket.connectToServer(m_eventSocketPath, QIODevice::ReadOnly);
}

void HyprClient::invalidateConnectionState() noexcept {
    ++m_connectionGen;
    m_refreshInFlight = false;
    m_refreshQueued = false;
}

void HyprClient::disconnectFromHyprland() {
    m_wantConnected = false;
    invalidateConnectionState();
    m_reconnectTimer.stop();
    m_refreshTimer.stop();
    if (m_eventSocket.state() != QLocalSocket::UnconnectedState) {
        m_eventSocket.abort();
    }
    m_readBuffer.clear();
}

bool HyprClient::isConnected() const noexcept {
    return m_eventSocket.state() == QLocalSocket::ConnectedState;
}

const MonitorState* HyprClient::monitorByName(QStringView name) const noexcept {
    for (const auto& mon : m_monitors) {
        if (mon.name == name) {
            return &mon;
        }
    }
    return nullptr;
}

const MonitorState* HyprClient::focusedMonitor() const noexcept {
    for (const auto& mon : m_monitors) {
        if (mon.focused) {
            return &mon;
        }
    }
    return m_monitors.isEmpty() ? nullptr : &m_monitors.first();
}

QString HyprClient::normalizeAddress(QStringView raw) {
    QString cleaned = raw.trimmed().toString().toLower();
    if (cleaned.isEmpty()) {
        return {};
    }
    if (!cleaned.startsWith(QLatin1StringView("0x"))) {
        cleaned.prepend(QLatin1StringView("0x"));
    }
    return cleaned;
}

void HyprClient::sendAsyncRequest(const QByteArray& payload) {
    if (m_requestSocketPath.isEmpty() || payload.isEmpty()) {
        return;
    }
    auto* sock = new QLocalSocket(this);
    auto* timeout = new QTimer(sock);
    timeout->setSingleShot(true);
    timeout->setInterval(kAsyncEvalTimeoutMs);
    connect(timeout, &QTimer::timeout, sock, [sock]() {
        sock->abort();
        sock->deleteLater();
    });
    connect(sock, &QLocalSocket::connected, sock, [sock, payload]() {
        sock->write(payload);
        sock->flush();
    });
    connect(sock, &QLocalSocket::readyRead, sock, [sock]() {
        (void)sock->readAll();
        sock->disconnectFromServer();
    });
    connect(sock, &QLocalSocket::disconnected, sock, &QObject::deleteLater);
    connect(sock, &QLocalSocket::errorOccurred, sock, [sock](QLocalSocket::LocalSocketError) {
        sock->deleteLater();
    });
    timeout->start();
    sock->connectToServer(m_requestSocketPath);
}

void HyprClient::dispatch(const QString& command) {
    resolveDefaultSocketPaths();
    if (m_requestSocketPath.isEmpty() || command.trimmed().isEmpty()) {
        return;
    }
    sendAsyncRequest(formatDispatchPayload(command));
}

void HyprClient::evalLua(const QString& luaExpr, bool synchronous) {
    resolveDefaultSocketPaths();
    if (m_requestSocketPath.isEmpty() || luaExpr.trimmed().isEmpty()) {
        return;
    }

    const QByteArray payload = QByteArrayLiteral("eval ") + luaExpr.toUtf8();
    if (synchronous) {
        QLocalSocket sock;
        sock.connectToServer(m_requestSocketPath);
        if (!sock.waitForConnected(kSyncEvalTimeoutMs)) {
            return;
        }
        sock.write(payload);
        sock.flush();
        (void)sock.waitForBytesWritten(kSyncEvalTimeoutMs);
        (void)sock.waitForReadyRead(kSyncEvalTimeoutMs);
        sock.disconnectFromServer();
        return;
    }

    sendAsyncRequest(payload);
}

void HyprClient::switchXkbLayout(const QString& device, const QString& cmd) {
    resolveDefaultSocketPaths();
    const QString cleanedCmd = cmd.trimmed();
    if (m_requestSocketPath.isEmpty() || cleanedCmd.isEmpty()) {
        return;
    }

    QString targetDevice = device.trimmed();
    if (targetDevice.isEmpty()) {
        targetDevice = m_mainKeyboardName.isEmpty() ? QStringLiteral("current") : m_mainKeyboardName;
    }

    auto hasControlOrSpace = [](const QString& s) {
        for (const QChar ch : s) {
            if (ch.isSpace() || ch.unicode() < 0x20) {
                return true;
            }
        }
        return false;
    };
    if (hasControlOrSpace(targetDevice) || hasControlOrSpace(cleanedCmd)) {
        return;
    }

    const QByteArray payload =
        QString(QStringLiteral("switchxkblayout ") + targetDevice + u' ' + cleanedCmd).toUtf8();
    sendAsyncRequest(payload);
}

QRect HyprClient::queryActiveWindowRect() const {
    if (m_activeWindow.width > 0 && m_activeWindow.height > 0) {
        return QRect(m_activeWindow.x, m_activeWindow.y, m_activeWindow.width, m_activeWindow.height);
    }
    if (!m_activeWindow.address.isEmpty()) {
        for (const auto& win : m_windows) {
            if (win.address == m_activeWindow.address && win.width > 0 && win.height > 0) {
                return QRect(win.x, win.y, win.width, win.height);
            }
        }
    }
    if (m_activeWindow.address.isEmpty() || m_requestSocketPath.isEmpty()) {
        return {};
    }
    const QJsonDocument doc = requestJson(QStringLiteral("j/activewindow"), 100);
    if (!doc.isObject()) {
        return {};
    }
    const QJsonObject obj = doc.object();
    const QJsonArray at = obj.value(QLatin1StringView("at")).toArray();
    const QJsonArray sz = obj.value(QLatin1StringView("size")).toArray();
    if (at.size() >= 2 && sz.size() >= 2) {
        const int w = sz[0].toInt(0);
        const int h = sz[1].toInt(0);
        if (w > 0 && h > 0) {
            return QRect(at[0].toInt(0), at[1].toInt(0), w, h);
        }
    }
    return {};
}

QJsonDocument HyprClient::requestJson(const QString& cmd, int timeoutMs) const {
    QString sockPath = m_requestSocketPath;
    if (sockPath.isEmpty()) {
        const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
        const QString sig = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE");
        if (!runtimeDir.isEmpty() && !sig.isEmpty()) {
            sockPath = runtimeDir + QStringLiteral("/hypr/") + sig + QStringLiteral("/.socket.sock");
        }
    }
    if (sockPath.isEmpty() || cmd.isEmpty()) {
        return {};
    }

    QLocalSocket sock;
    sock.connectToServer(sockPath);
    if (!sock.waitForConnected(timeoutMs)) {
        return {};
    }
    sock.write(cmd.toUtf8());
    if (!sock.waitForBytesWritten(timeoutMs)) {
        return {};
    }

    QByteArray response;
    while (sock.state() == QLocalSocket::ConnectedState) {
        if (sock.waitForReadyRead(timeoutMs)) {
            response.append(sock.readAll());
        } else {
            break;
        }
    }
    response.append(sock.readAll());

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(response, &err);
    return err.error == QJsonParseError::NoError ? doc : QJsonDocument{};
}

void HyprClient::requestJsonAsync(const QString& cmd,
                                  std::function<void(QJsonDocument, bool)> callback) {
    resolveDefaultSocketPaths();
    if (m_requestSocketPath.isEmpty() || cmd.isEmpty()) {
        if (callback) {
            callback({}, false);
        }
        return;
    }

    auto* sock = new QLocalSocket(this);
    auto* deadline = new QTimer(sock);
    deadline->setSingleShot(true);
    auto buffer = std::make_shared<QByteArray>();
    auto done = std::make_shared<bool>(false);
    const QByteArray payload = cmd.toUtf8();

    auto finish = [sock, deadline, buffer, done, cb = std::move(callback)](bool ok) mutable {
        if (*done) {
            return;
        }
        *done = true;
        deadline->stop();
        QJsonDocument doc;
        if (ok) {
            QJsonParseError err{};
            doc = QJsonDocument::fromJson(*buffer, &err);
            ok = (err.error == QJsonParseError::NoError);
        }
        if (cb) {
            cb(std::move(doc), ok);
        }
        sock->deleteLater();
    };

    connect(deadline, &QTimer::timeout, this, [sock, finish]() mutable {
        sock->abort();
        finish(false);
    });
    connect(sock, &QLocalSocket::connected, sock, [sock, payload]() {
        sock->write(payload);
        sock->flush();
    });
    connect(sock, &QLocalSocket::readyRead, sock, [sock, buffer]() {
        buffer->append(sock->readAll());
    });
    connect(sock, &QLocalSocket::disconnected, this, [sock, buffer, finish]() mutable {
        buffer->append(sock->readAll());
        finish(true);
    });
    connect(sock, &QLocalSocket::errorOccurred, this,
            [sock, buffer, finish](QLocalSocket::LocalSocketError err) mutable {
                if (err == QLocalSocket::PeerClosedError) {
                    buffer->append(sock->readAll());
                    finish(true);
                } else {
                    finish(false);
                }
            });

    deadline->start(m_requestTimeoutMs);
    sock->connectToServer(m_requestSocketPath);
}

void HyprClient::scheduleRefresh() {
    if (m_requestSocketPath.isEmpty() && qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE").isEmpty()) {
        return;
    }
    m_refreshTimer.start();
}

void HyprClient::refreshNow() {
    resolveDefaultSocketPaths();
    if (m_requestSocketPath.isEmpty()) {
        return;
    }
    if (m_refreshInFlight) {
        m_refreshQueued = true;
        return;
    }
    m_refreshInFlight = true;
    m_refreshQueued = false;

    struct BatchState {
        QJsonArray monitors;
        QJsonArray workspaces;
        QJsonArray clients;
        QJsonObject devices;
        std::optional<QJsonObject> activeWindow;
        std::uint64_t gen = 0;
        std::uint64_t focusSeq = 0;
        int remaining = 5;
        bool ok = true;
    };
    auto batch = std::make_shared<BatchState>();
    batch->gen = m_connectionGen;
    batch->focusSeq = m_focusEventSeq;

    auto completeOne = [this, batch]() {
        if (--batch->remaining > 0) {
            return;
        }
        if (batch->gen != m_connectionGen) {
            return;
        }
        m_refreshInFlight = false;
        if (batch->ok) {
            const std::optional<QJsonObject> authoritativeActive =
                (batch->focusSeq == m_focusEventSeq) ? batch->activeWindow : std::nullopt;
            hydrateFromJson(batch->monitors, batch->workspaces, batch->clients, authoritativeActive);
        }
        const QJsonArray keyboards = batch->devices.value(QLatin1StringView("keyboards")).toArray();
        QString nextKeymap;
        QString nextKbName;
        int nextLayoutIdx = m_activeLayoutIndex;
        for (const QJsonValue& v : keyboards) {
            const QJsonObject kb = v.toObject();
            const QString km = kb.value(QLatin1StringView("active_keymap")).toString();
            if (km.isEmpty()) {
                continue;
            }
            if (kb.value(QLatin1StringView("main")).toBool()) {
                nextKeymap = km;
                nextKbName = kb.value(QLatin1StringView("name")).toString();
                nextLayoutIdx = std::max(0, kb.value(QLatin1StringView("active_layout_index")).toInt(0));
                break;
            }
            if (nextKeymap.isEmpty()) {
                nextKeymap = km;
                nextKbName = kb.value(QLatin1StringView("name")).toString();
                nextLayoutIdx = std::max(0, kb.value(QLatin1StringView("active_layout_index")).toInt(0));
            }
        }
        if (!nextKbName.isEmpty()) {
            m_mainKeyboardName = nextKbName;
        }
        m_activeLayoutIndex = nextLayoutIdx;
        if (!nextKeymap.isEmpty() && nextKeymap != m_activeKeymap) {
            m_activeKeymap = nextKeymap;
            emit keymapChanged(m_activeKeymap);
        }
        if (m_refreshQueued) {
            m_refreshQueued = false;
            scheduleRefresh();
        }
    };

    requestJsonAsync(QStringLiteral("j/monitors"),
                     [batch, completeOne](QJsonDocument doc, bool ok) {
                         if (ok && doc.isArray()) {
                             batch->monitors = doc.array();
                         } else {
                             batch->ok = false;
                         }
                         completeOne();
                     });
    requestJsonAsync(QStringLiteral("j/workspaces"),
                     [batch, completeOne](QJsonDocument doc, bool ok) {
                         if (ok && doc.isArray()) {
                             batch->workspaces = doc.array();
                         } else {
                             batch->ok = false;
                         }
                         completeOne();
                     });
    requestJsonAsync(QStringLiteral("j/clients"),
                     [batch, completeOne](QJsonDocument doc, bool ok) {
                         if (ok && doc.isArray()) {
                             batch->clients = doc.array();
                         } else {
                             batch->ok = false;
                         }
                         completeOne();
                     });
    requestJsonAsync(QStringLiteral("j/devices"),
                     [batch, completeOne](QJsonDocument doc, bool ok) {
                         if (ok && doc.isObject()) {
                             batch->devices = doc.object();
                         }
                         completeOne();
                     });
    requestJsonAsync(QStringLiteral("j/activewindow"),
                     [batch, completeOne](QJsonDocument doc, bool ok) {
                         if (ok && doc.isObject()) {
                             batch->activeWindow = doc.object();
                         }
                         completeOne();
                     });
}

void HyprClient::parseEventLine(QByteArrayView line) {
    while (!line.isEmpty() && (line.back() == '\n' || line.back() == '\r')) {
        line.chop(1);
    }
    const qsizetype sep = line.indexOf(">>");
    if (sep <= 0) {
        return;
    }

    const QByteArrayView event = line.first(sep);
    const QString data = QString::fromUtf8(line.sliced(sep + 2));

    if (event == "activewindow") {
        ++m_focusEventSeq;
        const qsizetype comma = data.indexOf(u',');
        if (comma >= 0) {
            m_activeWindow.appClass = data.first(comma);
            m_activeWindow.title = data.sliced(comma + 1);
        } else {
            m_activeWindow.appClass = data;
            m_activeWindow.title.clear();
        }
        emit activeWindowChanged();
        return;
    }

    if (event == "activewindowv2") {
        ++m_focusEventSeq;
        const QString addr = normalizeAddress(data);
        m_activeWindow = WindowState{};
        if (!addr.isEmpty()) {
            m_activeWindow.address = addr;
            int focusedIdx = -1;
            int oldFocusId = -1;
            for (int i = 0; i < m_windows.size(); ++i) {
                if (m_windows[i].address == addr) {
                    focusedIdx = i;
                    oldFocusId = m_windows[i].focusHistoryId;
                    break;
                }
            }
            if (focusedIdx >= 0) {
                // Keep MRU order current locally for Alt+Tab without triggering a full
                // 5-request IPC refresh or emitting windowsChanged on every focus hop.
                if (oldFocusId != 0) {
                    for (int i = 0; i < m_windows.size(); ++i) {
                        if (i == focusedIdx) continue;
                        int& fid = m_windows[i].focusHistoryId;
                        if (fid >= 0 && (oldFocusId < 0 || fid < oldFocusId)) {
                            ++fid;
                        }
                    }
                    m_windows[focusedIdx].focusHistoryId = 0;
                }
                m_activeWindow = m_windows[focusedIdx];
            }
        }
        emit activeWindowChanged();
        emit activeWindowAddressChanged(addr);
        return;
    }

    if (event == "sessionlock") {
        const QString trimmed = data.trimmed();
        if (trimmed == QLatin1String("1") || trimmed == QLatin1String("0")) {
            emit sessionLockChanged(trimmed == QLatin1String("1"));
        }
        return;
    }

    if (event == "fullscreen") {
        // Hyprlerp posts fullscreen>>0/1 without monitor identity, and 1 for both maximized
        // (mode 1) and true fullscreen (mode 2). Always reconcile from authoritative j/clients.
        scheduleRefresh();
        return;
    }

    if (event == "windowgeom" || event == "changefloatingmode" || event == "moveworkspace"
        || event == "moveworkspacev2" || event == "renameworkspace" || event == "configreloaded"
        || event == "showdesktop" || event == "pin") {
        scheduleRefresh();
        return;
    }

    if (event == "focusedmon" || event == "focusedmonv2") {
        const qsizetype comma = data.indexOf(u',');
        const QString monName = comma >= 0 ? data.first(comma) : data;
        const QString wsToken = comma >= 0 ? data.sliced(comma + 1).trimmed() : QString();
        int wsId = -1;
        bool hasWsId = false;
        if (event == "focusedmonv2" && !wsToken.isEmpty()) {
            wsId = wsToken.toInt(&hasWsId);
        }

        const auto applyFocusedWs = [&](MonitorState& mon) {
            if (hasWsId) {
                mon.activeWorkspaceId = wsId;
                mon.activeWorkspaceName = QString::number(wsId);
                mon.activeWorkspaceAddress = mon.activeWorkspaceName;
                const auto it = m_workspaceFullscreen.find(wsId);
                mon.activeWorkspaceHasFullscreen = (it != m_workspaceFullscreen.end()) ? it->second : false;
            } else if (!wsToken.isEmpty()) {
                mon.activeWorkspaceId = -1;
                mon.activeWorkspaceName = wsToken;
                mon.activeWorkspaceAddress = wsToken;
            }
        };

        std::unordered_map<QString, bool> prevFs;
        for (const auto& mon : m_monitors) {
            prevFs[mon.name] = mon.activeWorkspaceHasFullscreen;
        }

        bool found = false;
        for (auto& mon : m_monitors) {
            mon.focused = (mon.name == monName);
            if (mon.focused) {
                found = true;
                applyFocusedWs(mon);
            }
        }
        if (!found && !monName.isEmpty()) {
            MonitorState mon;
            mon.name = monName;
            mon.focused = true;
            applyFocusedWs(mon);
            m_monitors.push_back(std::move(mon));
        }

        updateFullscreenStates(prevFs);
        emit monitorsChanged();
        scheduleRefresh();
        return;
    }

    if (event == "workspacev2") {
        const qsizetype comma = data.indexOf(u',');
        const QString idToken = (comma >= 0 ? data.first(comma) : data).trimmed();
        const QString wsName = (comma >= 0 ? data.sliced(comma + 1) : idToken).trimmed();
        bool ok = false;
        const int wsId = idToken.toInt(&ok);
        if (auto* mon = const_cast<MonitorState*>(focusedMonitor())) {
            const bool prev = mon->activeWorkspaceHasFullscreen;
            if (ok) {
                mon->activeWorkspaceId = wsId;
                mon->activeWorkspaceName = wsName.isEmpty() ? QString::number(wsId) : wsName;
                mon->activeWorkspaceAddress = QString::number(wsId);
                const auto it = m_workspaceFullscreen.find(wsId);
                mon->activeWorkspaceHasFullscreen = (it != m_workspaceFullscreen.end()) ? it->second : false;
            } else if (!wsName.isEmpty()) {
                mon->activeWorkspaceId = -1;
                mon->activeWorkspaceName = wsName;
                mon->activeWorkspaceAddress = wsName;
                mon->activeWorkspaceHasFullscreen = false;
            }
            if (mon->activeWorkspaceHasFullscreen != prev) {
                emit fullscreenChanged(mon->name, mon->activeWorkspaceHasFullscreen);
            }
            emit monitorsChanged();
        }
        scheduleRefresh();
        return;
    }

    if (event == "openwindow") {
        // Format: WINDOWADDRESS,WORKSPACENAME,WINDOWCLASS,WINDOWTITLE (title may contain commas)
        const qsizetype c1 = data.indexOf(u',');
        const qsizetype c2 = c1 >= 0 ? data.indexOf(u',', c1 + 1) : -1;
        const qsizetype c3 = c2 >= 0 ? data.indexOf(u',', c2 + 1) : -1;
        if (c1 >= 0 && c2 >= 0 && c3 >= 0) {
            WindowState win;
            win.address = normalizeAddress(QStringView(data).first(c1));
            bool ok = false;
            const int wsId = QStringView(data).sliced(c1 + 1, c2 - c1 - 1).toInt(&ok);
            win.workspaceId = ok ? wsId : -1;
            win.appClass = data.mid(c2 + 1, c3 - c2 - 1);
            win.initialClass = win.appClass;
            win.title = data.sliced(c3 + 1);

            auto it = std::ranges::find_if(
                m_windows, [&](const WindowState& w) { return w.address == win.address; });
            if (it != m_windows.end()) {
                *it = std::move(win);
            } else {
                m_windows.push_back(std::move(win));
            }
            emit windowsChanged();
        }
        scheduleRefresh();
        return;
    }

    if (event == "closewindow") {
        const QString addr = normalizeAddress(data);
        const qsizetype before = m_windows.size();
        m_windows.removeIf([&](const WindowState& w) { return w.address == addr; });
        if (m_windows.size() != before) {
            emit windowsChanged();
        }
        if (!addr.isEmpty() && m_activeWindow.address == addr) {
            m_activeWindow = WindowState{};
            emit activeWindowChanged();
        }
        if (!addr.isEmpty()) {
            emit windowClosed(addr);
        }
        scheduleRefresh();
        return;
    }

    if (event == "movewindowv2") {
        const qsizetype c1 = data.indexOf(u',');
        const qsizetype c2 = c1 >= 0 ? data.indexOf(u',', c1 + 1) : -1;
        if (c1 >= 0) {
            const QString addr = normalizeAddress(QStringView(data).first(c1));
            bool ok = false;
            const QStringView wsSlice = c2 >= 0 ? QStringView(data).sliced(c1 + 1, c2 - c1 - 1)
                                                : QStringView(data).sliced(c1 + 1);
            const int wsId = wsSlice.toInt(&ok);
            if (ok) {
                for (auto& win : m_windows) {
                    if (win.address == addr) {
                        win.workspaceId = wsId;
                        emit windowsChanged();
                        break;
                    }
                }
            }
        }
        scheduleRefresh();
        return;
    }

    if (event == "windowtitlev2") {
        const qsizetype comma = data.indexOf(u',');
        if (comma >= 0) {
            const QString addr = normalizeAddress(QStringView(data).first(comma));
            const QString title = data.sliced(comma + 1);
            for (auto& win : m_windows) {
                if (win.address == addr) {
                    win.title = title;
                    emit windowsChanged();
                    break;
                }
            }
            if (!addr.isEmpty() && m_activeWindow.address == addr) {
                m_activeWindow.title = title;
                emit activeWindowChanged();
            }
        }
        return;
    }

    if (event == "activelayout") {
        const qsizetype comma = data.indexOf(u',');
        if (comma >= 0) {
            const QString kbName = data.first(comma).trimmed();
            const QString km = data.sliced(comma + 1).trimmed();
            if (!km.isEmpty()) {
                if (km != m_activeKeymap) {
                    m_activeKeymap = km;
                    emit keymapChanged(m_activeKeymap);
                }
                emit activeLayoutChanged(kbName, km);
            }
        }
        return;
    }

    if (event == "workspace" || event == "movewindow" || event == "monitoradded"
        || event == "monitorremoved" || event == "activespecial" || event == "activespecialv2"
        || event == "createworkspacev2" || event == "destroyworkspacev2" || event == "minimized") {
        scheduleRefresh();
    }
}

void HyprClient::hydrateFromJson(const QJsonArray& monitors,
                                 const QJsonArray& workspaces,
                                 const QJsonArray& clients,
                                 const std::optional<QJsonObject>& activeWindowObj) {
    std::unordered_map<QString, bool> prevFullscreen;
    for (const auto& mon : m_monitors) {
        prevFullscreen[mon.name] = mon.activeWorkspaceHasFullscreen;
    }

    std::unordered_map<int, QString> monitorIdToName;
    QVector<MonitorState> nextMonitors;
    nextMonitors.reserve(monitors.size());

    for (const QJsonValue& val : monitors) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        MonitorState mon;
        mon.id = obj.value(QLatin1StringView("id")).toInt(-1);
        mon.name = obj.value(QLatin1StringView("name")).toString();
        mon.x = obj.value(QLatin1StringView("x")).toInt(0);
        mon.y = obj.value(QLatin1StringView("y")).toInt(0);
        mon.width = obj.value(QLatin1StringView("width")).toInt(0);
        mon.height = obj.value(QLatin1StringView("height")).toInt(0);
        mon.scale = obj.value(QLatin1StringView("scale")).toDouble(1.0);
        mon.focused = obj.value(QLatin1StringView("focused")).toBool(false);
        const QJsonObject activeWs = obj.value(QLatin1StringView("activeWorkspace")).toObject();
        mon.activeWorkspaceId = activeWs.value(QLatin1StringView("id")).toInt(-1);
        mon.activeWorkspaceName = activeWs.value(QLatin1StringView("name")).toString();
        mon.activeWorkspaceAddress = activeWs.value(QLatin1StringView("address")).toString();
        monitorIdToName[mon.id] = mon.name;
        nextMonitors.push_back(std::move(mon));
    }

    m_workspaceFullscreen.clear();
    m_workspaceAddrFullscreen.clear();
    QVector<WorkspaceState> nextWorkspaces;
    nextWorkspaces.reserve(workspaces.size());
    int highestWs = 1;
    for (const QJsonValue& val : workspaces) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        WorkspaceState ws;
        ws.id = obj.value(QLatin1StringView("id")).toInt(-1);
        ws.name = obj.value(QLatin1StringView("name")).toString();
        ws.address = obj.value(QLatin1StringView("address")).toString();
        ws.monitorName = obj.value(QLatin1StringView("monitor")).toString();
        if (ws.id > highestWs) {
            highestWs = ws.id;
        }
        // Skip special workspaces in the normal switcher/bar list.
        if (ws.name.startsWith(QLatin1StringView("special:")) || ws.address.startsWith(QLatin1StringView("special:"))) {
            continue;
        }
        if (ws.id >= 0 || !ws.address.isEmpty() || !ws.name.isEmpty()) {
            nextWorkspaces.push_back(std::move(ws));
        }
    }
    for (const auto& mon : nextMonitors) {
        if (mon.activeWorkspaceId > highestWs) {
            highestWs = mon.activeWorkspaceId;
        }
        const bool alreadyPresent = std::any_of(nextWorkspaces.cbegin(), nextWorkspaces.cend(), [&](const WorkspaceState& ws) {
            if (!mon.activeWorkspaceAddress.isEmpty() && !ws.address.isEmpty()) return ws.address == mon.activeWorkspaceAddress;
            if (mon.activeWorkspaceId >= 0 && ws.id >= 0) return ws.id == mon.activeWorkspaceId;
            return !mon.activeWorkspaceName.isEmpty() && ws.name == mon.activeWorkspaceName;
        });
        if (!alreadyPresent && (mon.activeWorkspaceId >= 0 || !mon.activeWorkspaceAddress.isEmpty() || !mon.activeWorkspaceName.isEmpty())) {
            WorkspaceState ws;
            ws.id = mon.activeWorkspaceId;
            ws.name = mon.activeWorkspaceName.isEmpty() && ws.id >= 0 ? QString::number(ws.id) : mon.activeWorkspaceName;
            ws.address = mon.activeWorkspaceAddress;
            ws.monitorName = mon.name;
            nextWorkspaces.push_back(std::move(ws));
        }
    }
    std::stable_sort(nextWorkspaces.begin(), nextWorkspaces.end(), [](const WorkspaceState& a, const WorkspaceState& b) {
        const bool aNum = a.id >= 0;
        const bool bNum = b.id >= 0;
        if (aNum != bNum) return aNum;
        if (aNum) return a.id < b.id;
        return QString::compare(a.name, b.name, Qt::CaseInsensitive) < 0;
    });
    m_highestWorkspaceId = highestWs;

    QVector<WindowState> nextWindows;
    nextWindows.reserve(clients.size());
    for (const QJsonValue& val : clients) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        WindowState win;
        win.address = normalizeAddress(obj.value(QLatin1StringView("address")).toString());
        win.appClass = obj.value(QLatin1StringView("class")).toString();
        win.initialClass = obj.value(QLatin1StringView("initialClass")).toString();
        win.title = obj.value(QLatin1StringView("title")).toString();
        win.pid = obj.value(QLatin1StringView("pid")).toInteger(0);
        const QJsonObject wsObj = obj.value(QLatin1StringView("workspace")).toObject();
        win.workspaceId = wsObj.value(QLatin1StringView("id")).toInt(-1);
        win.workspaceName = wsObj.value(QLatin1StringView("name")).toString();
        win.workspaceAddress = wsObj.value(QLatin1StringView("address")).toString();
        const int monId = obj.value(QLatin1StringView("monitor")).toInt(-1);
        if (auto it = monitorIdToName.find(monId); it != monitorIdToName.end()) {
            win.monitorName = it->second;
        }
        const QJsonArray at = obj.value(QLatin1StringView("at")).toArray();
        if (at.size() >= 2) {
            win.x = at[0].toInt(0);
            win.y = at[1].toInt(0);
        }
        const QJsonArray sz = obj.value(QLatin1StringView("size")).toArray();
        if (sz.size() >= 2) {
            win.width = sz[0].toInt(0);
            win.height = sz[1].toInt(0);
        }
        win.floating = obj.value(QLatin1StringView("floating")).toBool(false);
        win.focusHistoryId = obj.value(QLatin1StringView("focusHistoryID")).toInt(-1);
        win.fullscreen = jsonFullscreenFlag(obj.value(QLatin1StringView("fullscreen")));
        win.maximized = jsonMaximizedFlag(
            obj.value(QLatin1StringView("fullscreen")),
            obj.value(QLatin1StringView("fullscreenClient")));
        win.minimized = obj.value(QLatin1StringView("minimized")).toBool(false);
        // Derive workspace fullscreen strictly from non-minimized true-fullscreen clients
        // (mode 2). Hyprlerp's workspace.hasfullscreen includes maximized tiled windows (mode 1).
        if (win.fullscreen && !win.minimized) {
            if (win.workspaceId >= 0) m_workspaceFullscreen[win.workspaceId] = true;
            if (!win.workspaceAddress.isEmpty()) m_workspaceAddrFullscreen[win.workspaceAddress] = true;
        }
        nextWindows.push_back(std::move(win));
    }

    for (auto& ws : nextWorkspaces) {
        if (!ws.address.isEmpty()) {
            const auto it = m_workspaceAddrFullscreen.find(ws.address);
            ws.hasFullscreen = (it != m_workspaceAddrFullscreen.end()) && it->second;
        } else if (ws.id >= 0) {
            const auto it = m_workspaceFullscreen.find(ws.id);
            ws.hasFullscreen = (it != m_workspaceFullscreen.end()) && it->second;
        }
    }

    for (auto& mon : nextMonitors) {
        mon.activeWorkspaceHasFullscreen = false;
        mon.activeWorkspaceHasMaximized = false;
        for (const auto& win : nextWindows) {
            if (win.minimized || !isWindowOnMonitorWorkspace(mon, win)) continue;
            if (win.fullscreen) mon.activeWorkspaceHasFullscreen = true;
            if (win.maximized) mon.activeWorkspaceHasMaximized = true;
        }
    }

    const bool monitorsChangedNow = (m_monitors != nextMonitors) || (m_workspaces != nextWorkspaces);
    const bool windowsChangedNow = (m_windows != nextWindows);
    m_monitors = std::move(nextMonitors);
    m_workspaces = std::move(nextWorkspaces);
    m_windows = std::move(nextWindows);

    const QString prevActiveAddr = m_activeWindow.address;
    bool activeChanged = false;
    if (activeWindowObj.has_value()) {
        const QString authAddr = normalizeAddress(activeWindowObj->value(QLatin1StringView("address")).toString());
        if (authAddr.isEmpty()) {
            if (!m_activeWindow.address.isEmpty() || !m_activeWindow.appClass.isEmpty() || !m_activeWindow.title.isEmpty()) {
                m_activeWindow = WindowState{};
                activeChanged = true;
            }
        } else {
            WindowState resolved;
            bool matched = false;
            for (const auto& win : m_windows) {
                if (win.address == authAddr) {
                    resolved = win;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                resolved.address = authAddr;
                resolved.appClass = activeWindowObj->value(QLatin1StringView("class")).toString();
                resolved.initialClass = activeWindowObj->value(QLatin1StringView("initialClass")).toString();
                resolved.title = activeWindowObj->value(QLatin1StringView("title")).toString();
                const QJsonObject wsObj = activeWindowObj->value(QLatin1StringView("workspace")).toObject();
                resolved.workspaceId = wsObj.value(QLatin1StringView("id")).toInt(-1);
                resolved.workspaceName = wsObj.value(QLatin1StringView("name")).toString();
                resolved.workspaceAddress = wsObj.value(QLatin1StringView("address")).toString();
            }
            if (m_activeWindow.address != resolved.address
                || m_activeWindow.title != resolved.title
                || m_activeWindow.appClass != resolved.appClass
                || m_activeWindow.workspaceId != resolved.workspaceId
                || m_activeWindow.workspaceAddress != resolved.workspaceAddress) {
                activeChanged = true;
            }
            m_activeWindow = std::move(resolved);
        }
    } else if (!m_activeWindow.address.isEmpty()) {
        bool matched = false;
        for (const auto& win : m_windows) {
            if (win.address == m_activeWindow.address) {
                if (m_activeWindow.title != win.title
                    || m_activeWindow.appClass != win.appClass
                    || m_activeWindow.workspaceId != win.workspaceId
                    || m_activeWindow.workspaceAddress != win.workspaceAddress) {
                    activeChanged = true;
                }
                m_activeWindow = win;
                matched = true;
                break;
            }
        }
        if (!matched) {
            m_activeWindow = WindowState{};
            activeChanged = true;
        }
    }

    updateFullscreenStates(prevFullscreen);
    if (monitorsChangedNow) emit monitorsChanged();
    if (windowsChangedNow) emit windowsChanged();
    if (activeChanged) {
        emit activeWindowChanged();
        if (m_activeWindow.address != prevActiveAddr) {
            emit activeWindowAddressChanged(m_activeWindow.address);
        }
    }
}

void HyprClient::updateFullscreenStates(const std::unordered_map<QString, bool>& prevFullscreen) {
    for (const auto& mon : m_monitors) {
        const auto it = prevFullscreen.find(mon.name);
        const bool wasFs = (it != prevFullscreen.end()) ? it->second : false;
        if (mon.activeWorkspaceHasFullscreen != wasFs) {
            emit fullscreenChanged(mon.name, mon.activeWorkspaceHasFullscreen);
        }
    }
}

void HyprClient::onSocketConnected() {
    m_reconnectBackoffMs = kMinBackoffMs;
    m_readBuffer.clear();
    emit connectedChanged(true);
    refreshNow();
}

void HyprClient::onSocketDisconnected() {
    invalidateConnectionState();
    emit connectedChanged(false);
    scheduleReconnect();
}

void HyprClient::onSocketReadyRead() {
    m_readBuffer.append(m_eventSocket.readAll());
    qsizetype start = 0;
    while (true) {
        const qsizetype nl = m_readBuffer.indexOf('\n', start);
        if (nl < 0) {
            break;
        }
        parseEventLine(QByteArrayView(m_readBuffer).sliced(start, nl - start));
        start = nl + 1;
    }
    if (start > 0) {
        m_readBuffer.remove(0, start);
    }
}

void HyprClient::onSocketError(QLocalSocket::LocalSocketError) {
    scheduleReconnect();
}

void HyprClient::focusWindow(QStringView address) {
    const QString norm = normalizeAddress(address);
    if (norm.isEmpty()) return;
    dispatch(QStringLiteral("hl.dsp.focus({ window = \"address:%1\" })").arg(norm));
}

void HyprClient::closeWindow(QStringView address) {
    const QString norm = normalizeAddress(address);
    if (norm.isEmpty()) return;
    dispatch(QStringLiteral("hl.dsp.window.close({ window = \"address:%1\" })").arg(norm));
}

void HyprClient::setWindowMinimized(QStringView address, bool minimized) {
    const QString norm = normalizeAddress(address);
    if (norm.isEmpty()) return;
    dispatch(QStringLiteral("hl.dsp.window.minimize({ action = \"%1\", window = \"address:%2\" })")
                 .arg(minimized ? QStringLiteral("set") : QStringLiteral("unset"), norm));
}

HyprClient::WindowCycleOutcome HyprClient::activateOrCycleWindows(const QStringList& addresses) {
    if (addresses.isEmpty()) return WindowCycleOutcome::None;
    const QString activeAddr = m_activeWindow.address;
    QString target = addresses.first();
    if (addresses.size() == 1 && !activeAddr.isEmpty() && target == activeAddr) {
        bool minimized = false;
        for (const WindowState& w : m_windows) {
            if (w.address == target) {
                minimized = w.minimized;
                break;
            }
        }
        if (!minimized) {
            setWindowMinimized(target, true);
            return WindowCycleOutcome::Minimized;
        }
    } else if (addresses.size() > 1 && !activeAddr.isEmpty()) {
        if (const qsizetype idx = addresses.indexOf(activeAddr); idx >= 0) {
            target = addresses[(idx + 1) % addresses.size()];
        }
    }
    if (target.isEmpty()) return WindowCycleOutcome::None;
    focusWindow(target);
    return WindowCycleOutcome::Focused;
}

void HyprClient::focusWorkspace(int workspaceId) {
    dispatch(QStringLiteral("hl.dsp.focus({ workspace = \"%1\" })").arg(workspaceId));
}

void HyprClient::focusWorkspaceTarget(const WorkspaceState& ws) {
    if (!ws.address.isEmpty()) {
        QString escaped = ws.address;
        escaped.replace(u'\\', QStringLiteral("\\\\"));
        escaped.replace(u'"', QStringLiteral("\\\""));
        dispatch(QStringLiteral("hl.dsp.focus({ workspace = \"%1\" })").arg(escaped));
    } else if (ws.id >= 0) {
        focusWorkspace(ws.id);
    } else if (!ws.name.isEmpty()) {
        QString escaped = ws.name;
        escaped.replace(u'\\', QStringLiteral("\\\\"));
        escaped.replace(u'"', QStringLiteral("\\\""));
        dispatch(QStringLiteral("hl.dsp.focus({ workspace = \"name:%1\" })").arg(escaped));
    }
}

void HyprClient::stepWorkspace(int delta) {
    dispatch(delta < 0 ? QStringLiteral("hl.dsp.focus({ workspace = \"e-1\" })")
                       : QStringLiteral("hl.dsp.focus({ workspace = \"e+1\" })"));
}

void HyprClient::setDpms(bool on) {
    dispatch(on ? QStringLiteral("hl.dsp.dpms({ action = \"on\" })")
                : QStringLiteral("hl.dsp.dpms({ action = \"off\" })"));
}

void HyprClient::lockSession() {
    dispatch(QStringLiteral("hl.dsp.lock_session()"));
}

void HyprClient::toggleShowDesktop() {
    evalLua(QStringLiteral("hl.show_desktop(\"toggle\")"), false);
}

void HyprClient::scheduleReconnect() {
    if (!m_wantConnected || m_reconnectTimer.isActive()) {
        return;
    }
    m_reconnectTimer.start(m_reconnectBackoffMs);
    m_reconnectBackoffMs = std::min(m_reconnectBackoffMs * 2, kMaxBackoffMs);
}

} // namespace lerp::shell

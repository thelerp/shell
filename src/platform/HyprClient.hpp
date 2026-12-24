#pragma once

#include <QByteArrayView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QRect>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>
#include <optional>
#include <unordered_map>

namespace lerp::shell {

struct WorkspaceState {
    int id = -1;
    QString name{};
    QString address{};
    QString monitorName{};
    bool hasFullscreen = false;

    [[nodiscard]] QString key() const {
        if (!address.isEmpty()) return address;
        if (id >= 0) return QStringLiteral("id:") + QString::number(id);
        return name;
    }

    bool operator==(const WorkspaceState&) const = default;
};

struct MonitorState {
    int id = -1;
    QString name{};
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    double scale = 1.0;
    int activeWorkspaceId = -1;
    QString activeWorkspaceName{};
    QString activeWorkspaceAddress{};
    bool activeWorkspaceHasFullscreen = false;
    bool activeWorkspaceHasMaximized = false;
    bool focused = false;

    bool operator==(const MonitorState&) const = default;
};

struct WindowState {
    QString address{};
    QString appClass{};
    QString initialClass{};
    QString title{};
    qint64 pid = 0;
    int workspaceId = -1;
    QString workspaceName{};
    QString workspaceAddress{};
    QString monitorName{};
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int focusHistoryId = -1;
    bool floating = false;
    bool maximized = false;
    bool fullscreen = false;
    bool minimized = false;

    bool operator==(const WindowState&) const = default;
};

[[nodiscard]] inline bool isWindowOnMonitorWorkspace(const MonitorState& mon,
                                                     const WindowState& win) noexcept {
    if (!win.monitorName.isEmpty() && !mon.name.isEmpty() && win.monitorName != mon.name) {
        return false;
    }
    if (!mon.activeWorkspaceAddress.isEmpty() && !win.workspaceAddress.isEmpty()) {
        return mon.activeWorkspaceAddress == win.workspaceAddress;
    }
    if (mon.activeWorkspaceId >= 0 && win.workspaceId >= 0) {
        return mon.activeWorkspaceId == win.workspaceId;
    }
    if (!mon.activeWorkspaceName.isEmpty() && !win.workspaceName.isEmpty()) {
        return mon.activeWorkspaceName == win.workspaceName;
    }
    return false;
}

class HyprClient : public QObject {
    Q_OBJECT

public:
    explicit HyprClient(QObject* parent = nullptr);
    ~HyprClient() override;

    void setSocketPaths(const QString& eventSocketPath, const QString& requestSocketPath);
    void setRequestTimeoutMs(int timeoutMs) noexcept { m_requestTimeoutMs = std::max(50, timeoutMs); }
    void connectToHyprland();
    void disconnectFromHyprland();

    [[nodiscard]] bool isConnected() const noexcept;
    [[nodiscard]] const QVector<MonitorState>& monitors() const noexcept { return m_monitors; }
    [[nodiscard]] const QVector<WorkspaceState>& workspaces() const noexcept { return m_workspaces; }
    [[nodiscard]] const QVector<WindowState>& windows() const noexcept { return m_windows; }
    [[nodiscard]] const WindowState& activeWindow() const noexcept { return m_activeWindow; }
    [[nodiscard]] const MonitorState* monitorByName(QStringView name) const noexcept;
    [[nodiscard]] const MonitorState* focusedMonitor() const noexcept;
    [[nodiscard]] int highestWorkspaceId() const noexcept { return m_highestWorkspaceId; }
    [[nodiscard]] QString activeKeymap() const noexcept { return m_activeKeymap; }
    [[nodiscard]] int activeLayoutIndex() const noexcept { return m_activeLayoutIndex; }
    [[nodiscard]] QString mainKeyboardName() const noexcept { return m_mainKeyboardName; }

    enum class WindowCycleOutcome { None, Minimized, Focused };

    void dispatch(const QString& command);
    void focusWindow(QStringView address);
    void closeWindow(QStringView address);
    void setWindowMinimized(QStringView address, bool minimized);
    WindowCycleOutcome activateOrCycleWindows(const QStringList& addresses);
    void focusWorkspace(int workspaceId);
    void focusWorkspaceTarget(const WorkspaceState& ws);
    void stepWorkspace(int delta);
    void setDpms(bool on);
    void lockSession();
    void toggleShowDesktop();
    void evalLua(const QString& luaExpr, bool synchronous = false);
    void switchXkbLayout(const QString& device, const QString& cmd);
    [[nodiscard]] QRect queryActiveWindowRect() const;
    [[nodiscard]] QJsonDocument requestJson(const QString& cmd, int timeoutMs = 1000) const;
    void requestJsonAsync(const QString& cmd,
                          std::function<void(QJsonDocument, bool)> callback);
    void scheduleRefresh();
    void refreshNow();

    // Public for direct unit testing without a live Hyprland compositor.
    void parseEventLine(QByteArrayView line);
    void hydrateFromJson(const QJsonArray& monitors,
                         const QJsonArray& workspaces,
                         const QJsonArray& clients,
                         const std::optional<QJsonObject>& activeWindowObj = std::nullopt);
    [[nodiscard]] static QString normalizeAddress(QStringView raw);

signals:
    void activeWindowChanged();
    void activeWindowAddressChanged(const QString& address);
    void windowClosed(const QString& address);
    void windowsChanged();
    void monitorsChanged();
    void fullscreenChanged(const QString& monitorName, bool fullscreen);
    void sessionLockChanged(bool locked);
    void keymapChanged(const QString& keymap);
    void activeLayoutChanged(const QString& keyboardName, const QString& layoutName);
    void connectedChanged(bool connected);

private:
    void onSocketConnected();
    void onSocketDisconnected();
    void onSocketReadyRead();
    void onSocketError(QLocalSocket::LocalSocketError error);
    void scheduleReconnect();
    void resolveDefaultSocketPaths();
    void invalidateConnectionState() noexcept;
    void sendAsyncRequest(const QByteArray& payload);
    void updateFullscreenStates(const std::unordered_map<QString, bool>& prevFullscreen);

    QLocalSocket m_eventSocket;
    QTimer m_reconnectTimer;
    QTimer m_refreshTimer;

    QString m_eventSocketPath;
    QString m_requestSocketPath;
    QByteArray m_readBuffer;
    int m_reconnectBackoffMs = 100;
    int m_requestTimeoutMs = 2000;
    std::uint64_t m_connectionGen = 0;
    std::uint64_t m_focusEventSeq = 0;
    bool m_wantConnected = false;
    bool m_refreshInFlight = false;
    bool m_refreshQueued = false;

    QVector<MonitorState> m_monitors;
    QVector<WorkspaceState> m_workspaces;
    QVector<WindowState> m_windows;
    WindowState m_activeWindow;
    std::unordered_map<int, bool> m_workspaceFullscreen;
    std::unordered_map<QString, bool> m_workspaceAddrFullscreen;
    int m_highestWorkspaceId = 1;
    QString m_activeKeymap;
    int m_activeLayoutIndex = 0;
    QString m_mainKeyboardName;
};

} // namespace lerp::shell

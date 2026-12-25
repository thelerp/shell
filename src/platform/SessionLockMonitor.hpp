#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>

namespace lerp::shell {

class IdleController;

// Shared session lock & sleep monitor combining systemd-logind D-Bus signals
// (resolving the real session object path even under systemd --user) with
// Wayland ext-session-lock-v1 lerp-lock runtime detection.
class SessionLockMonitor final : public QObject {
    Q_OBJECT

public:
    explicit SessionLockMonitor(IdleController* idle = nullptr, QObject* parent = nullptr);
    ~SessionLockMonitor() override;

    void start();
    void stop();
    void refreshLockState();
    void setCompositorLocked(bool locked);

    [[nodiscard]] bool isLocked() const noexcept { return m_compositorLocked || m_logindLocked || m_lerpLockActive; }
    [[nodiscard]] bool isSleeping() const noexcept { return m_sleeping; }
    [[nodiscard]] bool probeLockedNow() const;
    [[nodiscard]] static bool probeLerpLockActive();

signals:
    void lockedChanged(bool locked);
    void sleepingChanged(bool sleeping);

private slots:
    void onPrepareForSleep(bool sleeping);
    void onLogin1Locked();
    void onLogin1Unlocked();
    void onLogin1PropertiesChanged(const QString& interfaceName,
                                   const QVariantMap& changedProperties,
                                   const QStringList& invalidatedProperties);

private:
    void resolveSessionPath();
    void resolveViaListSessions();
    void resolveViaPid();
    void attachSession(const QString& sessionPath);
    void detachSession();
    void setLogindLocked(bool locked);
    void updateLockState(bool emitSignal);

    IdleController* m_idle = nullptr;
    QTimer m_lockProbeTimer;
    QTimer m_lerpLockPollTimer;
    QString m_sessionPath;
    int m_probeRetriesLeft = 0;
    bool m_started = false;
    bool m_managerConnected = false;
    bool m_compositorLocked = false;
    bool m_logindLocked = false;
    bool m_lerpLockActive = false;
    bool m_sleeping = false;
};

} // namespace lerp::shell

#pragma once

#include <QDate>
#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>

namespace lerp::shell {

class HyprClient;
class IdleController;
class NotifDaemon;
class SessionLockMonitor;

struct WellbeingConfig {
    bool screenTimeLimitEnabled = false;
    int screenTimeLimitHours = 8;
    bool screenTimeGrayscale = true;
    bool breakEyesight = false;
    bool breakMovement = false;
    int breakMovementMins = 30;
    bool breakSounds = true;
    bool a11yInvertActive = false;

    bool operator==(const WellbeingConfig&) const = default;
};

class WellbeingService final : public QObject {
    Q_OBJECT

public:
    explicit WellbeingService(IdleController* idle,
                              SessionLockMonitor* sessionLock,
                              NotifDaemon* notif,
                              HyprClient* hypr,
                              QObject* parent = nullptr);
    ~WellbeingService() override;

    void start();
    void stop();

    void setConfig(const WellbeingConfig& config);
    void setPlaySoundCallback(std::function<void()> callback);

    [[nodiscard]] const WellbeingConfig& config() const noexcept { return m_config; }
    [[nodiscard]] int activeMinutesToday() const noexcept { return m_activeMinutesToday; }
    [[nodiscard]] bool isGrayscaleActive() const noexcept { return m_grayscaleApplied; }
    [[nodiscard]] bool isPaused() const noexcept { return m_dpmsOff || m_sessionLocked || m_sleeping; }

signals:
    void activeMinutesChanged(int minutes);

private slots:
    void onTick();
    void onDpmsChanged(bool off);
    void onLockedChanged(bool locked);
    void onSleepingChanged(bool sleeping);

private:
    [[nodiscard]] bool isAnyFeatureEnabled() const noexcept;
    [[nodiscard]] bool isLimitReached() const noexcept;
    void updateTimerState();
    void rolloverDateIfNeeded();
    void evaluateScreenTimeLimit(bool deferGrayscale = false);
    void syncGrayscale(bool forceApply = false);
    void setGrayscaleShader(bool enable, bool synchronous = false);
    void sendNotification(const QString& icon, const QString& summary, const QString& body);

    void loadState();
    void saveState() const;
    [[nodiscard]] bool ensureGrayscaleShaderFile() const;
    [[nodiscard]] QString stateDirPath() const;
    [[nodiscard]] QString stateFilePath() const;
    [[nodiscard]] QString grayscaleShaderPath() const;

    IdleController* m_idle = nullptr;
    SessionLockMonitor* m_sessionLock = nullptr;
    NotifDaemon* m_notif = nullptr;
    HyprClient* m_hypr = nullptr;
    std::function<void()> m_playSound;

    WellbeingConfig m_config{};
    QTimer m_tickTimer;
    QTimer m_grayscaleResyncTimer;
    QDate m_currentDate;

    int m_activeMinutesToday = 0;
    int m_eyesightMinutes = 0;
    int m_movementMinutes = 0;
    bool m_started = false;
    bool m_dpmsOff = false;
    bool m_sessionLocked = false;
    bool m_sleeping = false;
    bool m_limitNotifiedToday = false;
    bool m_grayscaleApplied = false;
};

} // namespace lerp::shell

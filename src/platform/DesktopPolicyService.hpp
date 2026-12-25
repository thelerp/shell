#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <atomic>
#include <cstddef>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

namespace lerp::shell {

class HyprClient;

struct DesktopPolicyConfig {
    // Night Light scheduler
    QString nightSchedule = QStringLiteral("manual"); // "manual", "sunset", "custom"
    int nightStartHour = 21;
    int nightEndHour = 7;

    // Privacy auto-cleanup housekeeping
    bool fileHistoryEnabled = true;
    int fileHistoryDays = 0; // 0 = keep forever when enabled
    bool autoEmptyTrash = false;
    bool autoDeleteTemp = false;
    int autoDeleteDays = 30;

    // Per-window keyboard layout
    bool kbSwitchPerWindow = false;
    QString kbLayout;

    bool operator==(const DesktopPolicyConfig&) const = default;
};

// Bounded LRU state tracker for per-window XKB layout persistence.
class PerWindowLayoutTracker {
public:
    static constexpr std::size_t kMaxTrackedWindows = 256;

    void setCurrentLayout(int layoutIdx) noexcept;
    [[nodiscard]] int currentLayout() const noexcept { return m_currentLayout; }
    [[nodiscard]] const QString& activeWindow() const noexcept { return m_activeWindow; }
    [[nodiscard]] std::size_t size() const noexcept { return m_entries.size(); }
    [[nodiscard]] std::optional<int> savedLayout(const QString& addr) const;

    void recordWindowLayout(const QString& addr, int layoutIdx);
    [[nodiscard]] std::optional<int> onWindowFocused(const QString& addr);
    void onWindowClosed(const QString& addr);
    void clear();

private:
    void touchOrInsert(const QString& addr, int layoutIdx);

    std::list<QString> m_lru;
    std::unordered_map<QString, std::pair<int, std::list<QString>::iterator>> m_entries;
    QString m_activeWindow;
    int m_currentLayout = 0;
};

class DesktopPolicyService final : public QObject {
    Q_OBJECT

public:
    explicit DesktopPolicyService(HyprClient* hypr, QObject* parent = nullptr);
    ~DesktopPolicyService() override;

    void start();
    void stop();

    void setConfig(const DesktopPolicyConfig& config);
    void setNightLightCallback(std::function<void(bool enabled)> callback);

    [[nodiscard]] const DesktopPolicyConfig& config() const noexcept { return m_config; }
    [[nodiscard]] bool isNightTimerActive() const noexcept { return m_nightTimer.isActive(); }
    [[nodiscard]] bool isHousekeepingScheduled() const noexcept {
        return m_housekeepingInitTimer.isActive() || m_housekeepingPeriodicTimer.isActive();
    }

    // Evaluate night schedule at an explicit local timestamp (also used by tests).
    void evaluateNightLightAt(const QDateTime& localNow);

    // Pure testable static helpers.
    [[nodiscard]] static bool isInsideNightWindow(int currentMinuteOfDay,
                                                  const QString& schedule,
                                                  int startHour,
                                                  int endHour,
                                                  int dayOfYear);

    [[nodiscard]] static QByteArray pruneRecentXbel(const QByteArray& xml,
                                                    const QDateTime& cutoffUtc,
                                                    bool clearAll = false);

    [[nodiscard]] static int pruneOldTrashEntries(const QString& trashDir,
                                                  const QDateTime& cutoffUtc);

    [[nodiscard]] static int pruneOldFilesInDir(const QString& dir,
                                                const QDateTime& cutoffUtc);

    [[nodiscard]] static int resolveLayoutIndex(const QString& layoutName,
                                                const QStringList& configuredLayouts);

private slots:
    void onNightTick();
    void onHousekeepingTick();
    void onActiveWindowAddressChanged(const QString& address);
    void onWindowClosed(const QString& address);
    void onActiveLayoutChanged(const QString& keyboardName, const QString& layoutName);

private:
    [[nodiscard]] bool isNightScheduleActive() const noexcept;
    [[nodiscard]] bool isHousekeepingActive() const noexcept;
    void syncNightScheduler(bool resetState);
    void syncHousekeepingScheduler();
    void runHousekeepingAsync();
    void queryDeviceLayoutIndexAsync(const QString& keyboardName,
                                     const QString& layoutName,
                                     const QString& activeWindowAddr);
    static QStringList parseConfiguredLayouts(const QString& kbLayout);

    HyprClient* m_hypr = nullptr;
    DesktopPolicyConfig m_config{};
    std::function<void(bool enabled)> m_nightLightCallback;

    QTimer m_nightTimer;
    std::optional<bool> m_lastScheduledNightState;

    QTimer m_housekeepingInitTimer;
    QTimer m_housekeepingPeriodicTimer;
    std::shared_ptr<std::atomic<bool>> m_housekeepingInFlight;

    PerWindowLayoutTracker m_layoutTracker;
    QStringList m_configuredLayouts;
    QHash<QString, int> m_learnedLayoutIndices;
    QElapsedTimer m_monoClock;
    qint64 m_suppressLayoutRecordUntilMs = 0;

    bool m_started = false;
};

} // namespace lerp::shell

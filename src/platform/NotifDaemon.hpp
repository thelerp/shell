#pragma once

#include <QByteArray>
#include <QDBusConnection>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>
#include <QVector>

#include <functional>

namespace lerp::shell {

struct NotifAction {
    QString key;
    QString label;
    bool operator==(const NotifAction&) const = default;
};

struct NotificationItem {
    quint32 id = 0;
    QString appName;
    QString desktopEntry;
    QString appIcon;
    QString summary;
    QString body;
    QVector<NotifAction> actions;
    int urgency = 1; // 0=low, 1=normal, 2=critical
    bool transient = false;
    bool resident = false;
    int timeoutMs = 5000;
    qint64 timestampMs = 0;
    QString imagePath;
    QImage image;
};

class NotifDaemon : public QObject {
    Q_OBJECT

public:
    static constexpr int kMaxActiveToasts = 4;
    static constexpr int kMaxHistory = 60;
    static constexpr int kDefaultTimeoutMs = 5000;
    static constexpr int kMinTimeoutMs = 1000;
    static constexpr int kMaxTimeoutMs = 60000;

    static constexpr quint32 kReasonExpired = 1;
    static constexpr quint32 kReasonDismissed = 2;
    static constexpr quint32 kReasonClosed = 3;

    explicit NotifDaemon(QObject* parent = nullptr);
    ~NotifDaemon() override;

    [[nodiscard]] bool start(const QDBusConnection& bus = QDBusConnection::sessionBus());
    void stop();
    [[nodiscard]] bool isRunning() const noexcept { return m_running; }

    [[nodiscard]] bool dnd() const noexcept { return m_dnd; }
    void setDnd(bool on);

    [[nodiscard]] const QStringList& mutedApps() const noexcept { return m_mutedApps; }
    void setMutedApps(const QStringList& mutedApps);

    [[nodiscard]] bool screenLocked() const noexcept { return m_screenLocked; }
    void setScreenLocked(bool locked);

    [[nodiscard]] bool lockScreenNotifications() const noexcept { return m_lockScreenNotifications; }
    void setLockScreenNotifications(bool enabled);

    void setScreenLockProbe(std::function<bool()> probe);

    [[nodiscard]] static bool isAppMuted(const QString& appName,
                                         const QString& desktopEntry,
                                         const QStringList& mutedApps);

    [[nodiscard]] const QVector<NotificationItem>& activeToasts() const noexcept {
        return m_toasts;
    }
    [[nodiscard]] const QVector<NotificationItem>& history() const noexcept {
        return m_history;
    }

    quint32 pushNotification(const QString& appName,
                             quint32 replacesId,
                             const QString& appIcon,
                             const QString& summary,
                             const QString& body,
                             const QStringList& actions = {},
                             const QVariantMap& hints = {},
                             int expireTimeout = -1);

    void closeNotification(quint32 id, quint32 reason = kReasonClosed);
    void dismissToast(quint32 id);
    void invokeAction(quint32 id, const QString& actionKey);
    void removeHistory(quint32 id);
    void removeHistoryIds(const QVector<quint32>& ids);
    void clearHistory();

    [[nodiscard]] static QImage decodeImageData(int width,
                                                int height,
                                                int rowstride,
                                                bool hasAlpha,
                                                int bitsPerSample,
                                                int channels,
                                                const QByteArray& data);

    [[nodiscard]] static QImage decodeImageHint(const QVariant& value);

signals:
    void toastsChanged();
    void historyChanged();
    void dndChanged(bool dnd);
    void mutedAppsChanged();
    void screenLockedChanged(bool locked);
    void lockScreenNotificationsChanged(bool enabled);
    void notificationClosed(quint32 id, quint32 reason);
    void actionInvoked(quint32 id, const QString& key);

private slots:
    void onExpiryTimeout();

private:
    [[nodiscard]] quint32 allocateId(quint32 replacesId);
    [[nodiscard]] NotificationItem* findToast(quint32 id);
    [[nodiscard]] NotificationItem* findHistory(quint32 id);
    void updateToastDeadline(quint32 id, int timeoutMs);
    void scheduleNextExpiry();
    [[nodiscard]] bool effectiveScreenLocked() const;

    QDBusConnection m_bus{QString()};
    QElapsedTimer m_clock;
    QTimer m_expiryTimer;
    QVector<NotificationItem> m_toasts;
    QVector<NotificationItem> m_history;
    QHash<quint32, qint64> m_toastDeadlinesMs;
    QStringList m_mutedApps;
    std::function<bool()> m_screenLockProbe;
    quint32 m_nextId = 1;
    bool m_dnd = false;
    bool m_screenLocked = false;
    bool m_lockScreenNotifications = true;
    bool m_running = false;
};

} // namespace lerp::shell

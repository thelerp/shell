#include "platform/NotifDaemon.hpp"

#include <QDBusAbstractAdaptor>
#include <QDBusArgument>
#include <QDBusVariant>
#include <QDateTime>

#include <algorithm>
#include <cstring>
#include <limits>

namespace lerp::shell {

namespace {

constexpr auto kNotifService = "org.freedesktop.Notifications";
constexpr auto kNotifPath = "/org/freedesktop/Notifications";
constexpr int kMaxImageDimension = 4096;
constexpr qsizetype kMaxRowStride = static_cast<qsizetype>(kMaxImageDimension) * 4 * 4;

QVariant unwrapVariant(const QVariant& value) {
    if (value.typeId() == qMetaTypeId<QDBusVariant>()) {
        return value.value<QDBusVariant>().variant();
    }
    return value;
}

int parseUrgencyHint(const QVariantMap& hints) {
    const auto it = hints.find(QStringLiteral("urgency"));
    if (it == hints.end()) {
        return 1;
    }
    bool ok = false;
    const int value = unwrapVariant(*it).toInt(&ok);
    if (!ok) {
        return 1;
    }
    return std::clamp(value, 0, 2);
}

bool parseBoolHint(const QVariantMap& hints, const QString& key) {
    const auto it = hints.find(key);
    if (it == hints.end()) {
        return false;
    }
    return unwrapVariant(*it).toBool();
}

QString parseImagePathHint(const QVariantMap& hints) {
    for (const QString& key :
         {QStringLiteral("image-path"), QStringLiteral("image_path")}) {
        if (const auto it = hints.find(key); it != hints.end()) {
            const QString path = unwrapVariant(*it).toString();
            if (!path.isEmpty()) {
                return path;
            }
        }
    }
    return {};
}

QString parseDesktopEntryHint(const QVariantMap& hints) {
    for (const QString& key :
         {QStringLiteral("desktop-entry"), QStringLiteral("desktop_entry")}) {
        if (const auto it = hints.find(key); it != hints.end()) {
            const QString entry = unwrapVariant(*it).toString().trimmed();
            if (!entry.isEmpty()) {
                return entry;
            }
        }
    }
    return {};
}

QString normalizeAppToken(const QString& raw) {
    QString s = raw.trimmed();
    if (s.endsWith(QLatin1String(".desktop"), Qt::CaseInsensitive)) {
        s.chop(8);
        s = s.trimmed();
    }
    return s.toLower();
}

QImage parseImageDataHints(const QVariantMap& hints) {
    for (const QString& key : {QStringLiteral("image-data"),
                               QStringLiteral("image_data"),
                               QStringLiteral("icon_data")}) {
        if (const auto it = hints.find(key); it != hints.end()) {
            QImage img = NotifDaemon::decodeImageHint(*it);
            if (!img.isNull()) {
                return img;
            }
        }
    }
    return {};
}

int resolveTimeoutMs(int expireTimeout, int urgency) {
    if (expireTimeout < 0) {
        return urgency == 2 ? 0 : NotifDaemon::kDefaultTimeoutMs;
    }
    if (expireTimeout == 0) {
        return 0;
    }
    return std::clamp(expireTimeout, NotifDaemon::kMinTimeoutMs, NotifDaemon::kMaxTimeoutMs);
}

class NotificationsAdaptor final : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")

public:
    explicit NotificationsAdaptor(NotifDaemon* owner)
        : QDBusAbstractAdaptor(owner)
        , m_owner(owner) {
        connect(owner, &NotifDaemon::notificationClosed, this,
                &NotificationsAdaptor::NotificationClosed);
        connect(owner, &NotifDaemon::actionInvoked, this,
                &NotificationsAdaptor::ActionInvoked);
    }

public slots:
    QStringList GetCapabilities() {
        return {
            QStringLiteral("body"),
            QStringLiteral("body-markup"),
            QStringLiteral("actions"),
            QStringLiteral("icon-static"),
            QStringLiteral("persistence"),
        };
    }

    QString GetServerInformation(QString& vendor, QString& version, QString& specVersion) {
        vendor = QStringLiteral("Lerp");
        version = QStringLiteral("0.1.0");
        specVersion = QStringLiteral("1.2");
        return QStringLiteral("lerp-shell");
    }

    quint32 Notify(const QString& appName,
                   quint32 replacesId,
                   const QString& appIcon,
                   const QString& summary,
                   const QString& body,
                   const QStringList& actions,
                   const QVariantMap& hints,
                   int expireTimeout) {
        return m_owner->pushNotification(appName, replacesId, appIcon, summary, body, actions,
                                         hints, expireTimeout);
    }

    void CloseNotification(quint32 id) {
        m_owner->closeNotification(id, NotifDaemon::kReasonClosed);
    }

signals:
    void NotificationClosed(quint32 id, quint32 reason);
    void ActionInvoked(quint32 id, const QString& actionKey);

private:
    NotifDaemon* m_owner = nullptr;
};

} // namespace

NotifDaemon::NotifDaemon(QObject* parent)
    : QObject(parent) {
    m_clock.start();
    m_expiryTimer.setSingleShot(true);
    connect(&m_expiryTimer, &QTimer::timeout, this, &NotifDaemon::onExpiryTimeout);
    new NotificationsAdaptor(this);
}

NotifDaemon::~NotifDaemon() {
    stop();
}

bool NotifDaemon::start(const QDBusConnection& bus) {
    stop();
    if (!bus.isConnected()) {
        return false;
    }
    m_bus = bus;

    if (!m_bus.registerObject(QLatin1StringView(kNotifPath), this,
                              QDBusConnection::ExportAdaptors)) {
        return false;
    }
    if (!m_bus.registerService(QLatin1StringView(kNotifService))) {
        m_bus.unregisterObject(QLatin1StringView(kNotifPath));
        return false;
    }

    m_running = true;
    return true;
}

void NotifDaemon::stop() {
    if (!m_running) {
        return;
    }
    m_running = false;
    m_expiryTimer.stop();
    m_bus.unregisterObject(QLatin1StringView(kNotifPath));
    m_bus.unregisterService(QLatin1StringView(kNotifService));
}

void NotifDaemon::setDnd(bool on) {
    if (m_dnd == on) {
        return;
    }
    m_dnd = on;
    emit dndChanged(m_dnd);
}

void NotifDaemon::setMutedApps(const QStringList& mutedApps) {
    if (m_mutedApps == mutedApps) {
        return;
    }
    m_mutedApps = mutedApps;
    emit mutedAppsChanged();
}

void NotifDaemon::setScreenLocked(bool locked) {
    if (m_screenLocked == locked) {
        return;
    }
    m_screenLocked = locked;
    emit screenLockedChanged(m_screenLocked);
}

void NotifDaemon::setLockScreenNotifications(bool enabled) {
    if (m_lockScreenNotifications == enabled) {
        return;
    }
    m_lockScreenNotifications = enabled;
    emit lockScreenNotificationsChanged(m_lockScreenNotifications);
}

void NotifDaemon::setScreenLockProbe(std::function<bool()> probe) {
    m_screenLockProbe = std::move(probe);
}

bool NotifDaemon::isAppMuted(const QString& appName,
                             const QString& desktopEntry,
                             const QStringList& mutedApps) {
    if (mutedApps.isEmpty()) {
        return false;
    }
    const QString normApp = normalizeAppToken(appName);
    const QString normDesktop = normalizeAppToken(desktopEntry);
    if (normApp.isEmpty() && normDesktop.isEmpty()) {
        return false;
    }
    for (const QString& entry : mutedApps) {
        const QString normMuted = normalizeAppToken(entry);
        if (normMuted.isEmpty()) {
            continue;
        }
        if ((!normApp.isEmpty() && normMuted == normApp)
            || (!normDesktop.isEmpty() && normMuted == normDesktop)) {
            return true;
        }
    }
    return false;
}

bool NotifDaemon::effectiveScreenLocked() const {
    return m_screenLocked || (m_screenLockProbe && m_screenLockProbe());
}

quint32 NotifDaemon::pushNotification(const QString& appName,
                                      quint32 replacesId,
                                      const QString& appIcon,
                                      const QString& summary,
                                      const QString& body,
                                      const QStringList& actions,
                                      const QVariantMap& hints,
                                      int expireTimeout) {
    const quint32 id = allocateId(replacesId);

    NotificationItem item;
    item.id = id;
    item.appName = appName;
    item.desktopEntry = parseDesktopEntryHint(hints);
    item.appIcon = appIcon;
    item.summary = summary;
    item.body = body;
    item.actions.reserve(actions.size() / 2);
    for (qsizetype i = 0; i + 1 < actions.size(); i += 2) {
        item.actions.push_back(NotifAction{actions[i], actions[i + 1]});
    }
    item.urgency = parseUrgencyHint(hints);
    item.transient = parseBoolHint(hints, QStringLiteral("transient"));
    item.resident = parseBoolHint(hints, QStringLiteral("resident"));
    item.timeoutMs = resolveTimeoutMs(expireTimeout, item.urgency);
    item.timestampMs = QDateTime::currentMSecsSinceEpoch();
    item.imagePath = parseImagePathHint(hints);
    item.image = parseImageDataHints(hints);

    const bool appMuted = isAppMuted(item.appName, item.desktopEntry, m_mutedApps);
    const bool lockSuppressed = effectiveScreenLocked() && !m_lockScreenNotifications;
    const bool allowToast = !appMuted && !lockSuppressed && (!m_dnd || item.urgency == 2);

    QVector<quint32> evictedToastIds;
    bool toastUpdated = false;
    if (NotificationItem* existingToast = findToast(id); existingToast != nullptr) {
        if (allowToast) {
            *existingToast = item;
            updateToastDeadline(id, item.timeoutMs);
        } else {
            m_toasts.removeIf([id](const NotificationItem& existing) { return existing.id == id; });
            m_toastDeadlinesMs.remove(id);
        }
        toastUpdated = true;
    } else if (allowToast) {
        m_toasts.prepend(item);
        updateToastDeadline(id, item.timeoutMs);
        while (m_toasts.size() > kMaxActiveToasts) {
            const quint32 evictedId = m_toasts.back().id;
            m_toastDeadlinesMs.remove(evictedId);
            evictedToastIds.push_back(evictedId);
            m_toasts.pop_back();
        }
        toastUpdated = true;
    }

    if (toastUpdated) {
        scheduleNextExpiry();
    }

    bool historyUpdated = false;
    if (!item.transient) {
        if (NotificationItem* existingHistory = findHistory(id); existingHistory != nullptr) {
            *existingHistory = item;
        } else {
            m_history.prepend(item);
            while (m_history.size() > kMaxHistory) {
                m_history.pop_back();
            }
        }
        historyUpdated = true;
    } else if (replacesId != 0) {
        const qsizetype removed = m_history.removeIf(
            [id](const NotificationItem& existing) { return existing.id == id; });
        historyUpdated = removed > 0;
    }

    if (toastUpdated) {
        emit toastsChanged();
    }
    if (historyUpdated) {
        emit historyChanged();
    }
    for (const quint32 evictedId : evictedToastIds) {
        emit notificationClosed(evictedId, kReasonExpired);
    }
    if (!allowToast && item.transient) {
        emit notificationClosed(id, kReasonDismissed);
    }
    return id;
}

void NotifDaemon::closeNotification(quint32 id, quint32 reason) {
    const qsizetype removedToasts = m_toasts.removeIf(
        [id](const NotificationItem& item) { return item.id == id; });
    qsizetype removedHistory = 0;
    if (reason == kReasonClosed) {
        removedHistory = m_history.removeIf(
            [id](const NotificationItem& item) { return item.id == id; });
    }
    if (removedToasts == 0 && removedHistory == 0) {
        return;
    }
    if (removedToasts > 0) {
        m_toastDeadlinesMs.remove(id);
        scheduleNextExpiry();
        emit toastsChanged();
    }
    if (removedHistory > 0) {
        emit historyChanged();
    }
    emit notificationClosed(id, reason);
}

void NotifDaemon::dismissToast(quint32 id) {
    closeNotification(id, kReasonDismissed);
}

void NotifDaemon::invokeAction(quint32 id, const QString& actionKey) {
    if (actionKey.isEmpty()) {
        return;
    }

    const NotificationItem* toast = findToast(id);
    const NotificationItem* hist = toast != nullptr ? nullptr : findHistory(id);
    if (toast == nullptr && hist == nullptr) {
        return;
    }

    const bool dismissAfter = toast != nullptr && !toast->resident;
    emit actionInvoked(id, actionKey);
    if (dismissAfter) {
        dismissToast(id);
    }
}

void NotifDaemon::removeHistory(quint32 id) {
    const qsizetype removed = m_history.removeIf(
        [id](const NotificationItem& item) { return item.id == id; });
    if (removed > 0) {
        emit historyChanged();
    }
}

void NotifDaemon::removeHistoryIds(const QVector<quint32>& ids) {
    if (ids.isEmpty() || m_history.isEmpty()) {
        return;
    }
    const qsizetype removed = m_history.removeIf(
        [&ids](const NotificationItem& item) { return ids.contains(item.id); });
    if (removed > 0) {
        emit historyChanged();
    }
}

void NotifDaemon::clearHistory() {
    if (m_history.isEmpty()) {
        return;
    }
    m_history.clear();
    emit historyChanged();
}

QImage NotifDaemon::decodeImageData(int width,
                                    int height,
                                    int rowstride,
                                    bool hasAlpha,
                                    int bitsPerSample,
                                    int channels,
                                    const QByteArray& data) {
    if (width <= 0 || height <= 0 || width > kMaxImageDimension || height > kMaxImageDimension) {
        return {};
    }
    if (bitsPerSample != 8) {
        return {};
    }

    QImage::Format format = QImage::Format_Invalid;
    if (hasAlpha && channels == 4) {
        format = QImage::Format_RGBA8888;
    } else if (!hasAlpha && channels == 3) {
        format = QImage::Format_RGB888;
    } else if (!hasAlpha && channels == 4) {
        format = QImage::Format_RGBX8888;
    } else {
        return {};
    }

    const qsizetype minRowBytes = static_cast<qsizetype>(width) * channels;
    if (rowstride < minRowBytes || rowstride > kMaxRowStride) {
        return {};
    }

    const qsizetype requiredBytes =
        static_cast<qsizetype>(height - 1) * rowstride + minRowBytes;
    if (data.size() < requiredBytes) {
        return {};
    }

    QImage image(width, height, format);
    if (image.isNull()) {
        return {};
    }

    const char* src = data.constData();
    for (int y = 0; y < height; ++y) {
        std::memcpy(image.scanLine(y), src + static_cast<qsizetype>(y) * rowstride,
                    static_cast<size_t>(minRowBytes));
    }
    constexpr int kMaxStoredImageDim = 256;
    if (image.width() > kMaxStoredImageDim || image.height() > kMaxStoredImageDim) {
        return image.scaled(kMaxStoredImageDim, kMaxStoredImageDim,
                            Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return image;
}

QImage NotifDaemon::decodeImageHint(const QVariant& value) {
    const QVariant unwrapped = unwrapVariant(value);
    if (!unwrapped.canConvert<QDBusArgument>()) {
        return {};
    }

    const auto arg = unwrapped.value<QDBusArgument>();
    if (arg.currentType() != QDBusArgument::StructureType) {
        return {};
    }

    int width = 0;
    int height = 0;
    int rowstride = 0;
    bool hasAlpha = false;
    int bitsPerSample = 0;
    int channels = 0;
    QByteArray data;

    arg.beginStructure();
    arg >> width >> height >> rowstride >> hasAlpha >> bitsPerSample >> channels >> data;
    arg.endStructure();

    return decodeImageData(width, height, rowstride, hasAlpha, bitsPerSample, channels, data);
}

void NotifDaemon::onExpiryTimeout() {
    const qint64 now = m_clock.elapsed();
    QVector<quint32> expiredIds;

    m_toasts.removeIf([&](const NotificationItem& item) {
        const auto it = m_toastDeadlinesMs.find(item.id);
        if (it != m_toastDeadlinesMs.end() && it.value() <= now) {
            expiredIds.push_back(item.id);
            m_toastDeadlinesMs.erase(it);
            return true;
        }
        return false;
    });

    scheduleNextExpiry();

    if (!expiredIds.isEmpty()) {
        emit toastsChanged();
        for (const quint32 id : expiredIds) {
            emit notificationClosed(id, kReasonExpired);
        }
    }
}

quint32 NotifDaemon::allocateId(quint32 replacesId) {
    if (replacesId != 0) {
        if (replacesId >= m_nextId && replacesId < std::numeric_limits<quint32>::max()) {
            m_nextId = replacesId + 1;
        }
        return replacesId;
    }

    quint32 candidate = m_nextId == 0 ? 1 : m_nextId;
    while (candidate == 0 || findToast(candidate) != nullptr || findHistory(candidate) != nullptr) {
        ++candidate;
    }
    m_nextId = candidate == std::numeric_limits<quint32>::max() ? 1 : candidate + 1;
    return candidate;
}

NotificationItem* NotifDaemon::findToast(quint32 id) {
    for (auto& item : m_toasts) {
        if (item.id == id) {
            return &item;
        }
    }
    return nullptr;
}

NotificationItem* NotifDaemon::findHistory(quint32 id) {
    for (auto& item : m_history) {
        if (item.id == id) {
            return &item;
        }
    }
    return nullptr;
}

void NotifDaemon::updateToastDeadline(quint32 id, int timeoutMs) {
    if (timeoutMs > 0) {
        m_toastDeadlinesMs.insert(id, m_clock.elapsed() + timeoutMs);
    } else {
        m_toastDeadlinesMs.remove(id);
    }
}

void NotifDaemon::scheduleNextExpiry() {
    if (m_toastDeadlinesMs.isEmpty()) {
        m_expiryTimer.stop();
        return;
    }

    qint64 soonest = std::numeric_limits<qint64>::max();
    for (auto it = m_toastDeadlinesMs.cbegin(); it != m_toastDeadlinesMs.cend(); ++it) {
        soonest = std::min(soonest, it.value());
    }

    const qint64 remaining = std::max<qint64>(0, soonest - m_clock.elapsed());
    const int delayMs = static_cast<int>(
        std::min<qint64>(remaining, std::numeric_limits<int>::max()));
    m_expiryTimer.start(delayMs);
}

} // namespace lerp::shell

#include "NotifDaemon.moc"

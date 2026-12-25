#include "platform/MprisClient.hpp"

#include <QDBusArgument>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusReply>
#include <QStringList>

namespace lerp::shell {

namespace {

constexpr auto kMprisPrefix = "org.mpris.MediaPlayer2.";
constexpr auto kMprisPath = "/org/mpris/MediaPlayer2";
constexpr auto kPlayerIface = "org.mpris.MediaPlayer2.Player";
constexpr auto kPropsIface = "org.freedesktop.DBus.Properties";
constexpr auto kDBusService = "org.freedesktop.DBus";
constexpr auto kDBusPath = "/org/freedesktop/DBus";

QString extractArtist(const QVariant& value) {
    if (value.typeId() == QMetaType::QStringList) {
        return value.toStringList().join(QStringLiteral(", "));
    }
    return value.toString();
}

} // namespace

MprisClient::MprisClient(QObject* parent)
    : QObject(parent) {
    m_serviceWatcher.setWatchMode(QDBusServiceWatcher::WatchForUnregistration);
    connect(&m_serviceWatcher, &QDBusServiceWatcher::serviceUnregistered, this,
            &MprisClient::onServiceUnregistered);
}

MprisClient::~MprisClient() {
    stop();
}

bool MprisClient::start(const QDBusConnection& bus) {
    stop();
    if (!bus.isConnected()) {
        return false;
    }

    m_bus = bus;
    m_serviceWatcher.setConnection(m_bus);
    m_running = true;

    // QDBusServiceWatcher only watches exact names; subscribe to NameOwnerChanged for prefix discovery.
    m_bus.connect(QLatin1StringView(kDBusService), QLatin1StringView(kDBusPath),
                  QLatin1StringView(kDBusService), QStringLiteral("NameOwnerChanged"), this,
                  SLOT(onNameOwnerChanged(QString, QString, QString)));

    if (auto* iface = m_bus.interface()) {
        const QDBusReply<QStringList> names = iface->registeredServiceNames();
        if (names.isValid()) {
            for (const QString& service : names.value()) {
                if (service.startsWith(QLatin1StringView(kMprisPrefix))) {
                    trackPlayer(service);
                }
            }
        }
    }
    return true;
}

void MprisClient::stop() {
    if (!m_running) {
        return;
    }
    m_running = false;
    m_bus.disconnect(QLatin1StringView(kDBusService), QLatin1StringView(kDBusPath),
                     QLatin1StringView(kDBusService), QStringLiteral("NameOwnerChanged"), this,
                     SLOT(onNameOwnerChanged(QString, QString, QString)));
    m_serviceWatcher.setWatchedServices({});
    if (!m_players.isEmpty()) {
        m_players.clear();
        emit stateChanged();
    }
}

PlayerState MprisClient::activePlayer() const {
    for (const auto& player : m_players) {
        if (player.playbackStatus == QLatin1StringView("Playing")) {
            return player;
        }
    }
    for (const auto& player : m_players) {
        if (player.playbackStatus == QLatin1StringView("Paused")) {
            return player;
        }
    }
    return m_players.isEmpty() ? PlayerState{} : m_players.first();
}

bool MprisClient::isPlaying() const {
    return activePlayer().playbackStatus == QLatin1StringView("Playing");
}

void MprisClient::playPause() {
    invokePlayerMethod(QStringLiteral("PlayPause"));
}

void MprisClient::next() {
    invokePlayerMethod(QStringLiteral("Next"));
}

void MprisClient::previous() {
    invokePlayerMethod(QStringLiteral("Previous"));
}

void MprisClient::onNameOwnerChanged(const QString& name,
                                     const QString& oldOwner,
                                     const QString& newOwner) {
    if (!name.startsWith(QLatin1StringView(kMprisPrefix))) {
        return;
    }
    if (!newOwner.isEmpty() && oldOwner.isEmpty()) {
        trackPlayer(name);
    } else if (newOwner.isEmpty()) {
        untrackPlayer(name);
    }
}

void MprisClient::onServiceUnregistered(const QString& service) {
    untrackPlayer(service);
}

void MprisClient::onPropertiesChanged(const QString& interfaceName,
                                      const QVariantMap& changedProperties,
                                      const QStringList&) {
    if (interfaceName != QLatin1StringView(kPlayerIface)) {
        return;
    }
    for (const auto& player : m_players) {
        fetchPlayerState(player.service);
    }
    Q_UNUSED(changedProperties);
}

void MprisClient::trackPlayer(const QString& service) {
    if (findPlayer(service) != nullptr) {
        return;
    }
    PlayerState state;
    state.service = service;
    m_players.push_back(std::move(state));

    m_serviceWatcher.addWatchedService(service);
    m_bus.connect(service, QLatin1StringView(kMprisPath), QLatin1StringView(kPropsIface),
                  QStringLiteral("PropertiesChanged"), this,
                  SLOT(onPropertiesChanged(QString, QVariantMap, QStringList)));

    fetchPlayerState(service);
}

void MprisClient::untrackPlayer(const QString& service) {
    const qsizetype before = m_players.size();
    m_players.removeIf([&](const PlayerState& p) { return p.service == service; });
    if (m_players.size() != before) {
        m_serviceWatcher.removeWatchedService(service);
        emit stateChanged();
    }
}

void MprisClient::fetchPlayerState(const QString& service) {
    if (!m_bus.isConnected()) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(
        service, QLatin1StringView(kMprisPath), QLatin1StringView(kPropsIface),
        QStringLiteral("GetAll"));
    call << QString::fromLatin1(kPlayerIface);

    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, service, watcher]() {
        watcher->deleteLater();
        const QDBusPendingReply<QVariantMap> reply = *watcher;
        if (reply.isError()) {
            return;
        }
        if (PlayerState* player = findPlayer(service)) {
            applyProperties(*player, reply.value());
            emit stateChanged();
        }
    });
}

void MprisClient::applyProperties(PlayerState& player, const QVariantMap& props) {
    if (const auto it = props.find(QStringLiteral("PlaybackStatus")); it != props.end()) {
        player.playbackStatus = it->toString();
    }
    if (const auto it = props.find(QStringLiteral("Metadata")); it != props.end()) {
        const QVariantMap meta = qdbus_cast<QVariantMap>(*it);
        player.title = meta.value(QStringLiteral("xesam:title")).toString();
        player.artist = extractArtist(meta.value(QStringLiteral("xesam:artist")));
        player.album = meta.value(QStringLiteral("xesam:album")).toString();
        player.artUrl = meta.value(QStringLiteral("mpris:artUrl")).toString();
    }
}

void MprisClient::invokePlayerMethod(const QString& method) {
    const PlayerState active = activePlayer();
    if (active.service.isEmpty() || !m_bus.isConnected()) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(
        active.service, QLatin1StringView(kMprisPath), QLatin1StringView(kPlayerIface), method);
    m_bus.asyncCall(call);
}

PlayerState* MprisClient::findPlayer(const QString& service) {
    for (auto& player : m_players) {
        if (player.service == service) {
            return &player;
        }
    }
    return nullptr;
}

} // namespace lerp::shell

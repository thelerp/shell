#pragma once

#include <QDBusConnection>
#include <QDBusServiceWatcher>
#include <QObject>
#include <QString>
#include <QVariantMap>
#include <QVector>

namespace lerp::shell {

struct PlayerState {
    QString service;
    QString playbackStatus;
    QString title;
    QString artist;
    QString album;
    QString artUrl;
};

class MprisClient : public QObject {
    Q_OBJECT

public:
    explicit MprisClient(QObject* parent = nullptr);
    ~MprisClient() override;

    [[nodiscard]] bool start(const QDBusConnection& bus = QDBusConnection::sessionBus());
    void stop();

    [[nodiscard]] bool isRunning() const noexcept { return m_running; }
    [[nodiscard]] bool hasPlayer() const noexcept { return !m_players.isEmpty(); }
    [[nodiscard]] const QVector<PlayerState>& players() const noexcept { return m_players; }
    [[nodiscard]] PlayerState activePlayer() const;
    [[nodiscard]] bool isPlaying() const;

    void playPause();
    void next();
    void previous();

signals:
    void stateChanged();

private slots:
    void onNameOwnerChanged(const QString& name, const QString& oldOwner, const QString& newOwner);
    void onServiceUnregistered(const QString& service);
    void onPropertiesChanged(const QString& interfaceName,
                             const QVariantMap& changedProperties,
                             const QStringList& invalidatedProperties);

private:
    void trackPlayer(const QString& service);
    void untrackPlayer(const QString& service);
    void fetchPlayerState(const QString& service);
    void applyProperties(PlayerState& player, const QVariantMap& props);
    void invokePlayerMethod(const QString& method);
    [[nodiscard]] PlayerState* findPlayer(const QString& service);

    QDBusConnection m_bus{QString()};
    QDBusServiceWatcher m_serviceWatcher;
    QVector<PlayerState> m_players;
    bool m_running = false;
};

} // namespace lerp::shell

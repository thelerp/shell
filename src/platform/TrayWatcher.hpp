#pragma once

#include <QByteArray>
#include <QDBusConnection>
#include <QDBusServiceWatcher>
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <unordered_set>

namespace lerp::shell {

struct TrayMenuItem {
    int id = 0;
    bool isSeparator = false;
    bool enabled = true;
    bool visible = true;
    bool checked = false;
    QString label;
    QVector<TrayMenuItem> children;
};

struct TrayItem {
    QString key;
    QString service;
    QString objectPath;
    QString id;
    QString title;
    QString status;
    QString iconName;
    QImage iconPixmap;
    QString toolTip;
    QString menuPath;
};

class TrayWatcher : public QObject {
    Q_OBJECT

public:
    explicit TrayWatcher(QObject* parent = nullptr);
    ~TrayWatcher() override;

    [[nodiscard]] bool start(const QDBusConnection& bus = QDBusConnection::sessionBus());
    void stop();

    [[nodiscard]] bool isRunning() const noexcept { return m_running; }
    [[nodiscard]] const QVector<TrayItem>& items() const noexcept { return m_items; }
    [[nodiscard]] QStringList registeredItems() const;
    [[nodiscard]] bool isHostRegistered() const noexcept { return m_running || !m_hosts.empty(); }
    [[nodiscard]] int protocolVersion() const noexcept { return 0; }

    void activate(const QString& idOrKey, int x, int y);
    void secondaryActivate(const QString& idOrKey, int x, int y);
    void contextMenu(const QString& idOrKey, int x, int y);
    void fetchMenu(const QString& idOrKey,
                   std::function<void(QVector<TrayMenuItem>)> callback);
    void activateMenuItem(const QString& idOrKey, int menuItemId);

    // Decodes SNI network-byte-order (big-endian) ARGB32 pixel buffer into a QImage.
    [[nodiscard]] static QImage decodeIconPixmap(int width, int height, const QByteArray& argbData);

    // Invoked by the org.kde.StatusNotifierWatcher D-Bus adaptor.
    void registerItemFromDBus(const QString& serviceOrPath, const QString& callerService);
    void registerHostFromDBus(const QString& service);

signals:
    void itemsChanged();
    void itemRegistered(const QString& service);
    void itemUnregistered(const QString& service);
    void hostRegistered();

private slots:
    void onServiceUnregistered(const QString& service);
    void onItemSignal();

private:
    void fetchItemProperties(const QString& key);
    void callItemMethod(const QString& idOrKey, const QString& method, int x, int y);
    [[nodiscard]] TrayItem* findItemByKey(const QString& key);
    [[nodiscard]] const TrayItem* findItem(const QString& idOrKey) const;

    QDBusConnection m_bus{QString()};
    QDBusServiceWatcher m_serviceWatcher;
    QVector<TrayItem> m_items;
    std::unordered_set<QString> m_hosts;
    bool m_running = false;
};

} // namespace lerp::shell

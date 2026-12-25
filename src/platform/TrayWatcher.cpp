#include "platform/TrayWatcher.hpp"

#include <QDBusAbstractAdaptor>
#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusReply>
#include <QDBusVariant>
#include <QDateTime>
#include <QtEndian>

namespace lerp::shell {

namespace {

constexpr auto kWatcherService = "org.kde.StatusNotifierWatcher";
constexpr auto kWatcherPath = "/StatusNotifierWatcher";
constexpr auto kItemIface = "org.kde.StatusNotifierItem";
constexpr auto kPropsIface = "org.freedesktop.DBus.Properties";
constexpr auto kDbusMenuIface = "com.canonical.dbusmenu";

QString cleanMenuMnemonic(const QString& raw) {
    QString out;
    out.reserve(raw.size());
    for (int i = 0; i < raw.size(); ++i) {
        if (raw[i] == u'_') {
            if (i + 1 < raw.size() && raw[i + 1] == u'_') {
                out.append(u'_');
                ++i;
            }
            continue;
        }
        out.append(raw[i]);
    }
    return out.trimmed();
}

TrayMenuItem parseDbusMenuNode(const QDBusArgument& arg, int depth = 0) {
    TrayMenuItem item;
    if (depth > 4) return item;
    int id = 0;
    QVariantMap props;
    QVariantList children;
    arg.beginStructure();
    arg >> id >> props >> children;
    arg.endStructure();

    item.id = id;
    const QString type = props.value(QStringLiteral("type")).toString();
    item.isSeparator = (type == QLatin1String("separator"));
    item.visible = props.contains(QStringLiteral("visible"))
        ? props.value(QStringLiteral("visible")).toBool()
        : true;
    item.enabled = props.contains(QStringLiteral("enabled"))
        ? props.value(QStringLiteral("enabled")).toBool()
        : true;
    item.label = cleanMenuMnemonic(props.value(QStringLiteral("label")).toString());
    item.checked = (props.value(QStringLiteral("toggle-state")).toInt() == 1);

    for (const QVariant& childVar : children) {
        if (!childVar.canConvert<QDBusArgument>()) continue;
        TrayMenuItem child = parseDbusMenuNode(childVar.value<QDBusArgument>(), depth + 1);
        if (child.visible && (child.isSeparator || !child.label.isEmpty() || !child.children.isEmpty())) {
            item.children.push_back(std::move(child));
        }
    }
    return item;
}

QImage parseIconPixmapVariant(const QVariant& value) {
    if (!value.canConvert<QDBusArgument>()) {
        return {};
    }
    const auto arg = value.value<QDBusArgument>();
    QImage best;
    int bestArea = 0;

    arg.beginArray();
    while (!arg.atEnd()) {
        int width = 0;
        int height = 0;
        QByteArray data;
        arg.beginStructure();
        arg >> width >> height >> data;
        arg.endStructure();

        const int area = width * height;
        if (area > bestArea) {
            QImage decoded = TrayWatcher::decodeIconPixmap(width, height, data);
            if (!decoded.isNull()) {
                best = std::move(decoded);
                bestArea = area;
            }
        }
    }
    arg.endArray();
    return best;
}

QString parseToolTipVariant(const QVariant& value) {
    if (value.typeId() == QMetaType::QString) {
        return value.toString();
    }
    if (!value.canConvert<QDBusArgument>()) {
        return {};
    }
    const auto arg = value.value<QDBusArgument>();
    QString iconName;
    QString title;
    QString description;

    arg.beginStructure();
    arg >> iconName;
    arg.beginArray();
    while (!arg.atEnd()) {
        int w = 0;
        int h = 0;
        QByteArray data;
        arg.beginStructure();
        arg >> w >> h >> data;
        arg.endStructure();
    }
    arg.endArray();
    arg >> title >> description;
    arg.endStructure();

    if (!title.isEmpty() && !description.isEmpty()) {
        return title + QStringLiteral(" — ") + description;
    }
    return !title.isEmpty() ? title : description;
}

class StatusNotifierWatcherAdaptor final : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.StatusNotifierWatcher")
    Q_PROPERTY(QStringList RegisteredStatusNotifierItems READ registeredItems)
    Q_PROPERTY(bool IsStatusNotifierHostRegistered READ isHostRegistered)
    Q_PROPERTY(int ProtocolVersion READ protocolVersion)

public:
    explicit StatusNotifierWatcherAdaptor(TrayWatcher* owner)
        : QDBusAbstractAdaptor(owner)
        , m_owner(owner) {
        connect(owner, &TrayWatcher::itemRegistered, this,
                &StatusNotifierWatcherAdaptor::StatusNotifierItemRegistered);
        connect(owner, &TrayWatcher::itemUnregistered, this,
                &StatusNotifierWatcherAdaptor::StatusNotifierItemUnregistered);
        connect(owner, &TrayWatcher::hostRegistered, this,
                &StatusNotifierWatcherAdaptor::StatusNotifierHostRegistered);
    }

    [[nodiscard]] QStringList registeredItems() const { return m_owner->registeredItems(); }
    [[nodiscard]] bool isHostRegistered() const { return m_owner->isHostRegistered(); }
    [[nodiscard]] int protocolVersion() const { return m_owner->protocolVersion(); }

public slots:
    void RegisterStatusNotifierItem(const QString& service, const QDBusMessage& message) {
        m_owner->registerItemFromDBus(service, message.service());
    }

    void RegisterStatusNotifierHost(const QString& service) {
        m_owner->registerHostFromDBus(service);
    }

signals:
    void StatusNotifierItemRegistered(const QString& service);
    void StatusNotifierItemUnregistered(const QString& service);
    void StatusNotifierHostRegistered();

private:
    TrayWatcher* m_owner = nullptr;
};

} // namespace

TrayWatcher::TrayWatcher(QObject* parent)
    : QObject(parent) {
    new StatusNotifierWatcherAdaptor(this);
    m_serviceWatcher.setWatchMode(QDBusServiceWatcher::WatchForUnregistration);
    connect(&m_serviceWatcher, &QDBusServiceWatcher::serviceUnregistered, this,
            &TrayWatcher::onServiceUnregistered);
}

TrayWatcher::~TrayWatcher() {
    stop();
}

bool TrayWatcher::start(const QDBusConnection& bus) {
    stop();
    if (!bus.isConnected()) {
        return false;
    }
    m_bus = bus;
    m_serviceWatcher.setConnection(m_bus);

    if (!m_bus.registerObject(QLatin1StringView(kWatcherPath), this,
                              QDBusConnection::ExportAdaptors)) {
        return false;
    }
    if (!m_bus.registerService(QLatin1StringView(kWatcherService))) {
        m_bus.unregisterObject(QLatin1StringView(kWatcherPath));
        return false;
    }

    m_running = true;
    emit hostRegistered();
    return true;
}

void TrayWatcher::stop() {
    if (!m_running) {
        return;
    }
    m_running = false;
    m_bus.unregisterObject(QLatin1StringView(kWatcherPath));
    m_bus.unregisterService(QLatin1StringView(kWatcherService));
    m_serviceWatcher.setWatchedServices({});
    m_items.clear();
    m_hosts.clear();
    emit itemsChanged();
}

QStringList TrayWatcher::registeredItems() const {
    QStringList out;
    out.reserve(m_items.size());
    for (const auto& item : m_items) {
        out.push_back(item.key);
    }
    return out;
}

QImage TrayWatcher::decodeIconPixmap(int width, int height, const QByteArray& argbData) {
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096) {
        return {};
    }
    const qsizetype expectedBytes = static_cast<qsizetype>(width) * height * 4;
    if (argbData.size() != expectedBytes) {
        return {};
    }

    QImage image(width, height, QImage::Format_ARGB32);
    const auto* src = reinterpret_cast<const uchar*>(argbData.constData());
    for (int y = 0; y < height; ++y) {
        auto* dst = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < width; ++x) {
            dst[x] = qFromBigEndian<quint32>(src);
            src += 4;
        }
    }
    return image;
}

void TrayWatcher::registerItemFromDBus(const QString& serviceOrPath, const QString& callerService) {
    QString busName;
    QString objectPath;

    if (serviceOrPath.startsWith(u'/')) {
        busName = callerService;
        objectPath = serviceOrPath;
    } else if (const qsizetype slash = serviceOrPath.indexOf(u'/'); slash >= 0) {
        busName = serviceOrPath.first(slash);
        objectPath = serviceOrPath.sliced(slash);
    } else {
        busName = serviceOrPath.isEmpty() ? callerService : serviceOrPath;
        objectPath = QStringLiteral("/StatusNotifierItem");
    }

    if (busName.isEmpty() || objectPath.isEmpty()) {
        return;
    }

    const QString key = busName + objectPath;
    if (findItemByKey(key) != nullptr) {
        fetchItemProperties(key);
        return;
    }

    TrayItem item;
    item.key = key;
    item.service = busName;
    item.objectPath = objectPath;
    m_items.push_back(std::move(item));

    m_serviceWatcher.addWatchedService(busName);
    for (const char* sig : {"NewTitle", "NewIcon", "NewToolTip", "NewStatus", "NewAttentionIcon"}) {
        m_bus.connect(busName, objectPath, QLatin1StringView(kItemIface), QLatin1StringView(sig),
                      this, SLOT(onItemSignal()));
    }

    emit itemRegistered(key);
    emit itemsChanged();
    fetchItemProperties(key);
}

void TrayWatcher::registerHostFromDBus(const QString& service) {
    if (service.isEmpty()) {
        return;
    }
    m_hosts.insert(service);
    m_serviceWatcher.addWatchedService(service);
    emit hostRegistered();
}

void TrayWatcher::onServiceUnregistered(const QString& service) {
    m_hosts.erase(service);

    QStringList removedKeys;
    m_items.removeIf([&](const TrayItem& item) {
        if (item.service == service) {
            removedKeys.push_back(item.key);
            return true;
        }
        return false;
    });

    if (!removedKeys.isEmpty()) {
        for (const QString& key : removedKeys) {
            emit itemUnregistered(key);
        }
        emit itemsChanged();
    }
}

void TrayWatcher::onItemSignal() {
    for (const auto& item : m_items) {
        fetchItemProperties(item.key);
    }
}

void TrayWatcher::fetchItemProperties(const QString& key) {
    const TrayItem* existing = findItemByKey(key);
    if (existing == nullptr || !m_bus.isConnected()) {
        return;
    }

    QDBusMessage call = QDBusMessage::createMethodCall(
        existing->service, existing->objectPath, QLatin1StringView(kPropsIface),
        QStringLiteral("GetAll"));
    call << QString::fromLatin1(kItemIface);

    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, key, watcher]() {
        watcher->deleteLater();
        const QDBusPendingReply<QVariantMap> reply = *watcher;
        if (reply.isError()) {
            return;
        }

        TrayItem* item = findItemByKey(key);
        if (item == nullptr) {
            return;
        }

        const QVariantMap props = reply.value();
        item->id = props.value(QStringLiteral("Id")).toString();
        item->title = props.value(QStringLiteral("Title")).toString();
        item->status = props.value(QStringLiteral("Status")).toString();
        item->iconName = props.value(QStringLiteral("IconName")).toString();
        if (const auto it = props.find(QStringLiteral("IconPixmap")); it != props.end()) {
            QImage pix = parseIconPixmapVariant(*it);
            if (!pix.isNull()) {
                item->iconPixmap = std::move(pix);
            }
        }
        if (const auto it = props.find(QStringLiteral("ToolTip")); it != props.end()) {
            item->toolTip = parseToolTipVariant(*it);
        }
        if (const auto it = props.find(QStringLiteral("Menu")); it != props.end()) {
            item->menuPath = it->value<QDBusObjectPath>().path();
        }
        emit itemsChanged();
    });
}

void TrayWatcher::activate(const QString& idOrKey, int x, int y) {
    callItemMethod(idOrKey, QStringLiteral("Activate"), x, y);
}

void TrayWatcher::secondaryActivate(const QString& idOrKey, int x, int y) {
    callItemMethod(idOrKey, QStringLiteral("SecondaryActivate"), x, y);
}

void TrayWatcher::contextMenu(const QString& idOrKey, int x, int y) {
    callItemMethod(idOrKey, QStringLiteral("ContextMenu"), x, y);
}

void TrayWatcher::fetchMenu(const QString& idOrKey,
                            std::function<void(QVector<TrayMenuItem>)> callback) {
    if (!callback) return;
    const TrayItem* item = findItem(idOrKey);
    if (item == nullptr || item->menuPath.isEmpty() || !m_bus.isConnected()) {
        callback({});
        return;
    }

    QDBusMessage call = QDBusMessage::createMethodCall(
        item->service, item->menuPath, QLatin1StringView(kDbusMenuIface), QStringLiteral("GetLayout"));
    call << 0 << -1 << QStringList{};

    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(call, 2000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [watcher, cb = std::move(callback)]() {
        watcher->deleteLater();
        const QDBusMessage reply = watcher->reply();
        if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().size() < 2) {
            cb({});
            return;
        }
        const QVariant layoutVar = reply.arguments().at(1);
        if (!layoutVar.canConvert<QDBusArgument>()) {
            cb({});
            return;
        }
        const TrayMenuItem root = parseDbusMenuNode(layoutVar.value<QDBusArgument>());
        cb(root.children);
    });
}

void TrayWatcher::activateMenuItem(const QString& idOrKey, int menuItemId) {
    const TrayItem* item = findItem(idOrKey);
    if (item == nullptr || item->menuPath.isEmpty() || !m_bus.isConnected()) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(
        item->service, item->menuPath, QLatin1StringView(kDbusMenuIface), QStringLiteral("Event"));
    call << menuItemId
         << QStringLiteral("clicked")
         << QVariant::fromValue(QDBusVariant(0))
         << static_cast<uint>(QDateTime::currentSecsSinceEpoch());
    m_bus.asyncCall(call);
}

void TrayWatcher::callItemMethod(const QString& idOrKey, const QString& method, int x, int y) {
    const TrayItem* item = findItem(idOrKey);
    if (item == nullptr || !m_bus.isConnected()) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(
        item->service, item->objectPath, QLatin1StringView(kItemIface), method);
    call << x << y;
    m_bus.asyncCall(call);
}

TrayItem* TrayWatcher::findItemByKey(const QString& key) {
    for (auto& item : m_items) {
        if (item.key == key) {
            return &item;
        }
    }
    return nullptr;
}

const TrayItem* TrayWatcher::findItem(const QString& idOrKey) const {
    for (const auto& item : m_items) {
        if (item.key == idOrKey || (!item.id.isEmpty() && item.id == idOrKey)) {
            return &item;
        }
    }
    return nullptr;
}

} // namespace lerp::shell

#include "TrayWatcher.moc"

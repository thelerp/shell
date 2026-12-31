#include "platform/NetworkSecretAgent.hpp"
#include "platform/ShellSystemUtils.hpp"

#include <QDBusConnection>
#include <QDBusMetaType>
#include <QDBusPendingCall>
#include <QLoggingCategory>

#include <mutex>

Q_LOGGING_CATEGORY(lcNmSecretAgent, "lerp.shell.nmagent", QtInfoMsg)

namespace lerp::shell {

namespace {

constexpr auto kAgentPath = "/org/freedesktop/NetworkManager/SecretAgent";
constexpr auto kAgentId = "org.lerp.Shell";
constexpr auto kNmService = "org.freedesktop.NetworkManager";
constexpr auto kNmAgentMgrPath = "/org/freedesktop/NetworkManager/AgentManager";
constexpr auto kNmAgentMgrIface = "org.freedesktop.NetworkManager.AgentManager";
constexpr auto kErrNoSecrets = "org.freedesktop.NetworkManager.SecretAgent.NoSecrets";
constexpr auto kErrUserCanceled = "org.freedesktop.NetworkManager.SecretAgent.UserCanceled";

constexpr uint kFlagAllowInteraction = 0x1u;

using NmStringMap = QMap<QString, QString>;

void ensureMetaTypes() {
    static std::once_flag once;
    std::call_once(once, []() {
        qDBusRegisterMetaType<NmSecretSettingsMap>();
        qDBusRegisterMetaType<NmStringMap>();
    });
}

QString connectionLabel(const NmSecretSettingsMap& connection) {
    const QVariantMap wifi = connection.value(QStringLiteral("802-11-wireless"));
    const QByteArray ssid = wifi.value(QStringLiteral("ssid")).toByteArray();
    if (!ssid.isEmpty()) return QString::fromUtf8(ssid);

    const QVariantMap con = connection.value(QStringLiteral("connection"));
    const QString id = con.value(QStringLiteral("id")).toString().trimmed();
    return id.isEmpty() ? QStringLiteral("Network") : id;
}

} // namespace

NetworkSecretAgent::NetworkSecretAgent(QObject* parent)
    : QObject(parent) {
    ensureMetaTypes();
}

NetworkSecretAgent::~NetworkSecretAgent() {
    stop();
}

bool NetworkSecretAgent::start() {
    if (m_registered) return true;
    ensureMetaTypes();

    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.isConnected()) {
        qCWarning(lcNmSecretAgent) << "System D-Bus unavailable; NetworkManager SecretAgent disabled";
        return false;
    }

    if (!bus.registerObject(QString::fromLatin1(kAgentPath), this,
                            QDBusConnection::ExportAllSlots)) {
        qCWarning(lcNmSecretAgent) << "Failed to export SecretAgent object on system bus";
        return false;
    }

    bus.connect(QStringLiteral("org.freedesktop.DBus"),
                QStringLiteral("/org/freedesktop/DBus"),
                QStringLiteral("org.freedesktop.DBus"),
                QStringLiteral("NameOwnerChanged"),
                this,
                SLOT(onNameOwnerChanged(QString, QString, QString)));

    m_registered = true;
    registerWithNm();
    return true;
}

void NetworkSecretAgent::stop() {
    if (m_hasActive) {
        replyError(m_active.msg, QString::fromLatin1(kErrUserCanceled),
                   QStringLiteral("Secret request cancelled"));
        m_hasActive = false;
    }
    while (!m_queue.isEmpty()) {
        const PendingRequest req = m_queue.dequeue();
        replyError(req.msg, QString::fromLatin1(kErrUserCanceled),
                   QStringLiteral("Secret request cancelled"));
    }

    if (!m_registered) return;
    QDBusConnection bus = QDBusConnection::systemBus();
    if (bus.isConnected()) {
        QDBusMessage unreg = QDBusMessage::createMethodCall(
            QString::fromLatin1(kNmService),
            QString::fromLatin1(kNmAgentMgrPath),
            QString::fromLatin1(kNmAgentMgrIface),
            QStringLiteral("Unregister"));
        bus.asyncCall(unreg, 1000);
        bus.unregisterObject(QString::fromLatin1(kAgentPath));
    }
    m_registered = false;
}

void NetworkSecretAgent::registerWithNm() {
    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.isConnected()) return;

    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kNmService),
        QString::fromLatin1(kNmAgentMgrPath),
        QString::fromLatin1(kNmAgentMgrIface),
        QStringLiteral("RegisterWithCapabilities"));
    msg << QString::fromLatin1(kAgentId) << static_cast<uint>(0u);
    bus.asyncCall(msg, 3000);
}

void NetworkSecretAgent::onNameOwnerChanged(const QString& name,
                                            const QString& /*oldOwner*/,
                                            const QString& newOwner) {
    if (name == QLatin1String(kNmService) && !newOwner.isEmpty() && m_registered) {
        registerWithNm();
    }
}

void NetworkSecretAgent::replyError(const QDBusMessage& msg,
                                    const QString& errorName,
                                    const QString& text) const {
    QDBusConnection::systemBus().send(msg.createErrorReply(errorName, text));
}

NmSecretSettingsMap NetworkSecretAgent::GetSecrets(const NmSecretSettingsMap& connection,
                                                   const QDBusObjectPath& connectionPath,
                                                   const QString& settingName,
                                                   const QStringList& hints,
                                                   uint flags) {
    if ((flags & kFlagAllowInteraction) == 0u) {
        sendErrorReply(QString::fromLatin1(kErrNoSecrets),
                       QStringLiteral("Interactive secret prompt not allowed"));
        return {};
    }

    PendingRequest req;
    req.id = m_nextId++;
    req.connectionPath = connectionPath.path();
    req.settingName = settingName;

    const QString label = connectionLabel(connection);
    if (settingName == QLatin1String("802-11-wireless-security")) {
        const QString keyMgmt = connection.value(settingName).value(QStringLiteral("key-mgmt")).toString();
        req.secretKey = !hints.isEmpty()
            ? hints.first()
            : (keyMgmt == QLatin1String("ieee8021x") ? QStringLiteral("leap-password") : QStringLiteral("psk"));
        req.title = QStringLiteral("Wi-Fi Password Required");
        req.subtitle = label;
        req.placeholder = QStringLiteral("Enter Wi-Fi password...");
    } else if (settingName == QLatin1String("vpn")) {
        req.isVpn = true;
        req.secretKey = !hints.isEmpty() ? hints.first() : QStringLiteral("password");
        req.title = QStringLiteral("VPN Authentication Required");
        req.subtitle = label;
        req.placeholder = QStringLiteral("Enter VPN password...");
    } else if (settingName == QLatin1String("802-1x")) {
        req.secretKey = !hints.isEmpty() ? hints.first() : QStringLiteral("password");
        req.title = QStringLiteral("Network Authentication Required");
        req.subtitle = label;
        req.placeholder = QStringLiteral("Enter password...");
    } else {
        sendErrorReply(QString::fromLatin1(kErrNoSecrets),
                       QStringLiteral("Unsupported secret setting: %1").arg(settingName));
        return {};
    }

    setDelayedReply(true);
    req.msg = message();
    m_queue.enqueue(std::move(req));
    dispatchNext();
    return {};
}

void NetworkSecretAgent::CancelGetSecrets(const QDBusObjectPath& connectionPath,
                                          const QString& settingName) {
    const QString path = connectionPath.path();
    if (m_hasActive && m_active.connectionPath == path && m_active.settingName == settingName) {
        const quint64 cancelledId = m_active.id;
        replyError(m_active.msg, QString::fromLatin1(kErrUserCanceled),
                   QStringLiteral("Secret request cancelled by NetworkManager"));
        m_hasActive = false;
        emit secretCancelled(cancelledId);
        dispatchNext();
        return;
    }

    QQueue<PendingRequest> remaining;
    while (!m_queue.isEmpty()) {
        PendingRequest req = m_queue.dequeue();
        if (req.connectionPath == path && req.settingName == settingName) {
            replyError(req.msg, QString::fromLatin1(kErrUserCanceled),
                       QStringLiteral("Secret request cancelled by NetworkManager"));
        } else {
            remaining.enqueue(std::move(req));
        }
    }
    m_queue = std::move(remaining);
}

void NetworkSecretAgent::SaveSecrets(const NmSecretSettingsMap& /*connection*/,
                                     const QDBusObjectPath& /*connectionPath*/) {}

void NetworkSecretAgent::DeleteSecrets(const NmSecretSettingsMap& /*connection*/,
                                       const QDBusObjectPath& /*connectionPath*/) {}

void NetworkSecretAgent::dispatchNext() {
    if (m_hasActive || m_queue.isEmpty()) return;
    m_active = m_queue.dequeue();
    m_hasActive = true;
    emit secretRequested(m_active.id, m_active.title, m_active.subtitle, m_active.placeholder);
}

void NetworkSecretAgent::submitSecret(quint64 requestId, QString secret) {
    if (!m_hasActive || m_active.id != requestId) {
        sys::scrubSecret(secret);
        return;
    }

    NmSecretSettingsMap result;
    if (m_active.isVpn) {
        NmStringMap vpnSecrets;
        vpnSecrets.insert(m_active.secretKey, secret);
        result.insert(m_active.settingName, QVariantMap{
            {QStringLiteral("secrets"), QVariant::fromValue(vpnSecrets)},
        });
    } else {
        result.insert(m_active.settingName, QVariantMap{
            {m_active.secretKey, secret},
        });
    }
    sys::scrubSecret(secret);

    QDBusConnection::systemBus().send(m_active.msg.createReply(QVariant::fromValue(result)));
    m_hasActive = false;
    dispatchNext();
}

void NetworkSecretAgent::cancelSecret(quint64 requestId) {
    if (!m_hasActive || m_active.id != requestId) return;
    replyError(m_active.msg, QString::fromLatin1(kErrUserCanceled),
               QStringLiteral("User cancelled authentication"));
    m_hasActive = false;
    dispatchNext();
}

} // namespace lerp::shell

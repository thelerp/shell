#pragma once

#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QMap>
#include <QObject>
#include <QQueue>
#include <QString>
#include <QStringList>
#include <QVariantMap>

namespace lerp::shell {

using NmSecretSettingsMap = QMap<QString, QVariantMap>;

// Native NetworkManager SecretAgent over system D-Bus.
// Prompts for Wi-Fi passphrases, 802.1X passwords, and agent-owned VPN secrets
// whenever NetworkManager requests interactive credentials.
class NetworkSecretAgent final : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.NetworkManager.SecretAgent")

public:
    explicit NetworkSecretAgent(QObject* parent = nullptr);
    ~NetworkSecretAgent() override;

    bool start();
    void stop();

    void submitSecret(quint64 requestId, QString secret);
    void cancelSecret(quint64 requestId);

    [[nodiscard]] bool hasActiveRequest() const noexcept { return m_hasActive; }

signals:
    void secretRequested(quint64 requestId,
                         const QString& title,
                         const QString& subtitle,
                         const QString& placeholder);
    void secretCancelled(quint64 requestId);

public slots:
    NmSecretSettingsMap GetSecrets(const NmSecretSettingsMap& connection,
                                   const QDBusObjectPath& connectionPath,
                                   const QString& settingName,
                                   const QStringList& hints,
                                   uint flags);
    void CancelGetSecrets(const QDBusObjectPath& connectionPath, const QString& settingName);
    void SaveSecrets(const NmSecretSettingsMap& connection, const QDBusObjectPath& connectionPath);
    void DeleteSecrets(const NmSecretSettingsMap& connection, const QDBusObjectPath& connectionPath);

private slots:
    void onNameOwnerChanged(const QString& name, const QString& oldOwner, const QString& newOwner);

private:
    struct PendingRequest {
        quint64 id = 0;
        QDBusMessage msg;
        QString connectionPath;
        QString settingName;
        QString secretKey;
        bool isVpn = false;
        QString title;
        QString subtitle;
        QString placeholder;
    };

    void registerWithNm();
    void dispatchNext();
    void replyError(const QDBusMessage& msg, const QString& errorName, const QString& text) const;

    bool m_registered = false;
    bool m_hasActive = false;
    quint64 m_nextId = 1;
    PendingRequest m_active;
    QQueue<PendingRequest> m_queue;
};

} // namespace lerp::shell

Q_DECLARE_METATYPE(lerp::shell::NmSecretSettingsMap)

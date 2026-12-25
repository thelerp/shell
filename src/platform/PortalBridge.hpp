#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QLocalServer>
#include <QMetaType>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>

class QLocalSocket;

namespace lerp::shell {

struct ShortcutBinding {
    QString key;
    QString appId;
    QString shortcutId;
    QString description;

    bool operator==(const ShortcutBinding&) const = default;
};

class PortalBridge : public QObject {
    Q_OBJECT

public:
    explicit PortalBridge(QObject* parent = nullptr);
    ~PortalBridge() override;

    [[nodiscard]] static QString defaultSocketPath();
    [[nodiscard]] bool start(const QString& socketPath = {});
    void stop();

    [[nodiscard]] bool isListening() const noexcept { return m_server.isListening(); }
    [[nodiscard]] const QString& socketPath() const noexcept { return m_socketPath; }
    [[nodiscard]] const QVector<ShortcutBinding>& activeBindings() const noexcept {
        return m_activeBindings;
    }

    bool sendEvent(const QString& appId, const QString& shortcutId, bool pressed);
    bool sendScreenShareResult(const QString& requestId,
                               bool accepted,
                               const QString& selection,
                               bool remember);
    bool sendAppChooserResult(const QString& requestId,
                              bool accepted,
                              const QString& appId,
                              bool remember);
    bool sendScreenshotResult(const QString& requestId, bool accepted, const QString& uri);
    bool sendPickColorResult(const QString& requestId, bool accepted, double r, double g, double b);
    bool sendShortcutsResult(const QString& requestId,
                             bool accepted,
                             const QJsonObject& triggers);
    bool sendRemoteResult(const QString& requestId, bool accepted, bool remember);
    bool sendDialogResult(const QString& requestId, const QString& button);

signals:
    void bindingsSynced(const QVector<lerp::shell::ShortcutBinding>& bindings);
    void promptRequested(const QJsonObject& payload);
    void remotePromptRequested(const QJsonObject& payload);
    void screenShareRequested(const QJsonObject& payload);
    void appChooserRequested(const QJsonObject& payload);
    void screenshotRequested(const QJsonObject& payload);
    void pickColorRequested(const QJsonObject& payload);
    void dialogPromptRequested(const QJsonObject& payload);
    void promptClosed(const QString& requestId);

private:
    void onNewConnection();
    void onClientReadyRead(QLocalSocket* client);
    void onClientDisconnected(QLocalSocket* client);
    void handleLine(const QByteArray& line, QLocalSocket* sourceSock);

    void recordRequestSocket(const QString& requestId, QLocalSocket* sourceSock);
    void removeRequestSocket(const QString& requestId);
    [[nodiscard]] QLocalSocket* takeRequestSocket(const QString& requestId,
                                                  bool allowPortalFallback = true);
    [[nodiscard]] bool sendJson(const QJsonObject& obj, QLocalSocket* targetSock);

    QLocalServer m_server;
    QString m_socketPath;
    QVector<ShortcutBinding> m_activeBindings;
    QPointer<QLocalSocket> m_portalSocket;
    QHash<QString, QPointer<QLocalSocket>> m_requestSockets;
    QHash<QLocalSocket*, QByteArray> m_buffers;
};

} // namespace lerp::shell

Q_DECLARE_METATYPE(lerp::shell::ShortcutBinding)
Q_DECLARE_METATYPE(QVector<lerp::shell::ShortcutBinding>)

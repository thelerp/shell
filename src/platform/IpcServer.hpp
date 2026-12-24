#pragma once

#include <QLocalServer>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <expected>
#include <functional>
#include <unordered_map>

namespace lerp::shell {

using IpcResult = std::expected<QString, QString>;
using IpcHandler = std::function<IpcResult(const QStringList& args)>;

struct IpcTargetInfo {
    QString name;
    QString description;

    bool operator==(const IpcTargetInfo&) const = default;
};

class IpcServer : public QObject {
    Q_OBJECT

public:
    explicit IpcServer(QObject* parent = nullptr);
    ~IpcServer() override;

    [[nodiscard]] static QString defaultSocketPath();
    [[nodiscard]] bool start(const QString& socketPath = {});
    void stop();

    [[nodiscard]] bool isListening() const noexcept { return m_server.isListening(); }
    [[nodiscard]] const QString& socketPath() const noexcept { return m_socketPath; }

    void registerHandler(const QString& key, IpcHandler handler, const QString& description = {});
    void registerHandler(const QString& target, const QString& action, IpcHandler handler,
                         const QString& description = {});
    void unregisterHandler(const QString& key);
    void unregisterHandler(const QString& target, const QString& action);
    [[nodiscard]] bool hasHandler(const QString& key) const noexcept;
    [[nodiscard]] QVector<IpcTargetInfo> registeredTargets() const;

    [[nodiscard]] IpcResult dispatchLine(const QString& line) const;

private:
    void onNewConnection();
    void handleClientData(QLocalSocket* client, QByteArray& buffer);

    QLocalServer m_server;
    QString m_socketPath;
    std::unordered_map<QString, IpcHandler> m_handlers;
    std::unordered_map<QString, QString> m_descriptions;
};

} // namespace lerp::shell

#pragma once

#include "plugins/PluginTypes.hpp"

#include <QByteArray>
#include <QObject>
#include <QString>

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <unordered_map>

class QNetworkAccessManager;

namespace lerp::shell::plugin {

// Per-plugin host-owned I/O task registry & execution engine.
// Every active timer, subprocess, line stream, HTTP request, async file/JSON read,
// file watch, Secret Service call, and clipboard watch registers a cancel closure
// that is synchronously purged inside purgeAll() BEFORE dlclose().
class PluginIoSession final : public QObject {
    Q_OBJECT

public:
    using DispatchFn = std::function<void(QLatin1StringView op, std::function<void()>)>;

    PluginIoSession(QString pluginId,
                    QNetworkAccessManager* sharedNam,
                    QObject* reaperHost,
                    DispatchFn dispatch,
                    QObject* parent = nullptr);
    ~PluginIoSession() override;

    // Synchronously cancels every active I/O operation and clears all plugin callbacks.
    void purgeAll();
    void cancelTask(TaskId id);

    TaskId scheduleInterval(int intervalMs, std::function<void()> callback);
    TaskId scheduleOnce(int delayMs, std::function<void()> callback);

    TaskId runCommand(CommandRequest req, std::function<void(const CommandResult&)> callback);
    TaskId watchCommandLines(
        CommandRequest req,
        std::function<void(const QString& line)> onLine,
        std::function<void(CommandStatus status, int exitCode, const QString& error)> onExit);

    TaskId httpRequest(HttpRequest req, std::function<void(const HttpResult&)> callback);

    TaskId readFileAsync(const QString& path, std::size_t maxBytes,
                         std::function<void(const FileReadResult&)> callback);
    TaskId readJsonAsync(const QString& path, std::size_t maxBytes,
                         std::function<void(const JsonReadResult&)> callback);
    [[nodiscard]] static bool readFileSync(const QString& path, QByteArray* out, std::size_t maxBytes);
    [[nodiscard]] static bool writeFileAtomic(const QString& path, QByteArrayView bytes, int mode);
    TaskId watchFile(const QString& path, std::function<void()> onChanged, int debounceMs);

    TaskId getSecret(const QString& key, std::function<void(const SecretResult&)> callback);
    TaskId setSecret(const QString& key, const QString& value,
                     std::function<void(bool ok, const QString& error)> callback);
    TaskId deleteSecret(const QString& key,
                        std::function<void(bool ok, const QString& error)> callback);

    TaskId watchClipboard(std::function<void(const QString& text)> onChanged);

private:
    struct TaskSlot {
        std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
        std::function<void()> cancelFn;
    };

    TaskId allocateTask(std::shared_ptr<std::atomic<bool>>& cancelledOut);
    void setTaskCancel(TaskId id, std::function<void()> cancelFn);
    bool finishTask(TaskId id);
    [[nodiscard]] bool isTaskLive(TaskId id) const noexcept;

    TaskId runUnixSocketHttp(HttpRequest req, std::function<void(const HttpResult&)> callback);

    QString m_pluginId;
    QNetworkAccessManager* m_nam = nullptr;
    QObject* m_reaperHost = nullptr;
    DispatchFn m_dispatch;
    std::shared_ptr<PluginIoSession*> m_selfHandle = std::make_shared<PluginIoSession*>(this);
    bool m_purged = false;
    TaskId m_nextId = 0;
    std::unordered_map<TaskId, TaskSlot> m_tasks;
};

} // namespace lerp::shell::plugin

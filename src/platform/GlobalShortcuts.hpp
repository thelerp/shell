#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QVector>

struct GsWayland;

namespace lerp::shell {

class GlobalShortcuts : public QObject {
    Q_OBJECT

public:
    struct BindingSpec {
        QString id;
        QString description;
        QString triggerDescription;

        bool operator==(const BindingSpec&) const = default;
    };

    explicit GlobalShortcuts(QObject* parent = nullptr);
    ~GlobalShortcuts() override;

    [[nodiscard]] bool start();
    void stop();
    [[nodiscard]] bool isAvailable() const noexcept { return m_available; }

    void registerDefaultShellShortcuts();
    void syncAppShortcuts(const QString& appId, const QVector<BindingSpec>& bindings);

    [[nodiscard]] static const QVector<BindingSpec>& defaultShellBindings();

signals:
    void availableChanged(bool available);
    void triggered(const QString& appId, const QString& id, bool pressed);

private:
    void applyAppBindings(const QString& appId, const QVector<BindingSpec>& bindings);
    static void onWaylandEvent(void* userdata, const char* appId, const char* id, int pressed);

    GsWayland* m_wl = nullptr;
    bool m_available = false;
    bool m_defaultsRequested = false;
    QHash<QString, QVector<BindingSpec>> m_syncedApps;
};

} // namespace lerp::shell

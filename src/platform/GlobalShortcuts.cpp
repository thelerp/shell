#include "platform/GlobalShortcuts.hpp"

#include "platform/GlobalShortcutsWayland.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QMetaObject>
#include <QtGui/qguiapplication_platform.h>

namespace lerp::shell {

namespace {

constexpr QLatin1StringView kShellAppId{"lerp"};

} // namespace

GlobalShortcuts::GlobalShortcuts(QObject* parent)
    : QObject(parent) {}

GlobalShortcuts::~GlobalShortcuts() { stop(); }

bool GlobalShortcuts::start() {
    stop();
#if QT_CONFIG(wayland)
    auto* guiApp = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    if (!guiApp) return false;
    auto* waylandApp = guiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (!waylandApp || !waylandApp->display()) return false;

    m_wl = gs_wl_create(waylandApp->display(), &GlobalShortcuts::onWaylandEvent, this);
    const bool avail = gs_wl_is_available(m_wl) != 0;
    if (!avail) {
        stop();
        return false;
    }

    m_available = true;
    emit availableChanged(true);

    if (m_defaultsRequested) {
        registerDefaultShellShortcuts();
    }
    for (auto it = m_syncedApps.cbegin(); it != m_syncedApps.cend(); ++it) {
        applyAppBindings(it.key(), it.value());
    }
    return true;
#else
    return false;
#endif
}

void GlobalShortcuts::stop() {
    if (m_wl) {
        gs_wl_destroy(m_wl);
        m_wl = nullptr;
    }
    if (m_available) {
        m_available = false;
        emit availableChanged(false);
    }
}

void GlobalShortcuts::registerDefaultShellShortcuts() {
    m_defaultsRequested = true;
    if (!m_wl || !m_available) return;

    const QByteArray appIdUtf8 = QString(kShellAppId).toUtf8();
    for (const BindingSpec& spec : defaultShellBindings()) {
        if (spec.id.isEmpty()) continue;
        const QByteArray idUtf8 = spec.id.toUtf8();
        const QByteArray descUtf8 = spec.description.toUtf8();
        const QByteArray trigUtf8 = spec.triggerDescription.toUtf8();
        (void)gs_wl_register(m_wl,
                             appIdUtf8.constData(),
                             idUtf8.constData(),
                             descUtf8.constData(),
                             trigUtf8.constData());
    }
}

void GlobalShortcuts::syncAppShortcuts(const QString& appId, const QVector<BindingSpec>& bindings) {
    if (appId.isEmpty()) return;

    if (bindings.isEmpty()) {
        m_syncedApps.remove(appId);
    } else {
        m_syncedApps.insert(appId, bindings);
    }

    if (!m_wl || !m_available) return;
    applyAppBindings(appId, bindings);
}

void GlobalShortcuts::applyAppBindings(const QString& appId, const QVector<BindingSpec>& bindings) {
    if (!m_wl || !m_available || appId.isEmpty()) return;

    const QByteArray appIdUtf8 = appId.toUtf8();
    gs_wl_unregister_app(m_wl, appIdUtf8.constData());

    for (const BindingSpec& spec : bindings) {
        if (spec.id.isEmpty()) continue;
        const QByteArray idUtf8 = spec.id.toUtf8();
        const QByteArray descUtf8 = spec.description.toUtf8();
        const QByteArray trigUtf8 = spec.triggerDescription.toUtf8();
        (void)gs_wl_register(m_wl,
                             appIdUtf8.constData(),
                             idUtf8.constData(),
                             descUtf8.constData(),
                             trigUtf8.constData());
    }
}

const QVector<GlobalShortcuts::BindingSpec>& GlobalShortcuts::defaultShellBindings() {
    static const QVector<BindingSpec> kBindings = {
        {QStringLiteral("spotlight"), QStringLiteral("Open Spotlight"), {}},
        {QStringLiteral("apps-grid"), QStringLiteral("Open Applications grid"), {}},
        {QStringLiteral("apps-grid-close"), QStringLiteral("Close Applications grid"), {}},
        {QStringLiteral("notifications-toggle"), QStringLiteral("Show or hide Notification Center"), {}},
        {QStringLiteral("mission-control"), QStringLiteral("Show or hide Mission Control"), {}},
        {QStringLiteral("app-expose"), QStringLiteral("Show or hide App Expos\u00e9"), {}},
        {QStringLiteral("overview-close"), QStringLiteral("Close Mission Control or App Expos\u00e9"), {}},
        {QStringLiteral("clipboard"), QStringLiteral("Open clipboard history"), {}},
        {QStringLiteral("emoji"), QStringLiteral("Open the emoji picker"), {}},
        {QStringLiteral("settings"), QStringLiteral("Show or hide Settings"), {}},
        {QStringLiteral("bar-toggle"), QStringLiteral("Show or hide the menu bar"), {}},
        {QStringLiteral("wallpapers"), QStringLiteral("Show or hide the wallpaper picker"), {}},
        {QStringLiteral("screenshot-region"), QStringLiteral("Take a screenshot"), {}},
        {QStringLiteral("force-quit"), QStringLiteral("Force Quit Applications"), {}},
        {QStringLiteral("switcher-next"), QStringLiteral("Switch to the next window"), {}},
        {QStringLiteral("switcher-prev"), QStringLiteral("Switch to the previous window"), {}},
        {QStringLiteral("switcher-commit"), QStringLiteral("Commit the window switch when Alt is released"), {}},
        {QStringLiteral("switcher-commit-now"), QStringLiteral("Commit the window switch immediately"), {}},
        {QStringLiteral("switcher-cancel"), QStringLiteral("Cancel the window switch"), {}},
        {QStringLiteral("gesture-volume-up"), QStringLiteral("Step volume up from a trackpad gesture"), {}},
        {QStringLiteral("gesture-volume-down"), QStringLiteral("Step volume down from a trackpad gesture"), {}},
        {QStringLiteral("hardware-volume-up"), QStringLiteral("Volume up"), {}},
        {QStringLiteral("hardware-volume-down"), QStringLiteral("Volume down"), {}},
        {QStringLiteral("hardware-power-button"), QStringLiteral("Power button action"), {}},
        {QStringLiteral("hardware-mute"), QStringLiteral("Mute the output"), {}},
        {QStringLiteral("hardware-mic-mute"), QStringLiteral("Mute the microphone"), {}},
        {QStringLiteral("hardware-brightness-up"), QStringLiteral("Brightness up"), {}},
        {QStringLiteral("hardware-brightness-down"), QStringLiteral("Brightness down"), {}},
        {QStringLiteral("hardware-keyboard-up"), QStringLiteral("Keyboard backlight up"), {}},
        {QStringLiteral("hardware-keyboard-down"), QStringLiteral("Keyboard backlight down"), {}},
        {QStringLiteral("media-play-pause"), QStringLiteral("Play or pause the current player"), {}},
        {QStringLiteral("media-pause"), QStringLiteral("Pause the current player"), {}},
        {QStringLiteral("media-next"), QStringLiteral("Next track"), {}},
        {QStringLiteral("media-previous"), QStringLiteral("Previous track"), {}},
    };
    return kBindings;
}

void GlobalShortcuts::onWaylandEvent(void* userdata, const char* appId, const char* id, int pressed) {
    auto* self = static_cast<GlobalShortcuts*>(userdata);
    if (!self || !appId || !id) return;

    const QString appIdStr = QString::fromUtf8(appId);
    const QString idStr = QString::fromUtf8(id);
    const bool isPressed = (pressed != 0);

    QMetaObject::invokeMethod(
        self,
        [self, appIdStr, idStr, isPressed]() {
            emit self->triggered(appIdStr, idStr, isPressed);
        },
        Qt::QueuedConnection);
}

} // namespace lerp::shell

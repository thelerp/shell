#include "platform/IdleController.hpp"

#include "platform/HyprClient.hpp"
#include "platform/IdleWayland.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QGuiApplication>
#include <QProcess>
#include <QStandardPaths>
#include <QtGui/qguiapplication_platform.h>

#include <algorithm>
#include <cstdint>

namespace lerp::shell {

namespace {

uint32_t minutesToMs(int minutes) noexcept {
    if (minutes <= 0) return 0;
    return static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(minutes) * 60'000LL, 10'000LL, 86'400'000LL));
}

} // namespace

IdleController::IdleController(HyprClient* hypr, QObject* parent)
    : QObject(parent)
    , m_hypr(hypr) {}

IdleController::~IdleController() { stop(); }

bool IdleController::start() {
    stop();
#if QT_CONFIG(wayland)
    auto* guiApp = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    if (!guiApp) return false;
    auto* waylandApp = guiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (!waylandApp || !waylandApp->display()) return false;

    m_wl = idle_wl_create(waylandApp->display(), waylandApp->seat(), &IdleController::onWaylandEvent, this);
    const bool avail = idle_wl_is_available(m_wl) != 0;
    if (!avail) {
        stop();
        return false;
    }
    m_available = true;
    emit availableChanged(true);
    rebuildNotifications();
    return true;
#else
    return false;
#endif
}

void IdleController::stop() {
    if (m_wl) {
        idle_wl_destroy(m_wl);
        m_wl = nullptr;
    }
    if (m_dpmsOff) setDpms(false);
    if (m_available) {
        m_available = false;
        emit availableChanged(false);
    }
}

void IdleController::setTimeouts(const IdleTimeouts& timeouts) {
    if (m_timeouts == timeouts) return;
    m_timeouts = timeouts;
    // Rebuilding idle notifications destroys the active ext_idle_notification_v1 that
    // would deliver the wake/resumed event; wake DPMS first so the screen is never stranded.
    if (m_dpmsOff) setDpms(false);
    rebuildNotifications();
}

void IdleController::setInhibited(bool inhibited) {
    if (m_inhibited == inhibited) return;
    m_inhibited = inhibited;
    if (m_inhibited && m_dpmsOff) setDpms(false);
    rebuildNotifications();
}

void IdleController::rebuildNotifications() {
    if (!m_wl || !m_available) return;
    if (m_inhibited) {
        idle_wl_set_timeouts(m_wl, 0, 0, 0);
        return;
    }
    idle_wl_set_timeouts(m_wl,
                         minutesToMs(m_timeouts.blankMinutes),
                         minutesToMs(m_timeouts.lockMinutes),
                         minutesToMs(m_timeouts.suspendMinutes));
}

void IdleController::setDpms(bool off) {
    if (m_dpmsOff == off) return;
    m_dpmsOff = off;
    emit dpmsChanged(off);
    if (m_hypr) m_hypr->setDpms(!off);
}

void IdleController::triggerLock() {
    emit lockRequested();
    if (m_hypr && m_hypr->isConnected()) {
        m_hypr->lockSession();
        return;
    }
    if (const QString lk = QStandardPaths::findExecutable(QStringLiteral("lerp-lock")); !lk.isEmpty()) {
        (void)QProcess::startDetached(lk, {});
    } else {
        (void)QProcess::startDetached(QStringLiteral("loginctl"), {QStringLiteral("lock-session")});
    }
}

void IdleController::triggerSuspend() {
    emit suspendRequested();
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.login1"),
        QStringLiteral("/org/freedesktop/login1"),
        QStringLiteral("org.freedesktop.login1.Manager"),
        QStringLiteral("Suspend"));
    msg << false;
    QDBusConnection::systemBus().asyncCall(msg);
}

void IdleController::onWaylandEvent(void* userdata, int kind, int resumed) {
    auto* self = static_cast<IdleController*>(userdata);
    if (!self) return;
    if (resumed) {
        if (kind == 0 && self->m_dpmsOff) self->setDpms(false);
        return;
    }
    if (self->m_inhibited) return;
    if (kind == 0) self->setDpms(true);
    else if (kind == 1) self->triggerLock();
    else if (kind == 2) self->triggerSuspend();
}

} // namespace lerp::shell

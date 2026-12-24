#pragma once

#include <QObject>
#include <QTimer>

#include <string_view>

namespace lerp::shell {

// Minimal POSIX sd_notify client over NOTIFY_SOCKET.
class SystemdNotify final {
public:
    static bool send(std::string_view state);
    static bool notifyReady();
    static bool notifyStopping();

    // Starts a periodic WATCHDOG=1 timer when WATCHDOG_USEC is set (and WATCHDOG_PID matches, if set).
    static QTimer* startWatchdog(QObject* parent);
};

} // namespace lerp::shell

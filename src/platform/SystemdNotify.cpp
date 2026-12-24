#include "platform/SystemdNotify.hpp"

#include <QByteArray>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace lerp::shell {

bool SystemdNotify::send(std::string_view state) {
    if (state.empty()) {
        return false;
    }

    const QByteArray rawSocket = qgetenv("NOTIFY_SOCKET");
    if (rawSocket.isEmpty()) {
        return false;
    }

    const std::string_view socketPath(rawSocket.constData(), static_cast<std::size_t>(rawSocket.size()));
    const bool isAbstract = (socketPath.front() == '@');
    const bool isFilesystem = (socketPath.front() == '/');
    if (!isAbstract && !isFilesystem) {
        return false;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;

    socklen_t addrLen = 0;
    if (isAbstract) {
        if (socketPath.size() < 2 || socketPath.size() > sizeof(addr.sun_path)) {
            return false;
        }
        std::memcpy(addr.sun_path, socketPath.data(), socketPath.size());
        addr.sun_path[0] = '\0';
        addrLen = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + socketPath.size());
    } else {
        if (socketPath.size() >= sizeof(addr.sun_path)) {
            return false;
        }
        std::memcpy(addr.sun_path, socketPath.data(), socketPath.size());
        addr.sun_path[socketPath.size()] = '\0';
        addrLen = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + socketPath.size() + 1);
    }

    const int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
        return false;
    }

    const ssize_t sent = ::sendto(
        fd,
        state.data(),
        state.size(),
        MSG_NOSIGNAL | MSG_DONTWAIT,
        reinterpret_cast<const sockaddr*>(&addr),
        addrLen);
    ::close(fd);
    return sent == static_cast<ssize_t>(state.size());
}

bool SystemdNotify::notifyReady() {
    return send("READY=1");
}

bool SystemdNotify::notifyStopping() {
    return send("STOPPING=1");
}

QTimer* SystemdNotify::startWatchdog(QObject* parent) {
    const QByteArray rawUsec = qgetenv("WATCHDOG_USEC").trimmed();
    if (rawUsec.isEmpty()) {
        return nullptr;
    }

    bool usecOk = false;
    const qint64 usec = rawUsec.toLongLong(&usecOk);
    if (!usecOk || usec <= 0) {
        return nullptr;
    }

    const QByteArray rawPid = qgetenv("WATCHDOG_PID").trimmed();
    if (!rawPid.isEmpty()) {
        bool pidOk = false;
        const qint64 pid = rawPid.toLongLong(&pidOk);
        if (!pidOk || pid != static_cast<qint64>(::getpid())) {
            return nullptr;
        }
    }

    const qint64 intervalMs = std::clamp<qint64>(
        usec / 2000,
        100,
        static_cast<qint64>(std::numeric_limits<int>::max()));

    auto* timer = new QTimer(parent);
    timer->setTimerType(Qt::CoarseTimer);
    timer->setInterval(static_cast<int>(intervalMs));
    QObject::connect(timer, &QTimer::timeout, timer, []() {
        (void)SystemdNotify::send("WATCHDOG=1");
    });
    timer->start();
    return timer;
}

} // namespace lerp::shell

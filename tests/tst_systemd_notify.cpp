#include "platform/SystemdNotify.hpp"

#include <QByteArray>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <cstddef>
#include <cstring>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using namespace lerp::shell;

namespace {

struct ScopedEnv {
    QByteArray name;
    QByteArray prev;
    bool hadPrev = false;

    explicit ScopedEnv(const char* key)
        : name(key)
        , prev(qgetenv(key))
        , hadPrev(qEnvironmentVariableIsSet(key)) {}

    ~ScopedEnv() {
        if (hadPrev) {
            qputenv(name.constData(), prev);
        } else {
            qunsetenv(name.constData());
        }
    }
};

QByteArray recvDatagram(int fd) {
    timeval tv{};
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    char buf[256];
    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
    return n > 0 ? QByteArray(buf, static_cast<int>(n)) : QByteArray();
}

} // namespace

class TestSystemdNotify : public QObject {
    Q_OBJECT

private slots:
    void unsetSocketIsNoop();
    void filesystemSocketReadyAndStopping();
    void abstractSocketSend();
    void watchdogTimerIntervalAndPidGuard();
};

void TestSystemdNotify::unsetSocketIsNoop() {
    ScopedEnv env("NOTIFY_SOCKET");
    qunsetenv("NOTIFY_SOCKET");
    QVERIFY(!SystemdNotify::notifyReady());
    QVERIFY(!SystemdNotify::send("WATCHDOG=1"));

    qputenv("NOTIFY_SOCKET", "relative/invalid.sock");
    QVERIFY(!SystemdNotify::notifyReady());
}

void TestSystemdNotify::filesystemSocketReadyAndStopping() {
    ScopedEnv env("NOTIFY_SOCKET");
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QByteArray sockPath = (tmp.path() + QStringLiteral("/notify.sock")).toUtf8();
    const int srv = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    QVERIFY(srv >= 0);

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    QVERIFY(static_cast<std::size_t>(sockPath.size()) < sizeof(addr.sun_path));
    std::memcpy(addr.sun_path, sockPath.constData(), static_cast<std::size_t>(sockPath.size()) + 1);
    const socklen_t len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + sockPath.size() + 1);
    QCOMPARE(::bind(srv, reinterpret_cast<const sockaddr*>(&addr), len), 0);

    qputenv("NOTIFY_SOCKET", sockPath);
    QVERIFY(SystemdNotify::notifyReady());
    QCOMPARE(recvDatagram(srv), QByteArray("READY=1"));

    QVERIFY(SystemdNotify::notifyStopping());
    QCOMPARE(recvDatagram(srv), QByteArray("STOPPING=1"));

    ::close(srv);
}

void TestSystemdNotify::abstractSocketSend() {
    ScopedEnv env("NOTIFY_SOCKET");
    const QByteArray absName = QByteArray("@lerp-tst-notify-") + QByteArray::number(::getpid());

    const int srv = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    QVERIFY(srv >= 0);

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, absName.constData(), static_cast<std::size_t>(absName.size()));
    addr.sun_path[0] = '\0';
    const socklen_t len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + absName.size());
    QCOMPARE(::bind(srv, reinterpret_cast<const sockaddr*>(&addr), len), 0);

    qputenv("NOTIFY_SOCKET", absName);
    QVERIFY(SystemdNotify::send("WATCHDOG=1"));
    QCOMPARE(recvDatagram(srv), QByteArray("WATCHDOG=1"));

    ::close(srv);
}

void TestSystemdNotify::watchdogTimerIntervalAndPidGuard() {
    ScopedEnv envUsec("WATCHDOG_USEC");
    ScopedEnv envPid("WATCHDOG_PID");
    ScopedEnv envSock("NOTIFY_SOCKET");

    // Disabled when WATCHDOG_USEC unset or invalid
    qunsetenv("WATCHDOG_USEC");
    qunsetenv("WATCHDOG_PID");
    QCOMPARE(SystemdNotify::startWatchdog(this), nullptr);

    qputenv("WATCHDOG_USEC", "0");
    QCOMPARE(SystemdNotify::startWatchdog(this), nullptr);

    // Mismatched WATCHDOG_PID must disable watchdog
    qputenv("WATCHDOG_USEC", "15000000");
    qputenv("WATCHDOG_PID", QByteArray::number(static_cast<qint64>(::getpid()) + 999999));
    QCOMPARE(SystemdNotify::startWatchdog(this), nullptr);

    // Valid WATCHDOG_USEC=15000000 (15s) -> interval 7500 ms
    qputenv("WATCHDOG_PID", QByteArray::number(static_cast<qint64>(::getpid())));
    QTimer* t15 = SystemdNotify::startWatchdog(this);
    QVERIFY(t15 != nullptr);
    QVERIFY(t15->isActive());
    QCOMPARE(t15->interval(), 7500);
    t15->stop();
    delete t15;

    // Short WATCHDOG_USEC=500000 (500ms) -> 250ms (must not clamp above half-interval)
    qputenv("WATCHDOG_USEC", "500000");
    QTimer* tShort = SystemdNotify::startWatchdog(this);
    QVERIFY(tShort != nullptr);
    QCOMPARE(tShort->interval(), 250);
    tShort->stop();
    delete tShort;

    // Very small WATCHDOG_USEC clamps to 100 ms floor
    qputenv("WATCHDOG_USEC", "50000");
    QTimer* tMin = SystemdNotify::startWatchdog(this);
    QVERIFY(tMin != nullptr);
    QCOMPARE(tMin->interval(), 100);
    tMin->stop();
    delete tMin;
}

QTEST_MAIN(TestSystemdNotify)
#include "tst_systemd_notify.moc"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>

#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QSocketNotifier>
#include <unistd.h>

#include <lerp/kit/ShellSurface.hpp>

#include "ShellApp.hpp"

namespace {

int g_sigPipe[2] = {-1, -1};

class SingleInstanceLock {
public:
    enum class State { Acquired, AlreadyRunning, Error };

    SingleInstanceLock() {
        const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
        const QString lockPath = runtimeDir.isEmpty()
            ? QStringLiteral("/tmp/lerp-shell.lock")
            : (runtimeDir + QStringLiteral("/lerp-shell.lock"));
        const QByteArray encoded = QFile::encodeName(lockPath);
        const int fd = ::open(encoded.constData(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (fd < 0) {
            m_errno = errno;
            m_state = State::Error;
            return;
        }
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            m_errno = errno;
            ::close(fd);
            m_state = (m_errno == EWOULDBLOCK) ? State::AlreadyRunning : State::Error;
            return;
        }
        m_fd = fd;
        m_state = State::Acquired;
    }

    ~SingleInstanceLock() {
        if (m_fd >= 0) ::close(m_fd);
    }

    SingleInstanceLock(const SingleInstanceLock&) = delete;
    SingleInstanceLock& operator=(const SingleInstanceLock&) = delete;

    [[nodiscard]] State state() const noexcept { return m_state; }
    [[nodiscard]] int errorNumber() const noexcept { return m_errno; }

private:
    int m_fd = -1;
    int m_errno = 0;
    State m_state = State::Error;
};

void handleSignal(int) {
    const char byte = 1;
    if (g_sigPipe[1] >= 0) {
        const ssize_t ignored = ::write(g_sigPipe[1], &byte, 1);
        (void)ignored;
    }
}

void installSignalHandlers(QGuiApplication& app) {
    if (::pipe(g_sigPipe) != 0)
        return;
    auto* notifier = new QSocketNotifier(g_sigPipe[0], QSocketNotifier::Read, &app);
    QObject::connect(notifier, &QSocketNotifier::activated, &app, [&app]() {
        char buf[16];
        const ssize_t ignored = ::read(g_sigPipe[0], buf, sizeof(buf));
        (void)ignored;
        app.quit();
    });
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
}

} // namespace

int main(int argc, char** argv) {
    QElapsedTimer startTimer;
    startTimer.start();

    // Declared first so the lock stays held until after ShellApp and QGuiApplication tear down.
    SingleInstanceLock instanceLock;
    if (instanceLock.state() == SingleInstanceLock::State::AlreadyRunning) {
        std::fprintf(stderr, "[lerp-shell] another instance is already running; refusing to steal sockets\n");
        return 0;
    }
    if (instanceLock.state() == SingleInstanceLock::State::Error) {
        std::fprintf(stderr, "[lerp-shell] failed to acquire instance lock: %s\n",
                     std::strerror(instanceLock.errorNumber()));
        return 1;
    }

    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("lerp-shell"));
    app.setOrganizationName(QStringLiteral("Lerp"));
    app.setQuitOnLastWindowClosed(false);

    lerp::kit::installSharedRenderLoop(true);

    installSignalHandlers(app);

    lerp::shell::ShellApp shell(startTimer);
    if (!shell.start()) {
        return 1;
    }

    return app.exec();
}

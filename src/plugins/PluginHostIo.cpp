#include "plugins/PluginHostIo.hpp"

#include <QClipboard>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusVariant>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QGuiApplication>
#include <QJsonParseError>
#include <QLocalSocket>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <csignal>
#include <sys/types.h>
#include <unistd.h>
#include <utility>

namespace lerp::shell::plugin {

using namespace Qt::StringLiterals;

namespace {

constexpr std::size_t kMaxLineBytes = 64u * 1024u;
constexpr std::size_t kHardMaxReadBytes = 32u * 1024u * 1024u;

QString detached(QString s) {
    s.detach();
    return s;
}

QByteArray detachedBytes(QByteArray b) {
    b.detach();
    return b;
}

QByteArray stripAnsiBytes(const QByteArray& in) {
    static const QRegularExpression kAnsi(uR"(\x1b\[[0-9;?]*[a-zA-Z])"_s);
    QString s = QString::fromUtf8(in);
    s.remove(kAnsi);
    return s.toUtf8();
}

QString stripAnsiString(QString s) {
    static const QRegularExpression kAnsi(uR"(\x1b\[[0-9;?]*[a-zA-Z])"_s);
    s.remove(kAnsi);
    return s;
}

// Non-blocking process-group teardown: immediately disconnects plugin callbacks,
// sends SIGTERM to -pgid, and lets a host-owned reaper escalate to SIGKILL after 250ms.
void terminateProcessGroupAsync(QProcess* proc, QObject* reaperHost) {
    if (!proc) return;
    proc->disconnect();
    if (proc->state() == QProcess::NotRunning) {
        proc->deleteLater();
        return;
    }
    const qint64 pid = proc->processId();
    if (pid > 0) {
        ::kill(-static_cast<pid_t>(pid), SIGTERM);
    } else {
        proc->terminate();
    }

    if (!reaperHost) {
        if (pid > 0) ::kill(-static_cast<pid_t>(pid), SIGKILL);
        proc->kill();
        proc->deleteLater();
        return;
    }

    proc->setParent(reaperHost);
    QPointer<QProcess> safeProc(proc);
    QObject::connect(proc, &QProcess::finished, proc, [safeProc](int, QProcess::ExitStatus) {
        if (QProcess* p = safeProc.data()) p->deleteLater();
    });
    QTimer::singleShot(250, reaperHost, [safeProc, pid]() {
        if (QProcess* p = safeProc.data()) {
            if (p->state() != QProcess::NotRunning) {
                if (pid > 0) ::kill(-static_cast<pid_t>(pid), SIGKILL);
                p->kill();
            }
            p->deleteLater();
        }
    });
}

// Sequential read loop until EOF so 0-byte /proc and /sys files work reliably.
FileReadResult readFileBytesSequential(const QString& path, std::size_t maxBytes) {
    FileReadResult res;
    const std::size_t cap = std::min(maxBytes == 0 ? (1024u * 1024u) : maxBytes, kHardMaxReadBytes);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        res.error = file.errorString();
        return res;
    }

    QByteArray out;
    char buf[16384];
    for (;;) {
        const qint64 n = file.read(buf, sizeof(buf));
        if (n < 0) {
            res.error = file.errorString();
            return res;
        }
        if (n == 0) break;
        const std::size_t avail = static_cast<std::size_t>(n);
        const std::size_t cur = static_cast<std::size_t>(out.size());
        if (cur + avail > cap) {
            out.append(buf, static_cast<qsizetype>(cap - cur));
            res.truncated = true;
            break;
        }
        out.append(buf, static_cast<qsizetype>(avail));
    }
    res.ok = true;
    res.bytes = std::move(out);
    return res;
}

QByteArray decodeChunkedBody(const QByteArray& raw, std::size_t maxBytes, bool* okOut) {
    QByteArray decoded;
    qsizetype pos = 0;
    while (pos < raw.size()) {
        const qsizetype crlf = raw.indexOf("\r\n", pos);
        if (crlf < 0) break;
        QByteArray sizeToken = raw.mid(pos, crlf - pos);
        const qsizetype semi = sizeToken.indexOf(';');
        if (semi >= 0) sizeToken = sizeToken.left(semi);
        bool numOk = false;
        const qulonglong chunkLen = sizeToken.trimmed().toULongLong(&numOk, 16);
        if (!numOk) {
            if (okOut) *okOut = false;
            return {};
        }
        pos = crlf + 2;
        if (chunkLen == 0) {
            if (okOut) *okOut = true;
            return decoded;
        }
        if (pos + static_cast<qsizetype>(chunkLen) > raw.size()) {
            if (okOut) *okOut = false;
            return {};
        }
        const std::size_t cur = static_cast<std::size_t>(decoded.size());
        const std::size_t take = std::min(static_cast<std::size_t>(chunkLen),
                                          cur < maxBytes ? (maxBytes - cur) : 0u);
        if (take > 0) decoded.append(raw.constData() + pos, static_cast<qsizetype>(take));
        pos += static_cast<qsizetype>(chunkLen) + 2; // skip trailing \r\n
    }
    if (okOut) *okOut = true;
    return decoded;
}

QFileDevice::Permissions posixModeToQtPerms(int mode) noexcept {
    QFileDevice::Permissions p;
    if (mode & 0400) p |= QFileDevice::ReadOwner;
    if (mode & 0200) p |= QFileDevice::WriteOwner;
    if (mode & 0100) p |= QFileDevice::ExeOwner;
    if (mode & 0040) p |= QFileDevice::ReadGroup;
    if (mode & 0020) p |= QFileDevice::WriteGroup;
    if (mode & 0010) p |= QFileDevice::ExeGroup;
    if (mode & 0004) p |= QFileDevice::ReadOther;
    if (mode & 0002) p |= QFileDevice::WriteOther;
    if (mode & 0001) p |= QFileDevice::ExeOther;
    return p;
}

void disposeTimer(const QPointer<QTimer>& safeTimer) {
    if (QTimer* t = safeTimer.data()) {
        t->stop();
        t->disconnect();
        t->deleteLater();
    }
}

void configureProcess(QProcess* proc, const QString& workingDir, const QMap<QString, QString>& extraEnv) {
    proc->setChildProcessModifier([]() { ::setpgid(0, 0); });
    if (!workingDir.isEmpty()) proc->setWorkingDirectory(workingDir);
    if (!extraEnv.isEmpty()) {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        for (auto it = extraEnv.cbegin(); it != extraEnv.cend(); ++it) {
            env.insert(detached(it.key()), detached(it.value()));
        }
        proc->setProcessEnvironment(env);
    }
}

QDBusArgument secretAttributes(const QString& pluginId, const QString& key) {
    QDBusArgument arg;
    arg.beginMap(QMetaType::fromType<QString>(), QMetaType::fromType<QString>());
    arg.beginMapEntry();
    arg << u"lerp-plugin"_s << pluginId;
    arg.endMapEntry();
    arg.beginMapEntry();
    arg << u"key"_s << key;
    arg.endMapEntry();
    arg.endMap();
    return arg;
}

} // namespace

PluginIoSession::PluginIoSession(QString pluginId,
                                 QNetworkAccessManager* sharedNam,
                                 QObject* reaperHost,
                                 DispatchFn dispatch,
                                 QObject* parent)
    : QObject(parent)
    , m_pluginId(std::move(pluginId))
    , m_nam(sharedNam)
    , m_reaperHost(reaperHost)
    , m_dispatch(std::move(dispatch)) {}

PluginIoSession::~PluginIoSession() {
    purgeAll();
}

void PluginIoSession::purgeAll() {
    if (m_selfHandle) *m_selfHandle = nullptr;
    if (m_purged && m_tasks.empty()) return;
    m_purged = true;
    auto tasks = std::move(m_tasks);
    m_tasks.clear();
    for (auto& [_, slot] : tasks) {
        if (slot.cancelled) slot.cancelled->store(true, std::memory_order_release);
        if (slot.cancelFn) {
            auto fn = std::move(slot.cancelFn);
            fn();
        }
    }
}

void PluginIoSession::cancelTask(TaskId id) {
    if (id == 0u) return;
    const auto it = m_tasks.find(id);
    if (it == m_tasks.end()) return;
    TaskSlot slot = std::move(it->second);
    m_tasks.erase(it);
    if (slot.cancelled) slot.cancelled->store(true, std::memory_order_release);
    if (slot.cancelFn) {
        auto fn = std::move(slot.cancelFn);
        fn();
    }
}

TaskId PluginIoSession::allocateTask(std::shared_ptr<std::atomic<bool>>& cancelledOut) {
    if (m_purged) return 0u;
    const TaskId id = ++m_nextId;
    TaskSlot slot;
    cancelledOut = slot.cancelled;
    m_tasks.emplace(id, std::move(slot));
    return id;
}

void PluginIoSession::setTaskCancel(TaskId id, std::function<void()> cancelFn) {
    if (const auto it = m_tasks.find(id); it != m_tasks.end()) {
        it->second.cancelFn = std::move(cancelFn);
    }
}

bool PluginIoSession::finishTask(TaskId id) {
    const auto it = m_tasks.find(id);
    if (it == m_tasks.end()) return false;
    it->second.cancelFn = nullptr;
    m_tasks.erase(it);
    return !m_purged;
}

bool PluginIoSession::isTaskLive(TaskId id) const noexcept {
    return !m_purged && m_tasks.contains(id);
}

TaskId PluginIoSession::scheduleInterval(int intervalMs, std::function<void()> callback) {
    if (m_purged || !callback) return 0u;
    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    auto cbHolder = std::make_shared<std::function<void()>>(std::move(callback));
    auto* timer = new QTimer(this);
    const int ms = std::clamp(intervalMs, 50, 86'400'000);
    QPointer<QTimer> safeTimer(timer);

    QObject::connect(timer, &QTimer::timeout, this, [this, id, cancelled, cbHolder]() {
        if (cancelled->load(std::memory_order_acquire) || !isTaskLive(id) || !*cbHolder) return;
        auto fn = *cbHolder;
        m_dispatch("interval"_L1, std::move(fn));
    });

    setTaskCancel(id, [safeTimer, cbHolder]() {
        *cbHolder = nullptr;
        disposeTimer(safeTimer);
    });

    timer->start(ms);
    return id;
}

TaskId PluginIoSession::scheduleOnce(int delayMs, std::function<void()> callback) {
    if (m_purged || !callback) return 0u;
    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    auto cbHolder = std::make_shared<std::function<void()>>(std::move(callback));
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    const int ms = std::clamp(delayMs, 0, 86'400'000);
    QPointer<QTimer> safeTimer(timer);

    QObject::connect(timer, &QTimer::timeout, this, [this, id, cancelled, safeTimer, cbHolder]() {
        if (QTimer* t = safeTimer.data()) t->deleteLater();
        if (cancelled->load(std::memory_order_acquire) || !finishTask(id)) {
            *cbHolder = nullptr;
            return;
        }
        auto fn = std::move(*cbHolder);
        if (fn) m_dispatch("once"_L1, std::move(fn));
    });

    setTaskCancel(id, [safeTimer, cbHolder]() {
        *cbHolder = nullptr;
        disposeTimer(safeTimer);
    });

    timer->start(ms);
    return id;
}

TaskId PluginIoSession::runCommand(CommandRequest req, std::function<void(const CommandResult&)> callback) {
    if (m_purged || req.program.trimmed().isEmpty()) return 0u;

    const QString program = detached(req.program.trimmed());
    QStringList args;
    args.reserve(req.args.size());
    for (const QString& a : req.args) args.append(detached(a));
    const QByteArray stdinData = detachedBytes(req.stdinData);
    const QString workingDir = detached(req.workingDir.trimmed());
    const int timeoutMs = req.timeoutMs;
    const std::size_t maxBytes = std::min(req.maxOutputBytes == 0 ? (1024u * 1024u) : req.maxOutputBytes,
                                          kHardMaxReadBytes);
    const bool stripAnsi = req.stripAnsi;

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    struct State {
        std::function<void(const CommandResult&)> cb;
        QByteArray outBuf;
        QByteArray errBuf;
        bool completed = false;
        bool timedOut = false;
        bool overflowed = false;
    };
    auto st = std::make_shared<State>();
    st->cb = std::move(callback);

    auto* proc = new QProcess(this);
    configureProcess(proc, workingDir, req.extraEnv);

    QPointer<QProcess> safeProc(proc);
    QPointer<QTimer> safeTimeout;
    if (timeoutMs > 0) {
        auto* t = new QTimer(this);
        t->setSingleShot(true);
        safeTimeout = t;
    }

    auto complete = [this, id, cancelled, safeProc, safeTimeout, st, stripAnsi](CommandStatus status,
                                                                               int exitCode,
                                                                               QString errorText) {
        if (st->completed) return;
        st->completed = true;
        if (QTimer* t = safeTimeout.data()) {
            t->stop();
            t->deleteLater();
        }
        if (QProcess* p = safeProc.data()) {
            if (status == CommandStatus::Exited) {
                if (!st->overflowed) {
                    st->outBuf.append(p->readAllStandardOutput());
                    st->errBuf.append(p->readAllStandardError());
                }
                p->deleteLater();
            } else {
                terminateProcessGroupAsync(p, m_reaperHost);
            }
        }
        if (cancelled->load(std::memory_order_acquire) || !finishTask(id)) {
            st->cb = nullptr;
            return;
        }
        CommandResult res;
        res.status = status;
        res.exitCode = exitCode;
        res.stdoutBytes = stripAnsi ? stripAnsiBytes(st->outBuf) : std::move(st->outBuf);
        res.stderrBytes = stripAnsi ? stripAnsiBytes(st->errBuf) : std::move(st->errBuf);
        res.error = std::move(errorText);
        auto cb = std::move(st->cb);
        if (cb) {
            m_dispatch("runCommand"_L1, [cb = std::move(cb), res = std::move(res)]() { cb(res); });
        }
    };

    QObject::connect(proc, &QProcess::readyReadStandardOutput, this, [safeProc, st, maxBytes, complete]() {
        QProcess* p = safeProc.data();
        if (!p || st->completed) return;
        const QByteArray chunk = p->readAllStandardOutput();
        if (static_cast<std::size_t>(st->outBuf.size() + chunk.size()) > maxBytes) {
            st->overflowed = true;
            complete(CommandStatus::OutputLimitExceeded, -1, u"stdout exceeded maxOutputBytes"_s);
            return;
        }
        st->outBuf.append(chunk);
    });

    QObject::connect(proc, &QProcess::readyReadStandardError, this, [safeProc, st, maxBytes, complete]() {
        QProcess* p = safeProc.data();
        if (!p || st->completed) return;
        const QByteArray chunk = p->readAllStandardError();
        if (static_cast<std::size_t>(st->errBuf.size() + chunk.size()) > maxBytes) {
            st->overflowed = true;
            complete(CommandStatus::OutputLimitExceeded, -1, u"stderr exceeded maxOutputBytes"_s);
            return;
        }
        st->errBuf.append(chunk);
    });

    QObject::connect(proc, &QProcess::finished, this, [st, complete](int code, QProcess::ExitStatus es) {
        if (st->completed) return;
        if (es == QProcess::NormalExit) {
            complete(CommandStatus::Exited, code, {});
        } else {
            complete(CommandStatus::Exited, code != 0 ? code : -1, u"process crashed"_s);
        }
    });

    QObject::connect(proc, &QProcess::errorOccurred, this, [safeProc, st, complete](QProcess::ProcessError err) {
        if (st->completed) return;
        if (err == QProcess::FailedToStart) {
            QProcess* p = safeProc.data();
            complete(CommandStatus::FailedToStart, -1, p ? p->errorString() : u"failed to start"_s);
        }
    });

    if (QTimer* t = safeTimeout.data()) {
        QObject::connect(t, &QTimer::timeout, this, [st, complete]() {
            if (st->completed) return;
            st->timedOut = true;
            complete(CommandStatus::TimedOut, -1, u"command timed out"_s);
        });
        t->start(timeoutMs);
    }

    setTaskCancel(id, [this, safeProc, safeTimeout, st]() {
        st->completed = true;
        st->cb = nullptr;
        disposeTimer(safeTimeout);
        if (QProcess* p = safeProc.data()) {
            terminateProcessGroupAsync(p, m_reaperHost);
        }
    });

    proc->start(program, args);
    if (!stdinData.isEmpty()) {
        proc->write(stdinData);
    }
    proc->closeWriteChannel();
    return id;
}

TaskId PluginIoSession::watchCommandLines(
    CommandRequest req,
    std::function<void(const QString& line)> onLine,
    std::function<void(CommandStatus status, int exitCode, const QString& error)> onExit) {
    if (m_purged || req.program.trimmed().isEmpty()) return 0u;

    const QString program = detached(req.program.trimmed());
    QStringList args;
    args.reserve(req.args.size());
    for (const QString& a : req.args) args.append(detached(a));
    const QString workingDir = detached(req.workingDir.trimmed());
    const bool stripAnsi = req.stripAnsi;

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    struct StreamState {
        std::function<void(const QString&)> lineCb;
        std::function<void(CommandStatus, int, const QString&)> exitCb;
        QByteArray pending;
        bool finished = false;
    };
    auto st = std::make_shared<StreamState>();
    st->lineCb = std::move(onLine);
    st->exitCb = std::move(onExit);

    auto* proc = new QProcess(this);
    configureProcess(proc, workingDir, req.extraEnv);
    proc->setStandardErrorFile(QProcess::nullDevice());
    QPointer<QProcess> safeProc(proc);

    auto emitLines = [this, id, cancelled, st, stripAnsi](bool flushTail) {
        while (!cancelled->load(std::memory_order_acquire) && isTaskLive(id)) {
            const qsizetype nl = st->pending.indexOf('\n');
            if (nl < 0) break;
            QByteArray raw = st->pending.left(nl);
            if (!raw.isEmpty() && raw.endsWith('\r')) raw.chop(1);
            st->pending.remove(0, nl + 1);
            QString text = QString::fromUtf8(raw);
            if (stripAnsi) text = stripAnsiString(std::move(text));
            if (st->lineCb) {
                auto cb = st->lineCb;
                m_dispatch("watchCommandLines"_L1, [cb = std::move(cb), text = std::move(text)]() { cb(text); });
            }
        }
        if (flushTail && !st->pending.isEmpty() && !cancelled->load(std::memory_order_acquire) && isTaskLive(id)) {
            QByteArray raw = std::move(st->pending);
            st->pending.clear();
            if (!raw.isEmpty() && raw.endsWith('\r')) raw.chop(1);
            QString text = QString::fromUtf8(raw);
            if (stripAnsi) text = stripAnsiString(std::move(text));
            if (st->lineCb) {
                auto cb = st->lineCb;
                m_dispatch("watchCommandLines"_L1, [cb = std::move(cb), text = std::move(text)]() { cb(text); });
            }
        }
    };

    QObject::connect(proc, &QProcess::readyReadStandardOutput, this, [safeProc, st, emitLines]() {
        QProcess* p = safeProc.data();
        if (!p || st->finished) return;
        st->pending.append(p->readAllStandardOutput());
        emitLines(false);
        if (static_cast<std::size_t>(st->pending.size()) > kMaxLineBytes) {
            st->pending.truncate(static_cast<qsizetype>(kMaxLineBytes));
        }
    });

    auto finish = [this, id, cancelled, safeProc, st, emitLines](CommandStatus status, int code, QString err) {
        if (st->finished) return;
        st->finished = true;
        if (QProcess* p = safeProc.data()) {
            st->pending.append(p->readAllStandardOutput());
            emitLines(true);
            p->deleteLater();
        }
        if (cancelled->load(std::memory_order_acquire) || !finishTask(id)) {
            st->lineCb = nullptr;
            st->exitCb = nullptr;
            return;
        }
        st->lineCb = nullptr;
        auto cb = std::move(st->exitCb);
        if (cb) {
            m_dispatch("watchCommandLines.exit"_L1,
                       [cb = std::move(cb), status, code, err = std::move(err)]() { cb(status, code, err); });
        }
    };

    QObject::connect(proc, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus es) {
        finish(CommandStatus::Exited, es == QProcess::NormalExit ? code : -1,
               es == QProcess::NormalExit ? QString{} : u"process crashed"_s);
    });
    QObject::connect(proc, &QProcess::errorOccurred, this, [safeProc, finish](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            QProcess* p = safeProc.data();
            finish(CommandStatus::FailedToStart, -1, p ? p->errorString() : u"failed to start"_s);
        }
    });

    setTaskCancel(id, [this, safeProc, st]() {
        st->finished = true;
        st->lineCb = nullptr;
        st->exitCb = nullptr;
        if (QProcess* p = safeProc.data()) {
            terminateProcessGroupAsync(p, m_reaperHost);
        }
    });

    proc->start(program, args);
    proc->closeWriteChannel();
    return id;
}

TaskId PluginIoSession::httpRequest(HttpRequest req, std::function<void(const HttpResult&)> callback) {
    if (m_purged || req.url.trimmed().isEmpty()) return 0u;
    if (!req.unixSocketPath.trimmed().isEmpty()) {
        return runUnixSocketHttp(std::move(req), std::move(callback));
    }
    if (!m_nam) return 0u;

    const QUrl url(detached(req.url.trimmed()));
    if (!url.isValid() || (url.scheme() != u"http" && url.scheme() != u"https")) {
        return 0u;
    }

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    QNetworkRequest netReq(url);
    netReq.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                        req.followRedirects
                            ? QNetworkRequest::NoLessSafeRedirectPolicy
                            : QNetworkRequest::ManualRedirectPolicy);
    for (auto it = req.headers.cbegin(); it != req.headers.cend(); ++it) {
        netReq.setRawHeader(detached(it.key()).toUtf8(), detached(it.value()).toUtf8());
    }

    const QByteArray verb = detached(req.method.trimmed().toUpper()).toUtf8();
    const QByteArray reqBody = detachedBytes(req.body);
    const std::size_t maxBytes = std::min(req.maxResponseBytes == 0 ? (4u * 1024u * 1024u) : req.maxResponseBytes,
                                          kHardMaxReadBytes);

    QNetworkReply* reply = m_nam->sendCustomRequest(netReq, verb.isEmpty() ? QByteArrayLiteral("GET") : verb, reqBody);
    if (!reply) {
        finishTask(id);
        return 0u;
    }

    struct HttpState {
        std::function<void(const HttpResult&)> cb;
        QByteArray body;
        bool done = false;
        bool timedOut = false;
        bool overflowed = false;
    };
    auto st = std::make_shared<HttpState>();
    st->cb = std::move(callback);

    QPointer<QNetworkReply> safeReply(reply);
    QPointer<QTimer> safeTimer;
    if (req.timeoutMs > 0) {
        auto* t = new QTimer(this);
        t->setSingleShot(true);
        safeTimer = t;
    }

    auto complete = [this, id, cancelled, safeReply, safeTimer, st]() {
        if (st->done) return;
        st->done = true;
        if (QTimer* t = safeTimer.data()) {
            t->stop();
            t->deleteLater();
        }
        HttpResult res;
        if (QNetworkReply* r = safeReply.data()) {
            if (!st->overflowed && !st->timedOut) {
                st->body.append(r->readAll());
            }
            res.statusCode = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            for (const auto& pair : r->rawHeaderPairs()) {
                res.headers.insert(QString::fromUtf8(pair.first).toLower(), QString::fromUtf8(pair.second));
            }
            res.timedOut = st->timedOut;
            if (st->timedOut) {
                res.error = u"HTTP request timed out"_s;
            } else if (st->overflowed) {
                res.error = u"HTTP response exceeded maxResponseBytes"_s;
            } else if (r->error() != QNetworkReply::NoError && res.statusCode == 0) {
                res.error = r->errorString();
            } else {
                res.ok = (res.statusCode >= 200 && res.statusCode < 400);
                if (!res.ok) res.error = r->errorString();
            }
            res.body = std::move(st->body);
            r->deleteLater();
        }
        if (cancelled->load(std::memory_order_acquire) || !finishTask(id)) {
            st->cb = nullptr;
            return;
        }
        auto cb = std::move(st->cb);
        if (cb) {
            m_dispatch("httpRequest"_L1, [cb = std::move(cb), res = std::move(res)]() { cb(res); });
        }
    };

    QObject::connect(reply, &QNetworkReply::readyRead, this, [safeReply, st, maxBytes, complete]() {
        QNetworkReply* r = safeReply.data();
        if (!r || st->done) return;
        const QByteArray chunk = r->readAll();
        if (static_cast<std::size_t>(st->body.size() + chunk.size()) > maxBytes) {
            st->overflowed = true;
            r->abort();
            complete();
            return;
        }
        st->body.append(chunk);
    });

    QObject::connect(reply, &QNetworkReply::finished, this, [complete]() { complete(); });

    if (QTimer* t = safeTimer.data()) {
        QObject::connect(t, &QTimer::timeout, this, [safeReply, st, complete]() {
            if (st->done) return;
            st->timedOut = true;
            if (QNetworkReply* r = safeReply.data()) r->abort();
            complete();
        });
        t->start(req.timeoutMs);
    }

    setTaskCancel(id, [safeReply, safeTimer, st]() {
        st->done = true;
        st->cb = nullptr;
        disposeTimer(safeTimer);
        if (QNetworkReply* r = safeReply.data()) {
            r->disconnect();
            r->abort();
            r->deleteLater();
        }
    });

    return id;
}

TaskId PluginIoSession::runUnixSocketHttp(HttpRequest req, std::function<void(const HttpResult&)> callback) {
    const QString sockPath = detached(req.unixSocketPath.trimmed());
    const QUrl url(detached(req.url.trimmed()));
    QString target = url.path(QUrl::FullyEncoded);
    if (target.isEmpty()) target = u"/"_s;
    if (url.hasQuery()) target += u'?' + url.query(QUrl::FullyEncoded);
    const QString hostHdr = url.host().isEmpty() ? u"localhost"_s : url.host();
    const QByteArray verb = req.method.trimmed().isEmpty() ? QByteArrayLiteral("GET")
                                                           : detached(req.method.trimmed().toUpper()).toUtf8();
    const QByteArray reqBody = detachedBytes(req.body);
    const std::size_t maxBytes = std::min(req.maxResponseBytes == 0 ? (4u * 1024u * 1024u) : req.maxResponseBytes,
                                          kHardMaxReadBytes);

    QByteArray wire = verb + ' ' + target.toUtf8() + " HTTP/1.1\r\n";
    bool hasHost = false;
    for (auto it = req.headers.cbegin(); it != req.headers.cend(); ++it) {
        if (it.key().compare(u"host"_s, Qt::CaseInsensitive) == 0) hasHost = true;
        wire += detached(it.key()).toUtf8() + ": " + detached(it.value()).toUtf8() + "\r\n";
    }
    if (!hasHost) wire += "Host: " + hostHdr.toUtf8() + "\r\n";
    if (!reqBody.isEmpty()) {
        wire += "Content-Length: " + QByteArray::number(reqBody.size()) + "\r\n";
    }
    wire += "Connection: close\r\n\r\n";
    wire += reqBody;

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    struct SockState {
        std::function<void(const HttpResult&)> cb;
        QByteArray raw;
        bool done = false;
        bool timedOut = false;
        bool overflowed = false;
    };
    auto st = std::make_shared<SockState>();
    st->cb = std::move(callback);

    auto* sock = new QLocalSocket(this);
    QPointer<QLocalSocket> safeSock(sock);
    QPointer<QTimer> safeTimer;
    if (req.timeoutMs > 0) {
        auto* t = new QTimer(this);
        t->setSingleShot(true);
        safeTimer = t;
    }

    auto complete = [this, id, cancelled, safeSock, safeTimer, st, maxBytes](QString sockError) {
        if (st->done) return;
        st->done = true;
        if (QTimer* t = safeTimer.data()) {
            t->stop();
            t->deleteLater();
        }
        if (QLocalSocket* s = safeSock.data()) {
            s->disconnect();
            s->abort();
            s->deleteLater();
        }
        if (cancelled->load(std::memory_order_acquire) || !finishTask(id)) {
            st->cb = nullptr;
            return;
        }
        HttpResult res;
        res.timedOut = st->timedOut;
        if (st->timedOut) {
            res.error = u"Unix-socket HTTP request timed out"_s;
        } else if (st->overflowed) {
            res.error = u"Unix-socket HTTP response exceeded maxResponseBytes"_s;
        } else if (!sockError.isEmpty() && st->raw.isEmpty()) {
            res.error = std::move(sockError);
        } else {
            const qsizetype sep = st->raw.indexOf("\r\n\r\n");
            if (sep < 0) {
                res.error = u"malformed HTTP response"_s;
            } else {
                const QList<QByteArray> hdrLines = st->raw.left(sep).split('\n');
                if (!hdrLines.isEmpty()) {
                    const QList<QByteArray> statusParts = hdrLines[0].trimmed().split(' ');
                    if (statusParts.size() >= 2) res.statusCode = statusParts[1].toInt();
                }
                for (qsizetype i = 1; i < hdrLines.size(); ++i) {
                    const QByteArray line = hdrLines[i].trimmed();
                    const qsizetype colon = line.indexOf(':');
                    if (colon <= 0) continue;
                    res.headers.insert(QString::fromUtf8(line.left(colon)).trimmed().toLower(),
                                       QString::fromUtf8(line.mid(colon + 1)).trimmed());
                }
                QByteArray body = st->raw.mid(sep + 4);
                if (res.headers.value(u"transfer-encoding"_s).toLower().contains(u"chunked"_s)) {
                    bool chunkOk = false;
                    body = decodeChunkedBody(body, maxBytes, &chunkOk);
                    if (!chunkOk) res.error = u"malformed chunked HTTP body"_s;
                }
                res.body = std::move(body);
                res.ok = res.error.isEmpty() && (res.statusCode >= 200 && res.statusCode < 400);
            }
        }
        auto cb = std::move(st->cb);
        if (cb) {
            m_dispatch("httpRequest.unix"_L1, [cb = std::move(cb), res = std::move(res)]() { cb(res); });
        }
    };

    QObject::connect(sock, &QLocalSocket::connected, this, [safeSock, wire]() {
        if (QLocalSocket* s = safeSock.data()) s->write(wire);
    });
    QObject::connect(sock, &QLocalSocket::readyRead, this, [safeSock, st, maxBytes, complete]() {
        QLocalSocket* s = safeSock.data();
        if (!s || st->done) return;
        const QByteArray chunk = s->readAll();
        if (static_cast<std::size_t>(st->raw.size() + chunk.size()) > maxBytes + 65536u) {
            st->overflowed = true;
            complete({});
            return;
        }
        st->raw.append(chunk);
    });
    QObject::connect(sock, &QLocalSocket::disconnected, this, [safeSock, st, complete]() {
        if (QLocalSocket* s = safeSock.data()) st->raw.append(s->readAll());
        complete({});
    });
    QObject::connect(sock, &QLocalSocket::errorOccurred, this,
                     [safeSock, st, complete](QLocalSocket::LocalSocketError err) {
        if (err == QLocalSocket::PeerClosedError) return; // handled by disconnected
        if (QLocalSocket* s = safeSock.data()) complete(s->errorString());
    });

    if (QTimer* t = safeTimer.data()) {
        QObject::connect(t, &QTimer::timeout, this, [st, complete]() {
            if (st->done) return;
            st->timedOut = true;
            complete({});
        });
        t->start(req.timeoutMs);
    }

    setTaskCancel(id, [safeSock, safeTimer, st]() {
        st->done = true;
        st->cb = nullptr;
        disposeTimer(safeTimer);
        if (QLocalSocket* s = safeSock.data()) {
            s->disconnect();
            s->abort();
            s->deleteLater();
        }
    });

    sock->connectToServer(sockPath);
    return id;
}

bool PluginIoSession::readFileSync(const QString& path, QByteArray* out, std::size_t maxBytes) {
    if (!out || path.trimmed().isEmpty()) return false;
    const FileReadResult res = readFileBytesSequential(path, maxBytes);
    if (!res.ok) return false;
    *out = res.bytes;
    return true;
}

bool PluginIoSession::writeFileAtomic(const QString& path, QByteArrayView bytes, int mode) {
    if (path.trimmed().isEmpty()) return false;
    const QString cleanPath = detached(path);
    const QString parentDir = QFileInfo(cleanPath).absolutePath();
    if (!parentDir.isEmpty() && !QDir().mkpath(parentDir)) return false;

    QSaveFile sf(cleanPath);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (!sf.setPermissions(posixModeToQtPerms(mode))) {
        sf.cancelWriting();
        return false;
    }
    if (!bytes.isEmpty() && sf.write(bytes.data(), bytes.size()) != bytes.size()) {
        sf.cancelWriting();
        return false;
    }
    sf.flush();
    if (const int fd = sf.handle(); fd >= 0) {
        (void)::fsync(fd);
    }
    return sf.commit();
}

TaskId PluginIoSession::readFileAsync(const QString& path, std::size_t maxBytes,
                                      std::function<void(const FileReadResult&)> callback) {
    if (m_purged || path.trimmed().isEmpty()) return 0u;
    const QString ownPath = detached(path);

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    auto cbHolder = std::make_shared<std::function<void(const FileReadResult&)>>(std::move(callback));
    setTaskCancel(id, [cbHolder]() { *cbHolder = nullptr; });

    const auto selfHandle = m_selfHandle;
    QThreadPool::globalInstance()->start([selfHandle, id, cancelled, ownPath, maxBytes, cbHolder]() {
        if (cancelled->load(std::memory_order_acquire)) return;
        FileReadResult res = readFileBytesSequential(ownPath, maxBytes);
        if (cancelled->load(std::memory_order_acquire)) return;
        QCoreApplication* app = QCoreApplication::instance();
        if (!app) return;
        QMetaObject::invokeMethod(
            app,
            [selfHandle, id, cancelled, cbHolder, res = std::move(res)]() mutable {
                PluginIoSession* self = selfHandle ? *selfHandle : nullptr;
                if (!self || cancelled->load(std::memory_order_acquire) || !self->finishTask(id)) {
                    *cbHolder = nullptr;
                    return;
                }
                auto cb = std::move(*cbHolder);
                if (cb) {
                    self->m_dispatch("readFileAsync"_L1,
                                     [cb = std::move(cb), res = std::move(res)]() { cb(res); });
                }
            },
            Qt::QueuedConnection);
    });

    return id;
}

TaskId PluginIoSession::readJsonAsync(const QString& path, std::size_t maxBytes,
                                      std::function<void(const JsonReadResult&)> callback) {
    if (m_purged || path.trimmed().isEmpty()) return 0u;
    const QString ownPath = detached(path);

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    auto cbHolder = std::make_shared<std::function<void(const JsonReadResult&)>>(std::move(callback));
    setTaskCancel(id, [cbHolder]() { *cbHolder = nullptr; });

    const auto selfHandle = m_selfHandle;
    QThreadPool::globalInstance()->start([selfHandle, id, cancelled, ownPath, maxBytes, cbHolder]() {
        if (cancelled->load(std::memory_order_acquire)) return;
        const FileReadResult raw = readFileBytesSequential(ownPath, maxBytes);
        if (cancelled->load(std::memory_order_acquire)) return;
        JsonReadResult res;
        if (!raw.ok) {
            res.error = raw.error;
        } else {
            QJsonParseError jerr{};
            res.document = QJsonDocument::fromJson(raw.bytes, &jerr);
            if (jerr.error != QJsonParseError::NoError) {
                res.error = jerr.errorString();
            } else {
                res.ok = true;
            }
        }
        if (cancelled->load(std::memory_order_acquire)) return;
        QCoreApplication* app = QCoreApplication::instance();
        if (!app) return;
        QMetaObject::invokeMethod(
            app,
            [selfHandle, id, cancelled, cbHolder, res = std::move(res)]() mutable {
                PluginIoSession* self = selfHandle ? *selfHandle : nullptr;
                if (!self || cancelled->load(std::memory_order_acquire) || !self->finishTask(id)) {
                    *cbHolder = nullptr;
                    return;
                }
                auto cb = std::move(*cbHolder);
                if (cb) {
                    self->m_dispatch("readJsonAsync"_L1,
                                     [cb = std::move(cb), res = std::move(res)]() { cb(res); });
                }
            },
            Qt::QueuedConnection);
    });

    return id;
}

TaskId PluginIoSession::watchFile(const QString& path, std::function<void()> onChanged, int debounceMs) {
    if (m_purged || path.trimmed().isEmpty() || !onChanged) return 0u;
    const QString targetPath = QFileInfo(detached(path)).absoluteFilePath();
    const QString parentDir = QFileInfo(targetPath).absolutePath();

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    auto cbHolder = std::make_shared<std::function<void()>>(std::move(onChanged));
    auto* watcher = new QFileSystemWatcher(this);
    auto* debounce = new QTimer(this);
    debounce->setSingleShot(true);
    const int delay = std::clamp(debounceMs, 0, 10000);

    QPointer<QFileSystemWatcher> safeWatcher(watcher);
    QPointer<QTimer> safeDebounce(debounce);

    auto rearmWatch = [safeWatcher, targetPath, parentDir]() {
        QFileSystemWatcher* w = safeWatcher.data();
        if (!w) return;
        if (QFileInfo::exists(parentDir) && !w->directories().contains(parentDir)) {
            w->addPath(parentDir);
        }
        if (QFileInfo::exists(targetPath) && !w->files().contains(targetPath)) {
            w->addPath(targetPath);
        }
    };
    rearmWatch();

    auto trigger = [safeDebounce, delay, rearmWatch]() {
        rearmWatch();
        if (QTimer* t = safeDebounce.data()) t->start(delay);
    };

    QObject::connect(watcher, &QFileSystemWatcher::fileChanged, this, [trigger](const QString&) { trigger(); });
    QObject::connect(watcher, &QFileSystemWatcher::directoryChanged, this, [trigger](const QString&) { trigger(); });

    QObject::connect(debounce, &QTimer::timeout, this, [this, id, cancelled, cbHolder, rearmWatch]() {
        rearmWatch();
        if (cancelled->load(std::memory_order_acquire) || !isTaskLive(id) || !*cbHolder) return;
        auto fn = *cbHolder;
        m_dispatch("watchFile"_L1, std::move(fn));
    });

    setTaskCancel(id, [safeWatcher, safeDebounce, cbHolder]() {
        *cbHolder = nullptr;
        disposeTimer(safeDebounce);
        if (QFileSystemWatcher* w = safeWatcher.data()) {
            w->disconnect();
            w->deleteLater();
        }
    });

    return id;
}

// Secret Service (org.freedesktop.secrets) helpers over session D-Bus
namespace {

template <typename CbHolder, typename OnReply>
void dispatchSecretDbusStep(PluginIoSession* session,
                            TaskId id,
                            const std::shared_ptr<std::atomic<bool>>& cancelled,
                            const std::shared_ptr<CbHolder>& cbHolder,
                            QDBusConnection bus,
                            const QDBusMessage& msg,
                            std::function<void(TaskId, std::function<void()>)> registerCancel,
                            std::function<bool(TaskId)> isLive,
                            OnReply&& onReply) {
    auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(msg, 5000), session);
    QPointer<QDBusPendingCallWatcher> safeWatcher(watcher);
    registerCancel(id, [cbHolder, safeWatcher]() {
        *cbHolder = nullptr;
        if (auto* w = safeWatcher.data()) {
            w->disconnect();
            w->deleteLater();
        }
    });
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, session,
                     [id, cancelled, isLive = std::move(isLive),
                      cb = std::forward<OnReply>(onReply)](QDBusPendingCallWatcher* w) {
        const QDBusMessage reply = w->reply();
        w->deleteLater();
        if (cancelled->load(std::memory_order_acquire) || !isLive(id)) return;
        cb(reply);
    });
}

QDBusMessage makeOpenSecretSessionCall() {
    QDBusMessage msg = QDBusMessage::createMethodCall(
        u"org.freedesktop.secrets"_s, u"/org/freedesktop/secrets"_s,
        u"org.freedesktop.Secret.Service"_s, u"OpenSession"_s);
    msg << u"plain"_s << QVariant::fromValue(QDBusVariant(QString{}));
    return msg;
}

QDBusMessage makeSearchSecretItemsCall(const QString& pluginId, const QString& key) {
    QDBusMessage msg = QDBusMessage::createMethodCall(
        u"org.freedesktop.secrets"_s, u"/org/freedesktop/secrets"_s,
        u"org.freedesktop.Secret.Service"_s, u"SearchItems"_s);
    msg << QVariant::fromValue(secretAttributes(pluginId, key));
    return msg;
}

} // namespace

TaskId PluginIoSession::getSecret(const QString& key, std::function<void(const SecretResult&)> callback) {
    if (m_purged || key.trimmed().isEmpty() || !callback) return 0u;
    const QString ownKey = detached(key.trimmed());
    const QString ownPlugin = m_pluginId;

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    auto cbHolder = std::make_shared<std::function<void(const SecretResult&)>>(std::move(callback));
    auto finish = [this, id, cancelled, cbHolder](SecretResult res) {
        if (cancelled->load(std::memory_order_acquire) || !finishTask(id)) {
            *cbHolder = nullptr;
            return;
        }
        auto cb = std::move(*cbHolder);
        if (cb) m_dispatch("getSecret"_L1, [cb = std::move(cb), res = std::move(res)]() { cb(res); });
    };

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        QTimer::singleShot(0, this, [finish]() { finish({false, false, {}, u"session D-Bus unavailable"_s}); });
        setTaskCancel(id, [cbHolder]() { *cbHolder = nullptr; });
        return id;
    }

    auto regCancel = [this](TaskId tid, std::function<void()> fn) { setTaskCancel(tid, std::move(fn)); };
    auto live = [this](TaskId tid) { return isTaskLive(tid); };

    dispatchSecretDbusStep(
        this, id, cancelled, cbHolder, bus, makeOpenSecretSessionCall(), regCancel, live,
        [this, id, cancelled, cbHolder, bus, ownPlugin, ownKey, finish, regCancel, live](const QDBusMessage& reply) {
            if (reply.type() == QDBusMessage::ErrorMessage || reply.arguments().size() < 2) {
                finish({false, false, {}, reply.errorMessage().isEmpty() ? u"Secret Service unavailable"_s : reply.errorMessage()});
                return;
            }
            const QDBusObjectPath sessionPath = reply.arguments().at(1).value<QDBusObjectPath>();
            dispatchSecretDbusStep(
                this, id, cancelled, cbHolder, bus, makeSearchSecretItemsCall(ownPlugin, ownKey), regCancel, live,
                [this, id, cancelled, cbHolder, bus, sessionPath, finish, regCancel, live](const QDBusMessage& sReply) {
                    if (sReply.type() == QDBusMessage::ErrorMessage || sReply.arguments().isEmpty()) {
                        finish({false, false, {}, sReply.errorMessage()});
                        return;
                    }
                    QList<QDBusObjectPath> unlocked;
                    sReply.arguments().at(0).value<QDBusArgument>() >> unlocked;
                    if (unlocked.isEmpty()) {
                        finish({true, false, {}, {}});
                        return;
                    }
                    QDBusMessage getCall = QDBusMessage::createMethodCall(
                        u"org.freedesktop.secrets"_s, unlocked.first().path(),
                        u"org.freedesktop.Secret.Item"_s, u"GetSecret"_s);
                    getCall << QVariant::fromValue(sessionPath);
                    dispatchSecretDbusStep(
                        this, id, cancelled, cbHolder, bus, getCall, regCancel, live,
                        [finish](const QDBusMessage& gReply) {
                            if (gReply.type() == QDBusMessage::ErrorMessage || gReply.arguments().isEmpty()) {
                                finish({false, false, {}, gReply.errorMessage()});
                                return;
                            }
                            const auto structArg = gReply.arguments().at(0).value<QDBusArgument>();
                            QDBusObjectPath sess;
                            QByteArray params, value;
                            QString contentType;
                            structArg.beginStructure();
                            structArg >> sess >> params >> value >> contentType;
                            structArg.endStructure();
                            finish({true, true, QString::fromUtf8(value), {}});
                        });
                });
        });

    return id;
}

TaskId PluginIoSession::setSecret(const QString& key, const QString& value,
                                  std::function<void(bool ok, const QString& error)> callback) {
    if (m_purged || key.trimmed().isEmpty()) return 0u;
    const QString ownKey = detached(key.trimmed());
    const QByteArray ownVal = detached(value).toUtf8();
    const QString ownPlugin = m_pluginId;

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    auto cbHolder = std::make_shared<std::function<void(bool, const QString&)>>(std::move(callback));
    auto finish = [this, id, cancelled, cbHolder](bool ok, QString err) {
        if (cancelled->load(std::memory_order_acquire) || !finishTask(id)) {
            *cbHolder = nullptr;
            return;
        }
        auto cb = std::move(*cbHolder);
        if (cb) m_dispatch("setSecret"_L1, [cb = std::move(cb), ok, err = std::move(err)]() { cb(ok, err); });
    };

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        QTimer::singleShot(0, this, [finish]() { finish(false, u"session D-Bus unavailable"_s); });
        setTaskCancel(id, [cbHolder]() { *cbHolder = nullptr; });
        return id;
    }

    auto regCancel = [this](TaskId tid, std::function<void()> fn) { setTaskCancel(tid, std::move(fn)); };
    auto live = [this](TaskId tid) { return isTaskLive(tid); };

    dispatchSecretDbusStep(
        this, id, cancelled, cbHolder, bus, makeOpenSecretSessionCall(), regCancel, live,
        [this, id, cancelled, cbHolder, bus, ownPlugin, ownKey, ownVal, finish, regCancel, live](const QDBusMessage& reply) {
            if (reply.type() == QDBusMessage::ErrorMessage || reply.arguments().size() < 2) {
                finish(false, reply.errorMessage().isEmpty() ? u"Secret Service unavailable"_s : reply.errorMessage());
                return;
            }
            const QDBusObjectPath sessionPath = reply.arguments().at(1).value<QDBusObjectPath>();
            QVariantMap props;
            props.insert(u"org.freedesktop.Secret.Item.Label"_s, u"Lerp Plugin: %1 (%2)"_s.arg(ownPlugin, ownKey));
            props.insert(u"org.freedesktop.Secret.Item.Attributes"_s,
                         QVariant::fromValue(secretAttributes(ownPlugin, ownKey)));

            QDBusArgument secretArg;
            secretArg.beginStructure();
            secretArg << sessionPath << QByteArray{} << ownVal << u"text/plain"_s;
            secretArg.endStructure();

            QDBusMessage createCall = QDBusMessage::createMethodCall(
                u"org.freedesktop.secrets"_s, u"/org/freedesktop/secrets/aliases/default"_s,
                u"org.freedesktop.Secret.Collection"_s, u"CreateItem"_s);
            createCall << props << QVariant::fromValue(secretArg) << true;
            dispatchSecretDbusStep(
                this, id, cancelled, cbHolder, bus, createCall, regCancel, live,
                [finish](const QDBusMessage& cReply) {
                    finish(cReply.type() != QDBusMessage::ErrorMessage, cReply.errorMessage());
                });
        });

    return id;
}

TaskId PluginIoSession::deleteSecret(const QString& key,
                                     std::function<void(bool ok, const QString& error)> callback) {
    if (m_purged || key.trimmed().isEmpty()) return 0u;
    const QString ownKey = detached(key.trimmed());
    const QString ownPlugin = m_pluginId;

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    auto cbHolder = std::make_shared<std::function<void(bool, const QString&)>>(std::move(callback));
    auto finish = [this, id, cancelled, cbHolder](bool ok, QString err) {
        if (cancelled->load(std::memory_order_acquire) || !finishTask(id)) {
            *cbHolder = nullptr;
            return;
        }
        auto cb = std::move(*cbHolder);
        if (cb) m_dispatch("deleteSecret"_L1, [cb = std::move(cb), ok, err = std::move(err)]() { cb(ok, err); });
    };

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        QTimer::singleShot(0, this, [finish]() { finish(false, u"session D-Bus unavailable"_s); });
        setTaskCancel(id, [cbHolder]() { *cbHolder = nullptr; });
        return id;
    }

    auto regCancel = [this](TaskId tid, std::function<void()> fn) { setTaskCancel(tid, std::move(fn)); };
    auto live = [this](TaskId tid) { return isTaskLive(tid); };

    dispatchSecretDbusStep(
        this, id, cancelled, cbHolder, bus, makeSearchSecretItemsCall(ownPlugin, ownKey), regCancel, live,
        [this, id, cancelled, cbHolder, bus, finish, regCancel, live](const QDBusMessage& sReply) {
            if (sReply.type() == QDBusMessage::ErrorMessage || sReply.arguments().isEmpty()) {
                finish(false, sReply.errorMessage());
                return;
            }
            QList<QDBusObjectPath> unlocked;
            sReply.arguments().at(0).value<QDBusArgument>() >> unlocked;
            if (unlocked.isEmpty()) {
                finish(true, {});
                return;
            }
            QDBusMessage delCall = QDBusMessage::createMethodCall(
                u"org.freedesktop.secrets"_s, unlocked.first().path(),
                u"org.freedesktop.Secret.Item"_s, u"Delete"_s);
            dispatchSecretDbusStep(
                this, id, cancelled, cbHolder, bus, delCall, regCancel, live,
                [finish](const QDBusMessage& dReply) {
                    finish(dReply.type() != QDBusMessage::ErrorMessage, dReply.errorMessage());
                });
        });

    return id;
}

TaskId PluginIoSession::watchClipboard(std::function<void(const QString& text)> onChanged) {
    if (m_purged || !onChanged) return 0u;
    QClipboard* cb = QGuiApplication::clipboard();
    if (!cb) return 0u;

    std::shared_ptr<std::atomic<bool>> cancelled;
    const TaskId id = allocateTask(cancelled);
    if (id == 0u) return 0u;

    auto cbHolder = std::make_shared<std::function<void(const QString&)>>(std::move(onChanged));
    auto conn = QObject::connect(cb, &QClipboard::dataChanged, this, [this, id, cancelled, cb, cbHolder]() {
        if (cancelled->load(std::memory_order_acquire) || !isTaskLive(id) || !*cbHolder) return;
        const QString text = cb->text();
        auto fn = *cbHolder;
        m_dispatch("watchClipboard"_L1, [fn = std::move(fn), text]() { fn(text); });
    });

    setTaskCancel(id, [conn, cbHolder]() {
        *cbHolder = nullptr;
        QObject::disconnect(conn);
    });
    return id;
}

} // namespace lerp::shell::plugin

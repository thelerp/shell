#include "platform/SessionLockMonitor.hpp"

#include "platform/IdleController.hpp"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QVector>

#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace lerp::shell {

namespace {

constexpr int kDbusTimeoutMs = 2000;
constexpr int kInitialProbeDelayMs = 250;
constexpr int kRetryProbeDelayMs = 500;
constexpr int kLerpLockPollIntervalMs = 2000;

constexpr auto kLogin1Service = "org.freedesktop.login1";
constexpr auto kLogin1ManagerPath = "/org/freedesktop/login1";
constexpr auto kLogin1ManagerIface = "org.freedesktop.login1.Manager";
constexpr auto kLogin1SessionIface = "org.freedesktop.login1.Session";
constexpr auto kDbusPropsIface = "org.freedesktop.DBus.Properties";

[[nodiscard]] bool isValidSessionObjectPath(const QString& path) {
    return !path.isEmpty()
        && path.startsWith(QLatin1StringView("/org/freedesktop/login1/session/"))
        && !path.endsWith(QLatin1StringView("/auto"));
}

struct SessionCandidate {
    QString id;
    quint32 uid = 0;
    QString user;
    QString seat;
    QString path;
    QString type;
    QString state;
    QString sessionClass;
    bool propsLoaded = false;
};

[[nodiscard]] int scoreCandidate(const SessionCandidate& c,
                                 const QString& envSessionId,
                                 const QString& envSeat) {
    int score = 0;
    if (!envSessionId.isEmpty() && c.id == envSessionId) {
        score += 200;
    }
    if (c.type.compare(QLatin1StringView("wayland"), Qt::CaseInsensitive) == 0) {
        score += 100;
    } else if (c.type.compare(QLatin1StringView("x11"), Qt::CaseInsensitive) == 0) {
        score += 50;
    }
    if (c.state.compare(QLatin1StringView("active"), Qt::CaseInsensitive) == 0) {
        score += 40;
    } else if (c.state.compare(QLatin1StringView("online"), Qt::CaseInsensitive) == 0) {
        score += 10;
    }
    if (c.sessionClass.compare(QLatin1StringView("user"), Qt::CaseInsensitive) == 0) {
        score += 20;
    }
    if (!c.seat.isEmpty()) {
        score += 15;
        if (!envSeat.isEmpty() && c.seat == envSeat) {
            score += 15;
        }
    }
    return score;
}

} // namespace

SessionLockMonitor::SessionLockMonitor(IdleController* idle, QObject* parent)
    : QObject(parent)
    , m_idle(idle) {
    m_lockProbeTimer.setSingleShot(true);
    connect(&m_lockProbeTimer, &QTimer::timeout, this, [this]() {
        refreshLockState();
        if (!isLocked() && m_probeRetriesLeft > 0) {
            --m_probeRetriesLeft;
            m_lockProbeTimer.start(kRetryProbeDelayMs);
        }
    });

    m_lerpLockPollTimer.setInterval(kLerpLockPollIntervalMs);
    m_lerpLockPollTimer.setTimerType(Qt::VeryCoarseTimer);
    connect(&m_lerpLockPollTimer, &QTimer::timeout, this, &SessionLockMonitor::refreshLockState);

    if (m_idle) {
        connect(m_idle, &IdleController::lockRequested, this, [this]() {
            if (!m_started) {
                return;
            }
            refreshLockState();
            m_probeRetriesLeft = 3;
            m_lockProbeTimer.start(kInitialProbeDelayMs);
        });
    }
}

SessionLockMonitor::~SessionLockMonitor() {
    stop();
}

void SessionLockMonitor::start() {
    if (m_started) {
        return;
    }
    m_started = true;
    updateLockState(/*emitSignal=*/false);

    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.isConnected()) {
        return;
    }

    if (!m_managerConnected) {
        m_managerConnected = bus.connect(QLatin1StringView(kLogin1Service),
                                         QLatin1StringView(kLogin1ManagerPath),
                                         QLatin1StringView(kLogin1ManagerIface),
                                         QStringLiteral("PrepareForSleep"),
                                         this,
                                         SLOT(onPrepareForSleep(bool)));
    }

    resolveSessionPath();
}

void SessionLockMonitor::stop() {
    m_lockProbeTimer.stop();
    m_lerpLockPollTimer.stop();
    m_probeRetriesLeft = 0;

    if (!m_started && !m_managerConnected && m_sessionPath.isEmpty()) {
        return;
    }
    m_started = false;

    detachSession();

    if (m_managerConnected) {
        m_managerConnected = false;
        QDBusConnection bus = QDBusConnection::systemBus();
        if (bus.isConnected()) {
            bus.disconnect(QLatin1StringView(kLogin1Service),
                           QLatin1StringView(kLogin1ManagerPath),
                           QLatin1StringView(kLogin1ManagerIface),
                           QStringLiteral("PrepareForSleep"),
                           this,
                           SLOT(onPrepareForSleep(bool)));
        }
    }
}

void SessionLockMonitor::refreshLockState() {
    updateLockState(/*emitSignal=*/true);
}

bool SessionLockMonitor::probeLockedNow() const {
    return m_logindLocked || probeLerpLockActive();
}

bool SessionLockMonitor::probeLerpLockActive() {
    const QString rt = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (!rt.isEmpty() && QFileInfo::exists(rt + QStringLiteral("/lerp-lock/locked"))) {
        return true;
    }

    const QString lockPath = !rt.isEmpty()
        ? QDir(rt).filePath(QStringLiteral("lerp-lock.lock"))
        : QStringLiteral("/tmp/lerp-lock-%1.lock").arg(static_cast<qulonglong>(::getuid()));
    QFile f(lockPath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }

    bool ok = false;
    const qint64 pid = QString::fromLatin1(f.read(32)).trimmed().toLongLong(&ok);
    if (!ok || pid <= 1) {
        return false;
    }

    const QString procDir = QStringLiteral("/proc/%1").arg(pid);
    struct stat st {};
    if (::stat(procDir.toLatin1().constData(), &st) != 0 || st.st_uid != ::getuid()) {
        return false;
    }
    QFile commFile(procDir + QStringLiteral("/comm"));
    if (!commFile.open(QIODevice::ReadOnly)) {
        return false;
    }
    return commFile.read(64).trimmed() == "lerp-lock";
}

void SessionLockMonitor::resolveSessionPath() {
    QDBusConnection bus = QDBusConnection::systemBus();
    if (!m_started || !bus.isConnected()) {
        return;
    }

    const QString envSessionId = qEnvironmentVariable("XDG_SESSION_ID").trimmed();
    if (!envSessionId.isEmpty() && envSessionId != QLatin1StringView("auto")) {
        QDBusMessage call = QDBusMessage::createMethodCall(
            QLatin1StringView(kLogin1Service),
            QLatin1StringView(kLogin1ManagerPath),
            QLatin1StringView(kLogin1ManagerIface),
            QStringLiteral("GetSession"));
        call << envSessionId;

        auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(call, kDbusTimeoutMs), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this,
                [this](QDBusPendingCallWatcher* w) {
                    const QDBusPendingReply<QDBusObjectPath> reply = *w;
                    w->deleteLater();
                    if (!m_started) {
                        return;
                    }
                    const QString path = reply.isValid() ? reply.value().path() : QString();
                    if (isValidSessionObjectPath(path)) {
                        attachSession(path);
                    } else {
                        resolveViaListSessions();
                    }
                });
        return;
    }

    resolveViaListSessions();
}

void SessionLockMonitor::resolveViaListSessions() {
    QDBusConnection bus = QDBusConnection::systemBus();
    if (!m_started || !bus.isConnected()) {
        return;
    }

    QDBusMessage call = QDBusMessage::createMethodCall(
        QLatin1StringView(kLogin1Service),
        QLatin1StringView(kLogin1ManagerPath),
        QLatin1StringView(kLogin1ManagerIface),
        QStringLiteral("ListSessions"));

    auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(call, kDbusTimeoutMs), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this](QDBusPendingCallWatcher* w) {
                const QDBusMessage reply = w->reply();
                w->deleteLater();
                if (!m_started) {
                    return;
                }
                if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) {
                    resolveViaPid();
                    return;
                }

                const quint32 myUid = static_cast<quint32>(::getuid());
                QVector<SessionCandidate> candidates;
                const QDBusArgument arg = reply.arguments().constFirst().value<QDBusArgument>();
                if (arg.currentType() == QDBusArgument::ArrayType) {
                    arg.beginArray();
                    while (!arg.atEnd()) {
                        SessionCandidate c;
                        QDBusObjectPath objPath;
                        arg.beginStructure();
                        arg >> c.id >> c.uid >> c.user >> c.seat >> objPath;
                        arg.endStructure();
                        c.path = objPath.path();
                        if (c.uid == myUid && isValidSessionObjectPath(c.path)) {
                            candidates.push_back(std::move(c));
                        }
                    }
                    arg.endArray();
                }

                if (candidates.isEmpty()) {
                    resolveViaPid();
                    return;
                }

                QDBusConnection sysBus = QDBusConnection::systemBus();
                if (!sysBus.isConnected()) {
                    return;
                }

                struct BatchState {
                    QVector<SessionCandidate> candidates;
                    int remaining = 0;
                };
                auto batch = std::make_shared<BatchState>();
                batch->candidates = std::move(candidates);
                batch->remaining = static_cast<int>(batch->candidates.size());

                QPointer<SessionLockMonitor> self(this);
                for (qsizetype i = 0; i < batch->candidates.size(); ++i) {
                    QDBusMessage propCall = QDBusMessage::createMethodCall(
                        QLatin1StringView(kLogin1Service),
                        batch->candidates[i].path,
                        QLatin1StringView(kDbusPropsIface),
                        QStringLiteral("GetAll"));
                    propCall << QLatin1StringView(kLogin1SessionIface);

                    auto* pw = new QDBusPendingCallWatcher(
                        sysBus.asyncCall(propCall, kDbusTimeoutMs), this);
                    connect(pw, &QDBusPendingCallWatcher::finished, this,
                            [self, batch, i](QDBusPendingCallWatcher* propWatcher) {
                                const QDBusPendingReply<QVariantMap> propReply = *propWatcher;
                                propWatcher->deleteLater();
                                if (propReply.isValid()) {
                                    const QVariantMap props = propReply.value();
                                    SessionCandidate& c = batch->candidates[i];
                                    c.type = props.value(QStringLiteral("Type")).toString();
                                    c.state = props.value(QStringLiteral("State")).toString();
                                    c.sessionClass = props.value(QStringLiteral("Class")).toString();
                                    c.propsLoaded = true;
                                }
                                if (--batch->remaining > 0) {
                                    return;
                                }
                                auto* mon = self.data();
                                if (!mon || !mon->m_started) {
                                    return;
                                }

                                const QString envSessionId = qEnvironmentVariable("XDG_SESSION_ID").trimmed();
                                const QString envSeat = qEnvironmentVariable("XDG_SEAT").trimmed();

                                qsizetype bestIdx = -1;
                                int bestScore = -1;
                                for (qsizetype k = 0; k < batch->candidates.size(); ++k) {
                                    const int score = scoreCandidate(batch->candidates[k], envSessionId, envSeat);
                                    if (score > bestScore) {
                                        bestScore = score;
                                        bestIdx = k;
                                    }
                                }

                                if (bestIdx >= 0 && isValidSessionObjectPath(batch->candidates[bestIdx].path)) {
                                    mon->attachSession(batch->candidates[bestIdx].path);
                                } else {
                                    mon->resolveViaPid();
                                }
                            });
                }
            });
}

void SessionLockMonitor::resolveViaPid() {
    QDBusConnection bus = QDBusConnection::systemBus();
    if (!m_started || !bus.isConnected()) {
        return;
    }

    QDBusMessage call = QDBusMessage::createMethodCall(
        QLatin1StringView(kLogin1Service),
        QLatin1StringView(kLogin1ManagerPath),
        QLatin1StringView(kLogin1ManagerIface),
        QStringLiteral("GetSessionByPID"));
    call << static_cast<quint32>(::getpid());

    auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(call, kDbusTimeoutMs), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this](QDBusPendingCallWatcher* w) {
                const QDBusPendingReply<QDBusObjectPath> reply = *w;
                w->deleteLater();
                if (!m_started) {
                    return;
                }
                const QString path = reply.isValid() ? reply.value().path() : QString();
                if (isValidSessionObjectPath(path)) {
                    attachSession(path);
                }
            });
}

void SessionLockMonitor::attachSession(const QString& sessionPath) {
    if (!m_started || !isValidSessionObjectPath(sessionPath) || sessionPath == m_sessionPath) {
        return;
    }

    detachSession();

    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.isConnected()) {
        return;
    }

    m_sessionPath = sessionPath;
    bus.connect(QLatin1StringView(kLogin1Service),
                m_sessionPath,
                QLatin1StringView(kLogin1SessionIface),
                QStringLiteral("Lock"),
                this,
                SLOT(onLogin1Locked()));
    bus.connect(QLatin1StringView(kLogin1Service),
                m_sessionPath,
                QLatin1StringView(kLogin1SessionIface),
                QStringLiteral("Unlock"),
                this,
                SLOT(onLogin1Unlocked()));
    bus.connect(QLatin1StringView(kLogin1Service),
                m_sessionPath,
                QLatin1StringView(kDbusPropsIface),
                QStringLiteral("PropertiesChanged"),
                this,
                SLOT(onLogin1PropertiesChanged(QString, QVariantMap, QStringList)));

    QDBusMessage getLocked = QDBusMessage::createMethodCall(
        QLatin1StringView(kLogin1Service),
        m_sessionPath,
        QLatin1StringView(kDbusPropsIface),
        QStringLiteral("Get"));
    getLocked << QLatin1StringView(kLogin1SessionIface) << QStringLiteral("LockedHint");

    auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(getLocked, kDbusTimeoutMs), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this](QDBusPendingCallWatcher* w) {
                const QDBusPendingReply<QDBusVariant> reply = *w;
                w->deleteLater();
                if (!m_started || !reply.isValid()) {
                    return;
                }
                setLogindLocked(reply.value().variant().toBool());
            });
}

void SessionLockMonitor::detachSession() {
    if (m_sessionPath.isEmpty()) {
        return;
    }
    const QString path = m_sessionPath;
    m_sessionPath.clear();

    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.isConnected()) {
        return;
    }
    bus.disconnect(QLatin1StringView(kLogin1Service),
                   path,
                   QLatin1StringView(kLogin1SessionIface),
                   QStringLiteral("Lock"),
                   this,
                   SLOT(onLogin1Locked()));
    bus.disconnect(QLatin1StringView(kLogin1Service),
                   path,
                   QLatin1StringView(kLogin1SessionIface),
                   QStringLiteral("Unlock"),
                   this,
                   SLOT(onLogin1Unlocked()));
    bus.disconnect(QLatin1StringView(kLogin1Service),
                   path,
                   QLatin1StringView(kDbusPropsIface),
                   QStringLiteral("PropertiesChanged"),
                   this,
                   SLOT(onLogin1PropertiesChanged(QString, QVariantMap, QStringList)));
}

void SessionLockMonitor::onPrepareForSleep(bool sleeping) {
    if (m_sleeping == sleeping) {
        return;
    }
    m_sleeping = sleeping;
    emit sleepingChanged(m_sleeping);
}

void SessionLockMonitor::onLogin1Locked() {
    setLogindLocked(true);
}

void SessionLockMonitor::onLogin1Unlocked() {
    setLogindLocked(false);
}

void SessionLockMonitor::onLogin1PropertiesChanged(const QString& interfaceName,
                                                   const QVariantMap& changedProperties,
                                                   const QStringList& invalidatedProperties) {
    Q_UNUSED(invalidatedProperties);
    if (interfaceName != QLatin1StringView(kLogin1SessionIface)) {
        return;
    }
    const auto it = changedProperties.constFind(QStringLiteral("LockedHint"));
    if (it == changedProperties.constEnd()) {
        return;
    }
    setLogindLocked(it.value().toBool());
}

void SessionLockMonitor::setCompositorLocked(bool locked) {
    const bool prev = isLocked();
    m_compositorLocked = locked;
    if (locked) {
        m_lerpLockActive = true;
    } else {
        // Hyprlerp's sessionlock>>0 is authoritative for ext-session-lock-v1 unlock,
        // clearing any unpaired logind Lock immediately without waiting for poll.
        m_lerpLockActive = false;
        m_logindLocked = false;
        if (m_lerpLockPollTimer.isActive()) {
            m_lerpLockPollTimer.stop();
        }
    }
    const bool now = isLocked();
    if (now != prev) {
        emit lockedChanged(now);
    }
}

void SessionLockMonitor::setLogindLocked(bool locked) {
    const bool prev = isLocked();
    m_logindLocked = locked;
    m_lerpLockActive = probeLerpLockActive();
    // Poll while either lerp-lock or logind lock is active so lerp-lock launch + exit
    // reliably clears m_logindLocked when logind Lock wasn't paired with Unlock.
    if (m_lerpLockActive || m_logindLocked) {
        if (!m_lerpLockPollTimer.isActive()) {
            m_lerpLockPollTimer.start();
        }
    } else if (m_lerpLockPollTimer.isActive()) {
        m_lerpLockPollTimer.stop();
    }
    const bool now = isLocked();
    if (now != prev) {
        emit lockedChanged(now);
    }
}

void SessionLockMonitor::updateLockState(bool emitSignal) {
    const bool prev = isLocked();
    const bool wasLerpLockActive = m_lerpLockActive;
    m_lerpLockActive = probeLerpLockActive();
    if (m_lerpLockActive) {
        if (!m_lerpLockPollTimer.isActive()) {
            m_lerpLockPollTimer.start();
        }
    } else {
        // When lerp-lock exits after unlocking, clear stale logind Lock state
        // (loginctl lock-session sets Lock without always emitting Unlock on PAM unlock).
        if (wasLerpLockActive) {
            m_logindLocked = false;
        }
        if (!m_logindLocked && m_lerpLockPollTimer.isActive()) {
            m_lerpLockPollTimer.stop();
        }
    }
    const bool now = isLocked();
    if (emitSignal && now != prev) {
        emit lockedChanged(now);
    }
}

} // namespace lerp::shell

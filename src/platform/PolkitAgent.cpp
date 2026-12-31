#include "platform/PolkitAgent.hpp"
#include "platform/ShellSystemUtils.hpp"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QPointer>
#include <QQueue>

#include <cstring>
#include <pwd.h>
#include <unistd.h>

#ifdef LERP_HAVE_POLKIT_AGENT
#define POLKIT_AGENT_I_KNOW_API_IS_SUBJECT_TO_CHANGE
#pragma push_macro("signals")
#undef signals
#include <polkit/polkit.h>
#include <polkitagent/polkitagent.h>
#pragma pop_macro("signals")
#endif

Q_LOGGING_CATEGORY(lcPolkitAgent, "lerp.shell.polkit", QtInfoMsg)

namespace lerp::shell {

namespace {

constexpr int kMaxAuthAttempts = 3;

QString resolveActiveSessionId() {
    const QString envId = qEnvironmentVariable("XDG_SESSION_ID").trimmed();
    if (!envId.isEmpty()) return envId;

    // Under systemd --user (user@UID.service), XDG_SESSION_ID is often unset.
    // Query logind's User.Display property to locate the active graphical session.
    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.isConnected()) return {};

    QDBusMessage getUser = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.login1"),
        QStringLiteral("/org/freedesktop/login1"),
        QStringLiteral("org.freedesktop.login1.Manager"),
        QStringLiteral("GetUser"));
    getUser << static_cast<quint32>(::getuid());
    const QDBusMessage userReply = bus.call(getUser, QDBus::Block, 1500);
    if (userReply.type() != QDBusMessage::ReplyMessage || userReply.arguments().isEmpty()) {
        return {};
    }
    const QString userPath = userReply.arguments().at(0).value<QDBusObjectPath>().path();
    if (userPath.isEmpty()) return {};

    QDBusMessage getDisp = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.login1"),
        userPath,
        QStringLiteral("org.freedesktop.DBus.Properties"),
        QStringLiteral("Get"));
    getDisp << QStringLiteral("org.freedesktop.login1.User") << QStringLiteral("Display");
    const QDBusMessage dispReply = bus.call(getDisp, QDBus::Block, 1500);
    if (dispReply.type() != QDBusMessage::ReplyMessage || dispReply.arguments().isEmpty()) {
        return {};
    }

    const QVariant inner = dispReply.arguments().at(0).value<QDBusVariant>().variant();
    if (inner.canConvert<QDBusArgument>()) {
        const QDBusArgument arg = inner.value<QDBusArgument>();
        QString sessionId;
        QDBusObjectPath sessionPath;
        arg.beginStructure();
        arg >> sessionId >> sessionPath;
        arg.endStructure();
        return sessionId.trimmed();
    }
    return {};
}

#ifdef LERP_HAVE_POLKIT_AGENT

QString usernameForUid(uid_t uid) {
    struct passwd pwd{};
    struct passwd* res = nullptr;
    char buf[4096];
    if (::getpwuid_r(uid, &pwd, buf, sizeof(buf), &res) == 0 && res && res->pw_name) {
        return QString::fromLocal8Bit(res->pw_name);
    }
    return QString::number(static_cast<qulonglong>(uid));
}

struct LerpPolkitListener;
struct LerpPolkitListenerClass {
    PolkitAgentListenerClass parent_class;
};

struct AuthRequest {
    LerpPolkitListener* listener = nullptr;
    QString actionId;
    QString message;
    QString cookie;
    PolkitIdentity* selectedIdentity = nullptr;
    QString identityLabel;
    GCancellable* cancellable = nullptr;
    gulong cancelledId = 0;
    GTask* task = nullptr;
    PolkitAgentSession* session = nullptr;
    int attempts = 0;
    bool awaitingResponse = false;
    bool cancelled = false;
    QString lastError;
};

struct LerpPolkitListener {
    PolkitAgentListener parent_instance;
    void* owner = nullptr;
};

G_DEFINE_TYPE(LerpPolkitListener, lerp_polkit_listener, POLKIT_AGENT_TYPE_LISTENER)

void freeAuthRequest(AuthRequest* req);

#endif // LERP_HAVE_POLKIT_AGENT

} // namespace

struct PolkitAgentImpl {
    PolkitAgent* q = nullptr;
#ifdef LERP_HAVE_POLKIT_AGENT
    LerpPolkitListener* listener = nullptr;
    gpointer regHandle = nullptr;
    QQueue<AuthRequest*> pending;
    AuthRequest* current = nullptr;

    void startNext();
    void startSession(AuthRequest* req);
    void clearSession(AuthRequest* req);
    void completeRequest(AuthRequest* req, bool dismissed);

    static void onInitiateAuth(PolkitAgentListener* base,
                               const gchar* actionId,
                               const gchar* message,
                               const gchar* iconName,
                               PolkitDetails* details,
                               const gchar* cookie,
                               GList* identities,
                               GCancellable* cancellable,
                               GAsyncReadyCallback callback,
                               gpointer userData);
    static void onSessionRequest(PolkitAgentSession* session,
                                 const gchar* request,
                                 gboolean echoOn,
                                 gpointer userData);
    static void onSessionShowError(PolkitAgentSession* session,
                                   const gchar* text,
                                   gpointer userData);
    static void onSessionCompleted(PolkitAgentSession* session,
                                   gboolean gainedAuthorization,
                                   gpointer userData);
    static void onCancellableCancelled(GCancellable* cancellable, gpointer userData);
#endif
};

#ifdef LERP_HAVE_POLKIT_AGENT

namespace {

PolkitIdentity* pickPreferredIdentity(GList* identities, QString* labelOut) {
    const uid_t selfUid = ::getuid();
    PolkitIdentity* fallback = nullptr;
    QString fallbackName;

    for (GList* l = identities; l != nullptr; l = l->next) {
        if (!POLKIT_IS_UNIX_USER(l->data)) continue;
        auto* unixUser = POLKIT_UNIX_USER(l->data);
        const uid_t uid = static_cast<uid_t>(polkit_unix_user_get_uid(unixUser));
        const QString name = usernameForUid(uid);
        if (uid == selfUid) {
            if (labelOut) *labelOut = name;
            return POLKIT_IDENTITY(g_object_ref(l->data));
        }
        if (!fallback) {
            fallback = POLKIT_IDENTITY(l->data);
            fallbackName = name;
        }
    }

    if (fallback) {
        if (labelOut) *labelOut = fallbackName;
        return POLKIT_IDENTITY(g_object_ref(fallback));
    }
    return nullptr;
}

void freeAuthRequest(AuthRequest* req) {
    if (!req) return;
    if (req->cancellable && req->cancelledId != 0) {
        g_cancellable_disconnect(req->cancellable, req->cancelledId);
        req->cancelledId = 0;
    }
    g_clear_object(&req->session);
    g_clear_object(&req->selectedIdentity);
    g_clear_object(&req->cancellable);
    g_clear_object(&req->task);
    delete req;
}

gboolean listenerInitiateAuthFinish(PolkitAgentListener* /*base*/,
                                    GAsyncResult* res,
                                    GError** error) {
    return g_task_propagate_boolean(G_TASK(res), error);
}

void lerp_polkit_listener_init(LerpPolkitListener* /*self*/) {}

} // namespace

void PolkitAgentImpl::onInitiateAuth(PolkitAgentListener* base,
                                     const gchar* actionId,
                                     const gchar* message,
                                     const gchar* /*iconName*/,
                                     PolkitDetails* /*details*/,
                                     const gchar* cookie,
                                     GList* identities,
                                     GCancellable* cancellable,
                                     GAsyncReadyCallback callback,
                                     gpointer userData) {
    auto* listener = reinterpret_cast<LerpPolkitListener*>(base);
    auto* task = g_task_new(base, nullptr, callback, userData);
    g_task_set_source_tag(task, reinterpret_cast<gpointer>(onInitiateAuth));

    auto* owner = listener ? static_cast<PolkitAgentImpl*>(listener->owner) : nullptr;
    if (!owner) {
        g_task_return_new_error(task, POLKIT_ERROR, POLKIT_ERROR_FAILED, "Polkit agent unavailable");
        g_object_unref(task);
        return;
    }

    QString identityLabel;
    PolkitIdentity* chosen = pickPreferredIdentity(identities, &identityLabel);
    if (!chosen) {
        g_task_return_new_error(task, POLKIT_ERROR, POLKIT_ERROR_FAILED, "No supported authentication identity");
        g_object_unref(task);
        return;
    }

    auto* req = new AuthRequest();
    req->listener = listener;
    req->actionId = QString::fromUtf8(actionId ? actionId : "");
    req->message = QString::fromUtf8(message ? message : "");
    req->cookie = QString::fromUtf8(cookie ? cookie : "");
    req->selectedIdentity = chosen;
    req->identityLabel = identityLabel;
    req->task = task;
    if (cancellable) {
        req->cancellable = G_CANCELLABLE(g_object_ref(cancellable));
        req->cancelledId = g_cancellable_connect(
            req->cancellable, G_CALLBACK(onCancellableCancelled), req, nullptr);
    }

    owner->pending.enqueue(req);
    owner->startNext();
}

namespace {

void lerp_polkit_listener_class_init(LerpPolkitListenerClass* klass) {
    auto* listenerClass = POLKIT_AGENT_LISTENER_CLASS(klass);
    listenerClass->initiate_authentication = PolkitAgentImpl::onInitiateAuth;
    listenerClass->initiate_authentication_finish = listenerInitiateAuthFinish;
}

} // namespace

void PolkitAgentImpl::clearSession(AuthRequest* req) {
    if (!req || !req->session) return;
    g_signal_handlers_disconnect_by_data(req->session, req);
    g_clear_object(&req->session);
    req->awaitingResponse = false;
}

void PolkitAgentImpl::startSession(AuthRequest* req) {
    clearSession(req);
    req->lastError.clear();
    const QByteArray cookieUtf8 = req->cookie.toUtf8();
    req->session = polkit_agent_session_new(req->selectedIdentity, cookieUtf8.constData());
    g_signal_connect(req->session, "request", G_CALLBACK(onSessionRequest), req);
    g_signal_connect(req->session, "show-error", G_CALLBACK(onSessionShowError), req);
    g_signal_connect(req->session, "completed", G_CALLBACK(onSessionCompleted), req);
    polkit_agent_session_initiate(req->session);
}

void PolkitAgentImpl::startNext() {
    if (current || pending.isEmpty()) return;
    current = pending.dequeue();
    startSession(current);
}

void PolkitAgentImpl::completeRequest(AuthRequest* req, bool dismissed) {
    if (!req) return;
    const bool isCurrent = (req == current);
    clearSession(req);

    if (!isCurrent) {
        pending.removeAll(req);
    }

    if (dismissed) {
        g_task_return_new_error(req->task, POLKIT_ERROR, POLKIT_ERROR_CANCELLED,
                                "Authentication dialog was dismissed by the user");
    } else {
        g_task_return_boolean(req->task, TRUE);
    }

    freeAuthRequest(req);

    if (isCurrent) {
        current = nullptr;
        emit q->promptFinished();
        startNext();
    }
}

void PolkitAgentImpl::onSessionRequest(PolkitAgentSession* /*session*/,
                                       const gchar* request,
                                       gboolean echoOn,
                                       gpointer userData) {
    auto* req = static_cast<AuthRequest*>(userData);
    if (!req || !req->listener || !req->listener->owner) return;
    auto* impl = static_cast<PolkitAgentImpl*>(req->listener->owner);
    if (req != impl->current) return;

    req->awaitingResponse = true;
    const QString promptText = QString::fromUtf8(request ? request : "Password:").trimmed();
    const QString msg = !req->message.isEmpty()
        ? req->message
        : QStringLiteral("Authentication is required to perform this action.");
    emit impl->q->promptRequested(QStringLiteral("Authentication Required"),
                                  msg, req->identityLabel, promptText, echoOn != FALSE);
    if (!req->lastError.isEmpty()) {
        emit impl->q->promptError(req->lastError);
    }
}

void PolkitAgentImpl::onSessionShowError(PolkitAgentSession* /*session*/,
                                         const gchar* text,
                                         gpointer userData) {
    auto* req = static_cast<AuthRequest*>(userData);
    if (!req || !req->listener || !req->listener->owner) return;
    auto* impl = static_cast<PolkitAgentImpl*>(req->listener->owner);
    if (req != impl->current) return;

    const QString err = QString::fromUtf8(text ? text : "").trimmed();
    if (!err.isEmpty()) {
        req->lastError = err;
        emit impl->q->promptError(err);
    }
}

void PolkitAgentImpl::onSessionCompleted(PolkitAgentSession* /*session*/,
                                         gboolean gainedAuthorization,
                                         gpointer userData) {
    auto* req = static_cast<AuthRequest*>(userData);
    if (!req || !req->listener || !req->listener->owner) return;
    auto* impl = static_cast<PolkitAgentImpl*>(req->listener->owner);
    if (req != impl->current) return;

    if (gainedAuthorization || req->cancelled) {
        impl->completeRequest(req, req->cancelled);
        return;
    }

    ++req->attempts;
    if (req->attempts >= kMaxAuthAttempts) {
        impl->completeRequest(req, true);
        return;
    }

    const QString errMsg = !req->lastError.isEmpty()
        ? req->lastError
        : QStringLiteral("Authentication failed. Please try again.");
    emit impl->q->promptError(errMsg);
    impl->startSession(req);
}

void PolkitAgentImpl::onCancellableCancelled(GCancellable* /*cancellable*/, gpointer userData) {
    auto* req = static_cast<AuthRequest*>(userData);
    if (!req || !req->listener || !req->listener->owner) return;
    auto* impl = static_cast<PolkitAgentImpl*>(req->listener->owner);
    QPointer<PolkitAgent> guard(impl->q);
    // Defer to Qt main loop to avoid GCancellable lock re-entrancy.
    QMetaObject::invokeMethod(impl->q, [guard, impl, req]() {
        if (!guard) return;
        req->cancelled = true;
        if (req == impl->current && req->session) {
            polkit_agent_session_cancel(req->session);
        } else {
            impl->completeRequest(req, true);
        }
    }, Qt::QueuedConnection);
}

#endif // LERP_HAVE_POLKIT_AGENT

PolkitAgent::PolkitAgent(QObject* parent)
    : QObject(parent)
    , m_impl(std::make_unique<PolkitAgentImpl>()) {
    m_impl->q = this;
}

PolkitAgent::~PolkitAgent() {
    stop();
}

bool PolkitAgent::start() {
#ifndef LERP_HAVE_POLKIT_AGENT
    qCInfo(lcPolkitAgent) << "Built without libpolkit-agent-1; Polkit authentication agent disabled";
    return false;
#else
    if (m_impl->regHandle) return true;

    GError* err = nullptr;
    PolkitSubject* subject = nullptr;

    const QString sessionId = resolveActiveSessionId();
    if (!sessionId.isEmpty()) {
        const QByteArray idUtf8 = sessionId.toUtf8();
        subject = polkit_unix_session_new(idUtf8.constData());
    }
    if (!subject) {
        subject = polkit_unix_session_new_for_process_sync(::getpid(), nullptr, &err);
        if (!subject) {
            qCWarning(lcPolkitAgent) << "Failed to resolve Polkit session:"
                                     << (err ? err->message : "unknown error");
            g_clear_error(&err);
            return false;
        }
    }

    m_impl->listener = static_cast<LerpPolkitListener*>(
        g_object_new(lerp_polkit_listener_get_type(), nullptr));
    m_impl->listener->owner = m_impl.get();

    m_impl->regHandle = polkit_agent_listener_register(
        POLKIT_AGENT_LISTENER(m_impl->listener),
        POLKIT_AGENT_REGISTER_FLAGS_NONE,
        subject,
        "/org/lerp/Shell/PolkitAgent",
        nullptr,
        &err);
    g_object_unref(subject);

    if (!m_impl->regHandle) {
        qCWarning(lcPolkitAgent) << "Failed to register Polkit agent:"
                                 << (err ? err->message : "unknown error");
        g_clear_error(&err);
        m_impl->listener->owner = nullptr;
        g_clear_object(&m_impl->listener);
        return false;
    }

    qCInfo(lcPolkitAgent) << "Registered native Polkit authentication agent"
                          << (sessionId.isEmpty() ? QStringLiteral("(pid session)") : sessionId);
    return true;
#endif
}

void PolkitAgent::stop() {
#ifdef LERP_HAVE_POLKIT_AGENT
    while (!m_impl->pending.isEmpty()) {
        m_impl->completeRequest(m_impl->pending.dequeue(), true);
    }
    if (m_impl->current) {
        AuthRequest* cur = m_impl->current;
        cur->cancelled = true;
        if (cur->session) polkit_agent_session_cancel(cur->session);
        m_impl->completeRequest(cur, true);
    }
    if (m_impl->regHandle) {
        polkit_agent_listener_unregister(m_impl->regHandle);
        m_impl->regHandle = nullptr;
    }
    if (m_impl->listener) {
        m_impl->listener->owner = nullptr;
        g_clear_object(&m_impl->listener);
    }
#endif
}

void PolkitAgent::submitResponse(QString response) {
#ifdef LERP_HAVE_POLKIT_AGENT
    if (!m_impl->current || !m_impl->current->session || !m_impl->current->awaitingResponse) {
        sys::scrubSecret(response);
        return;
    }
    m_impl->current->awaitingResponse = false;
    QByteArray utf8 = response.toUtf8();
    sys::scrubSecret(response);
    polkit_agent_session_response(m_impl->current->session, utf8.constData());
    if (!utf8.isEmpty()) ::explicit_bzero(utf8.data(), static_cast<std::size_t>(utf8.size()));
#else
    sys::scrubSecret(response);
#endif
}

void PolkitAgent::cancelActive() {
#ifdef LERP_HAVE_POLKIT_AGENT
    if (!m_impl->current) return;
    AuthRequest* cur = m_impl->current;
    cur->cancelled = true;
    if (cur->session) {
        polkit_agent_session_cancel(cur->session);
    } else {
        m_impl->completeRequest(cur, true);
    }
#endif
}

bool PolkitAgent::hasActiveRequest() const noexcept {
#ifdef LERP_HAVE_POLKIT_AGENT
    return m_impl->current != nullptr;
#else
    return false;
#endif
}

} // namespace lerp::shell

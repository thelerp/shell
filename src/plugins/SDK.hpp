#pragma once

#include "PluginApi.hpp"

#include <lerp/kit/Reactive.hpp>

#include <QByteArray>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <Qt>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lerp::shell::plugin {

enum class Overlap : std::uint8_t {
    CancelPrevious = 0,
    DropIfRunning,
};

[[nodiscard]] inline bool hasBinary(const QString& name) {
    return !name.trimmed().isEmpty() && !QStandardPaths::findExecutable(name.trimmed()).isEmpty();
}

namespace detail {

[[nodiscard]] inline int backoffDelayMs(int baseMs, int maxMs, int streak) noexcept {
    if (maxMs <= baseMs || streak <= 0) return baseMs;
    const int shift = std::min(streak, 10);
    const qint64 scaled = static_cast<qint64>(baseMs) << shift;
    return static_cast<int>(std::min<qint64>(scaled, maxMs));
}

template <typename T, bool IsSetting>
class StoreHandle final {
    struct Storage {
        IPluginContext* ctx = nullptr;
        QString key;
        T fallback{};
        lerp::kit::State<T> state;

        Storage(IPluginContext* c, QString k, T fb)
            : ctx(c)
            , key(std::move(k))
            , fallback(fb)
            , state(readInitial(c, key, fb)) {}

        static T readInitial(IPluginContext* c, const QString& k, const T& fb) {
            if (!c) return fb;
            if constexpr (IsSetting) return c->template setting<T>(k, fb);
            else return c->template state<T>(k, fb);
        }
    };

public:
    using ValueType = T;

    StoreHandle()
        : m_impl(std::make_shared<Storage>(nullptr, QString{}, T{})) {}

    StoreHandle(IPluginContext* ctx, QString key, T fallback = T{})
        : m_impl(std::make_shared<Storage>(ctx, std::move(key), std::move(fallback))) {}

    [[nodiscard]] const T& get() const { return m_impl->state.get(); }
    [[nodiscard]] const T& peek() const noexcept { return m_impl->state.peek(); }
    [[nodiscard]] operator const T&() const { return get(); }
    [[nodiscard]] const T* operator->() const { return &get(); }

    void set(T next) const {
        if (lerp::kit::detail::equalsValue(m_impl->state.peek(), next)) return;
        if (m_impl->ctx && !m_impl->key.isEmpty()) {
            if constexpr (IsSetting) {
                if (!m_impl->ctx->setSetting(m_impl->key, QVariant::fromValue(next))) return;
            } else {
                m_impl->ctx->setState(m_impl->key, QVariant::fromValue(next));
            }
        }
        m_impl->state.set(std::move(next));
    }

    StoreHandle& operator=(T next) {
        set(std::move(next));
        return *this;
    }

    template <typename Fn>
    void observe(QObject* owner, Fn&& fn, bool fireImmediately = true) const {
        m_impl->state.observe(owner, std::forward<Fn>(fn), fireImmediately);
    }

    template <typename Fn>
        requires lerp::kit::detail::MapperFn<Fn, T>
    [[nodiscard]] auto map(Fn&& fn) const {
        return m_impl->state.map(std::forward<Fn>(fn));
    }

    [[nodiscard]] lerp::kit::Binding<T> binding() const {
        StoreHandle copy = *this;
        return lerp::kit::Binding<T>::make(
            [copy]() -> T { return copy.get(); },
            [copy](T next) { copy.set(std::move(next)); },
            [copy](QObject* owner, std::function<void(const T&)> fn, bool fireImmediately) {
                copy.observe(owner, std::move(fn), fireImmediately);
            });
    }

    [[nodiscard]] const QString& key() const noexcept { return m_impl->key; }

    void syncFromHost() const requires IsSetting {
        if (!m_impl->ctx || m_impl->key.isEmpty()) return;
        m_impl->state.set(m_impl->ctx->template setting<T>(m_impl->key, m_impl->fallback));
    }

private:
    std::shared_ptr<Storage> m_impl;
};

} // namespace detail

// Reactive two-way handles backed by per-plugin config.json and state.json (WritableSignalOf<T>).
template <typename T>
using Setting = detail::StoreHandle<T, true>;

template <typename T>
using Persisted = detail::StoreHandle<T, false>;

// Reactive async data resource (satisfies lerp::kit::SignalOf<T>).
template <typename T>
class Resource final {
    struct Control {
        std::function<void()> refreshFn;
        std::function<void()> resetBackoffFn;
    };

public:
    using ValueType = T;

    lerp::kit::State<bool> loading{false};
    lerp::kit::State<bool> ready{false};
    lerp::kit::State<QString> error{};
    lerp::kit::State<qint64> updatedAtMs{0};

    explicit Resource(T initial = T{})
        : m_value(std::move(initial))
        , m_control(std::make_shared<Control>()) {}

    [[nodiscard]] const T& get() const { return m_value.get(); }
    [[nodiscard]] const T& peek() const noexcept { return m_value.peek(); }
    [[nodiscard]] operator const T&() const { return get(); }
    [[nodiscard]] const T* operator->() const { return &get(); }

    template <typename Fn>
    void observe(QObject* owner, Fn&& fn, bool fireImmediately = true) const {
        m_value.observe(owner, std::forward<Fn>(fn), fireImmediately);
    }

    template <typename Fn>
        requires lerp::kit::detail::MapperFn<Fn, T>
    [[nodiscard]] auto map(Fn&& fn) const {
        return m_value.map(std::forward<Fn>(fn));
    }

    void refresh() const {
        if (m_control && m_control->refreshFn) m_control->refreshFn();
    }

    void resetBackoff() const {
        if (m_control && m_control->resetBackoffFn) m_control->resetBackoffFn();
    }

    void setValue(T next) const {
        lerp::kit::BatchScope batch;
        m_value.set(std::move(next));
        ready.set(true);
        error.set(QString{});
        updatedAtMs.set(QDateTime::currentMSecsSinceEpoch());
    }

    void setFailure(QString err) const {
        lerp::kit::BatchScope batch;
        loading.set(false);
        error.set(std::move(err));
    }

    void setControl(std::function<void()> onRefresh, std::function<void()> onResetBackoff = {}) const {
        if (!m_control) return;
        m_control->refreshFn = std::move(onRefresh);
        m_control->resetBackoffFn = std::move(onResetBackoff);
    }

private:
    lerp::kit::State<T> m_value;
    std::shared_ptr<Control> m_control;
};

static_assert(lerp::kit::WritableSignalOf<Setting<int>, int>);
static_assert(lerp::kit::WritableSignalOf<Persisted<QString>, QString>);
static_assert(lerp::kit::SignalOf<Resource<int>, int>);

// Scoped one-shot timer debouncer built on IPluginContext::scheduleOnce / cancelTask.
class Debouncer final {
    struct State {
        IPluginContext* ctx = nullptr;
        QPointer<QObject> scope;
        TaskId taskId = 0u;
    };

public:
    Debouncer() = default;

    Debouncer(IPluginContext* ctx, QObject* scope)
        : m_state(std::make_shared<State>(State{ctx, scope, 0u})) {
        if (scope) {
            std::weak_ptr<State> weak = m_state;
            QObject::connect(scope, &QObject::destroyed, scope, [weak]() {
                if (auto st = weak.lock()) {
                    if (st->ctx && st->taskId != 0u) st->ctx->cancelTask(st->taskId);
                    st->taskId = 0u;
                    st->ctx = nullptr;
                }
            });
        }
    }

    void trigger(int delayMs, std::function<void()> fn) const {
        if (!m_state || !m_state->ctx || m_state->scope.isNull() || !fn) return;
        if (m_state->taskId != 0u) {
            m_state->ctx->cancelTask(m_state->taskId);
            m_state->taskId = 0u;
        }
        std::weak_ptr<State> weak = m_state;
        m_state->taskId = m_state->ctx->scheduleOnce(delayMs, [weak, cb = std::move(fn)]() {
            if (auto st = weak.lock()) {
                st->taskId = 0u;
                if (!st->scope.isNull()) cb();
            }
        });
    }

    void cancel() const {
        if (!m_state || !m_state->ctx || m_state->taskId == 0u) return;
        m_state->ctx->cancelTask(m_state->taskId);
        m_state->taskId = 0u;
    }

private:
    std::shared_ptr<State> m_state;
};

// Returns a State<T> that trails `signal` by `delayMs` milliseconds, auto-scoped to `scope`.
template <typename S>
    requires lerp::kit::detail::AnySignal<S>
[[nodiscard]] inline auto debounced(IPluginContext* ctx, QObject* scope, const S& signal, int delayMs) {
    using T = lerp::kit::detail::SignalValueT<S>;
    lerp::kit::State<T> out(signal.peek());
    if (!ctx || !scope) return out;
    Debouncer db(ctx, scope);
    signal.observe(
        scope,
        [db, out, delayMs](const T& next) {
            db.trigger(delayMs, [out, next]() { out.set(next); });
        },
        false);
    return out;
}

// One-shot command action runner with reactive running/error/lastExitCode state and overlap guard.
class CommandTask final {
    struct Impl {
        IPluginContext* ctx = nullptr;
        QPointer<QObject> scope;
        TaskId activeId = 0u;
        std::uint64_t seq = 0u;
    };

public:
    lerp::kit::State<bool> running{false};
    lerp::kit::State<QString> error{};
    lerp::kit::State<int> lastExitCode{0};

    CommandTask()
        : m_impl(std::make_shared<Impl>()) {}

    CommandTask(IPluginContext* ctx, QObject* scope)
        : m_impl(std::make_shared<Impl>(Impl{ctx, scope, 0u, 0u})) {
        if (scope) {
            std::weak_ptr<Impl> weak = m_impl;
            QObject::connect(scope, &QObject::destroyed, scope, [weak]() {
                if (auto impl = weak.lock()) {
                    if (impl->ctx && impl->activeId != 0u) impl->ctx->cancelTask(impl->activeId);
                    impl->activeId = 0u;
                    impl->ctx = nullptr;
                }
            });
        }
    }

    bool run(CommandRequest req,
             std::function<void(const CommandResult&)> onDone = {},
             Overlap overlap = Overlap::DropIfRunning) const {
        if (!m_impl || !m_impl->ctx || m_impl->scope.isNull()) return false;
        if (m_impl->activeId != 0u) {
            if (overlap == Overlap::DropIfRunning) return false;
            m_impl->ctx->cancelTask(m_impl->activeId);
            m_impl->activeId = 0u;
        }
        const std::uint64_t mySeq = ++m_impl->seq;
        {
            lerp::kit::BatchScope batch;
            running.set(true);
            error.set(QString{});
        }
        std::weak_ptr<Impl> weak = m_impl;
        auto runState = running;
        auto errState = error;
        auto codeState = lastExitCode;
        const TaskId id = m_impl->ctx->runCommand(
            std::move(req),
            [weak, mySeq, runState, errState, codeState, cb = std::move(onDone)](const CommandResult& res) {
                auto impl = weak.lock();
                if (!impl || impl->scope.isNull() || impl->seq != mySeq) return;
                impl->activeId = 0u;
                {
                    lerp::kit::BatchScope batch;
                    runState.set(false);
                    codeState.set(res.exitCode);
                    if (!res.ok()) {
                        const QString errText = !res.stderrBytes.isEmpty()
                            ? res.stderrText().trimmed()
                            : (!res.error.isEmpty() ? res.error : QStringLiteral("exit code %1").arg(res.exitCode));
                        errState.set(errText);
                    } else {
                        errState.set(QString{});
                    }
                }
                if (cb) cb(res);
            });
        if (id == 0u) {
            lerp::kit::BatchScope batch;
            running.set(false);
            error.set(QStringLiteral("failed to start command"));
            return false;
        }
        m_impl->activeId = id;
        return true;
    }

    bool run(QString program,
             QStringList args = {},
             std::function<void(const CommandResult&)> onDone = {},
             int timeoutMs = 30000,
             Overlap overlap = Overlap::DropIfRunning) const {
        CommandRequest req;
        req.program = std::move(program);
        req.args = std::move(args);
        req.timeoutMs = timeoutMs;
        return run(std::move(req), std::move(onDone), overlap);
    }

    void cancel() const {
        if (!m_impl || !m_impl->ctx || m_impl->activeId == 0u) return;
        ++m_impl->seq;
        m_impl->ctx->cancelTask(m_impl->activeId);
        m_impl->activeId = 0u;
        running.set(false);
    }

private:
    std::shared_ptr<Impl> m_impl;
};

namespace detail {

template <typename T>
class CommandPollBuilder final {
public:
    CommandPollBuilder(IPluginContext* ctx, QObject* scope, QString program, QStringList args)
        : m_ctx(ctx), m_scope(scope), m_program(std::move(program)) {
        m_argsFn = [a = std::move(args)]() { return a; };
    }

    CommandPollBuilder& args(QStringList a) {
        m_argsFn = [v = std::move(a)]() { return v; };
        return *this;
    }
    template <typename S>
        requires lerp::kit::SignalOf<S, QStringList>
    CommandPollBuilder& args(S sig) {
        m_argsFn = [sig]() { return sig.get(); };
        return *this;
    }

    CommandPollBuilder& interval(int ms) {
        m_intervalFn = [ms]() { return ms; };
        return *this;
    }
    template <typename S>
        requires lerp::kit::SignalOf<S, int>
    CommandPollBuilder& interval(S sig) {
        m_intervalFn = [sig]() { return sig.get(); };
        return *this;
    }

    CommandPollBuilder& activeWhen(bool v) {
        m_activeFn = [v]() { return v; };
        return *this;
    }
    template <typename S>
        requires lerp::kit::SignalOf<S, bool>
    CommandPollBuilder& activeWhen(S sig) {
        m_activeFn = [sig]() { return sig.get(); };
        return *this;
    }

    CommandPollBuilder& overlap(Overlap mode) { m_overlap = mode; return *this; }
    CommandPollBuilder& timeout(int ms) { m_timeoutMs = ms; return *this; }
    CommandPollBuilder& maxOutputBytes(std::size_t bytes) { m_maxBytes = bytes; return *this; }
    CommandPollBuilder& stripAnsi(bool v = true) { m_stripAnsi = v; return *this; }
    CommandPollBuilder& stdinData(QByteArray data) { m_stdinData = std::move(data); return *this; }
    CommandPollBuilder& env(QString k, QString v) { m_extraEnv.insert(std::move(k), std::move(v)); return *this; }
    CommandPollBuilder& workingDir(QString dir) { m_workingDir = std::move(dir); return *this; }
    CommandPollBuilder& backoff(int maxMs) { m_backoffMaxMs = std::max(0, maxMs); return *this; }
    CommandPollBuilder& initial(T val) { m_initial = std::move(val); return *this; }

    CommandPollBuilder& parse(std::function<std::optional<T>(const CommandResult&)> fn) {
        m_parser = std::move(fn);
        return *this;
    }

    CommandPollBuilder& parseText(std::function<T(const QString&)> fn) {
        m_parser = [f = std::move(fn)](const CommandResult& r) -> std::optional<T> {
            if (!r.ok()) return std::nullopt;
            return f(r.stdoutText());
        };
        return *this;
    }

    CommandPollBuilder& parseJson(std::function<std::optional<T>(const QJsonDocument&)> fn) {
        m_parser = [f = std::move(fn)](const CommandResult& r) -> std::optional<T> {
            if (!r.ok()) return std::nullopt;
            QJsonParseError err{};
            const QJsonDocument doc = QJsonDocument::fromJson(r.stdoutBytes, &err);
            if (err.error != QJsonParseError::NoError) return std::nullopt;
            return f(doc);
        };
        return *this;
    }

    [[nodiscard]] Resource<T> start() {
        Resource<T> res(std::move(m_initial));
        if (!m_ctx || !m_scope || !m_parser) return res;

        struct Runner {
            IPluginContext* ctx = nullptr;
            QPointer<QObject> scope;
            QString program;
            std::function<QStringList()> argsFn;
            std::function<int()> intervalFn;
            std::function<bool()> activeFn;
            std::function<std::optional<T>(const CommandResult&)> parser;
            QByteArray stdinData;
            QMap<QString, QString> extraEnv;
            QString workingDir;
            Overlap overlap = Overlap::CancelPrevious;
            int timeoutMs = 15000;
            std::size_t maxBytes = 1024u * 1024u;
            bool stripAnsi = false;
            int backoffMaxMs = 0;
            int failStreak = 0;
            int currentIntervalMs = 5000;
            bool active = true;
            QStringList currentArgs;
            TaskId cmdTask = 0u;
            TaskId timerTask = 0u;
            std::uint64_t seq = 0u;
            Resource<T> res;

            void cancelTimer() {
                if (ctx && timerTask != 0u) ctx->cancelTask(timerTask);
                timerTask = 0u;
            }
            void cancelCmd() {
                if (ctx && cmdTask != 0u) ctx->cancelTask(cmdTask);
                cmdTask = 0u;
            }
            void scheduleNext(const std::shared_ptr<Runner>& self) {
                cancelTimer();
                if (!ctx || scope.isNull() || !active || currentIntervalMs <= 0) return;
                const int waitMs = backoffDelayMs(currentIntervalMs, backoffMaxMs, failStreak);
                std::weak_ptr<Runner> weak = self;
                timerTask = ctx->scheduleOnce(waitMs, [weak]() {
                    if (auto r = weak.lock()) {
                        r->timerTask = 0u;
                        r->trigger(r);
                    }
                });
            }
            void trigger(const std::shared_ptr<Runner>& self) {
                if (!ctx || scope.isNull()) return;
                if (cmdTask != 0u) {
                    if (overlap == Overlap::DropIfRunning) return;
                    cancelCmd();
                }
                const std::uint64_t mySeq = ++seq;
                res.loading.set(true);

                CommandRequest req;
                req.program = program;
                req.args = currentArgs;
                req.stdinData = stdinData;
                req.extraEnv = extraEnv;
                req.workingDir = workingDir;
                req.timeoutMs = timeoutMs;
                req.maxOutputBytes = maxBytes;
                req.stripAnsi = stripAnsi;

                std::weak_ptr<Runner> weak = self;
                cmdTask = ctx->runCommand(std::move(req), [weak, mySeq](const CommandResult& cr) {
                    auto r = weak.lock();
                    if (!r || r->scope.isNull() || r->seq != mySeq) return;
                    r->cmdTask = 0u;
                    auto parsed = r->parser ? r->parser(cr) : std::nullopt;
                    if (parsed.has_value()) {
                        r->failStreak = 0;
                        lerp::kit::BatchScope batch;
                        r->res.loading.set(false);
                        r->res.setValue(std::move(*parsed));
                    } else {
                        ++r->failStreak;
                        const QString err = !cr.stderrBytes.isEmpty()
                            ? cr.stderrText().trimmed()
                            : (!cr.error.isEmpty() ? cr.error : QStringLiteral("command parse failed"));
                        r->res.setFailure(err);
                    }
                    r->scheduleNext(r);
                });
                if (cmdTask == 0u) {
                    ++failStreak;
                    res.setFailure(QStringLiteral("failed to start command"));
                    scheduleNext(self);
                }
            }
        };

        auto runner = std::make_shared<Runner>(Runner{
            m_ctx, m_scope, std::move(m_program), std::move(m_argsFn), std::move(m_intervalFn),
            std::move(m_activeFn), std::move(m_parser), std::move(m_stdinData), std::move(m_extraEnv),
            std::move(m_workingDir), m_overlap, m_timeoutMs, m_maxBytes, m_stripAnsi, m_backoffMaxMs,
            0, 5000, true, {}, 0u, 0u, 0u, res,
        });

        std::weak_ptr<Runner> weakRunner = runner;
        res.setControl(
            [weakRunner]() {
                if (auto r = weakRunner.lock()) {
                    r->cancelTimer();
                    r->trigger(r);
                }
            },
            [weakRunner]() {
                if (auto r = weakRunner.lock()) r->failStreak = 0;
            });

        lerp::kit::effect(m_scope, [runner]() -> std::function<void()> {
            const bool active = runner->activeFn ? runner->activeFn() : true;
            const int iv = runner->intervalFn ? runner->intervalFn() : 5000;
            const QStringList args = runner->argsFn ? runner->argsFn() : QStringList{};
            runner->active = active;
            runner->currentIntervalMs = iv;
            runner->currentArgs = args;
            if (active) {
                lerp::kit::untrack([&]() { runner->trigger(runner); });
            }
            return [runner]() {
                ++runner->seq;
                runner->cancelTimer();
                runner->cancelCmd();
                runner->res.loading.set(false);
            };
        });

        return res;
    }

private:
    IPluginContext* m_ctx = nullptr;
    QObject* m_scope = nullptr;
    QString m_program;
    std::function<QStringList()> m_argsFn;
    std::function<int()> m_intervalFn = []() { return 5000; };
    std::function<bool()> m_activeFn = []() { return true; };
    std::function<std::optional<T>(const CommandResult&)> m_parser;
    QByteArray m_stdinData;
    QMap<QString, QString> m_extraEnv;
    QString m_workingDir;
    Overlap m_overlap = Overlap::CancelPrevious;
    int m_timeoutMs = 15000;
    std::size_t m_maxBytes = 1024u * 1024u;
    bool m_stripAnsi = false;
    int m_backoffMaxMs = 0;
    T m_initial{};
};

template <typename T>
class CommandStreamBuilder final {
public:
    CommandStreamBuilder(IPluginContext* ctx, QObject* scope, QString program, QStringList args)
        : m_ctx(ctx), m_scope(scope), m_program(std::move(program)), m_args(std::move(args)) {}

    CommandStreamBuilder& activeWhen(bool v) { m_activeFn = [v]() { return v; }; return *this; }
    template <typename S>
        requires lerp::kit::SignalOf<S, bool>
    CommandStreamBuilder& activeWhen(S sig) { m_activeFn = [sig]() { return sig.get(); }; return *this; }

    CommandStreamBuilder& stripAnsi(bool v = true) { m_stripAnsi = v; return *this; }
    CommandStreamBuilder& env(QString k, QString v) { m_extraEnv.insert(std::move(k), std::move(v)); return *this; }
    CommandStreamBuilder& workingDir(QString dir) { m_workingDir = std::move(dir); return *this; }
    CommandStreamBuilder& restartOnExit(int minMs = 1000, int maxMs = 30000) {
        m_restart = true;
        m_restartMinMs = std::max(100, minMs);
        m_restartMaxMs = std::max(m_restartMinMs, maxMs);
        return *this;
    }
    CommandStreamBuilder& initial(T val) { m_initial = std::move(val); return *this; }
    CommandStreamBuilder& onLine(std::function<void(const QString&, T&)> fn) {
        m_onLine = std::move(fn);
        return *this;
    }

    [[nodiscard]] Resource<T> start() {
        Resource<T> res(std::move(m_initial));
        if (!m_ctx || !m_scope || !m_onLine) return res;

        struct Runner {
            IPluginContext* ctx = nullptr;
            QPointer<QObject> scope;
            QString program;
            QStringList args;
            std::function<bool()> activeFn;
            std::function<void(const QString&, T&)> onLine;
            QMap<QString, QString> extraEnv;
            QString workingDir;
            bool stripAnsi = false;
            bool restart = false;
            int restartMinMs = 1000;
            int restartMaxMs = 30000;
            int restartStreak = 0;
            bool active = true;
            TaskId streamTask = 0u;
            TaskId restartTimer = 0u;
            std::uint64_t seq = 0u;
            Resource<T> res;

            void stop() {
                ++seq;
                if (ctx && restartTimer != 0u) ctx->cancelTask(restartTimer);
                restartTimer = 0u;
                if (ctx && streamTask != 0u) ctx->cancelTask(streamTask);
                streamTask = 0u;
                res.loading.set(false);
            }

            void launch(const std::shared_ptr<Runner>& self) {
                stop();
                if (!ctx || scope.isNull() || !active) return;
                const std::uint64_t mySeq = ++seq;
                res.loading.set(true);
                CommandRequest req;
                req.program = program;
                req.args = args;
                req.extraEnv = extraEnv;
                req.workingDir = workingDir;
                req.stripAnsi = stripAnsi;
                req.timeoutMs = 0;

                std::weak_ptr<Runner> weak = self;
                streamTask = ctx->watchCommandLines(
                    std::move(req),
                    [weak, mySeq](const QString& line) {
                        auto r = weak.lock();
                        if (!r || r->scope.isNull() || r->seq != mySeq || !r->onLine) return;
                        r->restartStreak = 0;
                        T next = r->res.peek();
                        r->onLine(line, next);
                        lerp::kit::BatchScope batch;
                        r->res.loading.set(false);
                        r->res.setValue(std::move(next));
                    },
                    [weak, mySeq](CommandStatus, int code, const QString& err) {
                        auto r = weak.lock();
                        if (!r || r->scope.isNull() || r->seq != mySeq) return;
                        r->streamTask = 0u;
                        r->res.setFailure(err.isEmpty() ? QStringLiteral("stream exited (%1)").arg(code) : err);
                        if (r->restart && r->active && r->ctx) {
                            const int delay = backoffDelayMs(r->restartMinMs, r->restartMaxMs, r->restartStreak++);
                            r->restartTimer = r->ctx->scheduleOnce(delay, [weak]() {
                                if (auto r2 = weak.lock()) {
                                    r2->restartTimer = 0u;
                                    r2->launch(r2);
                                }
                            });
                        }
                    });
            }
        };

        auto runner = std::make_shared<Runner>(Runner{
            m_ctx, m_scope, std::move(m_program), std::move(m_args), std::move(m_activeFn),
            std::move(m_onLine), std::move(m_extraEnv), std::move(m_workingDir), m_stripAnsi,
            m_restart, m_restartMinMs, m_restartMaxMs, 0, true, 0u, 0u, 0u, res,
        });

        std::weak_ptr<Runner> weakRunner = runner;
        res.setControl(
            [weakRunner]() {
                if (auto r = weakRunner.lock()) r->launch(r);
            },
            [weakRunner]() {
                if (auto r = weakRunner.lock()) r->restartStreak = 0;
            });

        lerp::kit::effect(m_scope, [runner]() -> std::function<void()> {
            runner->active = runner->activeFn ? runner->activeFn() : true;
            if (runner->active) {
                lerp::kit::untrack([&]() { runner->launch(runner); });
            }
            return [runner]() { runner->stop(); };
        });

        return res;
    }

private:
    IPluginContext* m_ctx = nullptr;
    QObject* m_scope = nullptr;
    QString m_program;
    QStringList m_args;
    std::function<bool()> m_activeFn = []() { return true; };
    std::function<void(const QString&, T&)> m_onLine;
    QMap<QString, QString> m_extraEnv;
    QString m_workingDir;
    bool m_stripAnsi = false;
    bool m_restart = false;
    int m_restartMinMs = 1000;
    int m_restartMaxMs = 30000;
    T m_initial{};
};

template <typename T>
class HttpPollBuilder final {
public:
    HttpPollBuilder(IPluginContext* ctx, QObject* scope, std::function<QString()> urlFn)
        : m_ctx(ctx), m_scope(scope), m_urlFn(std::move(urlFn)) {}

    HttpPollBuilder& method(QString m) { m_method = std::move(m); return *this; }
    HttpPollBuilder& unixSocket(QString path) { m_unixSocket = std::move(path); return *this; }
    HttpPollBuilder& header(QString k, QString v) { m_headers.insert(std::move(k), std::move(v)); return *this; }
    HttpPollBuilder& body(QByteArray b) { m_body = std::move(b); return *this; }
    HttpPollBuilder& bearerSecret(QString key) { m_bearerSecretKey = std::move(key); return *this; }
    HttpPollBuilder& etagCache(bool v = true) { m_etagCache = v; return *this; }
    HttpPollBuilder& timeout(int ms) { m_timeoutMs = ms; return *this; }
    HttpPollBuilder& maxResponseBytes(std::size_t bytes) { m_maxBytes = bytes; return *this; }
    HttpPollBuilder& backoff(int maxMs) { m_backoffMaxMs = std::max(0, maxMs); return *this; }
    HttpPollBuilder& initial(T val) { m_initial = std::move(val); return *this; }

    HttpPollBuilder& interval(int ms) { m_intervalFn = [ms]() { return ms; }; return *this; }
    template <typename S>
        requires lerp::kit::SignalOf<S, int>
    HttpPollBuilder& interval(S sig) { m_intervalFn = [sig]() { return sig.get(); }; return *this; }

    HttpPollBuilder& activeWhen(bool v) { m_activeFn = [v]() { return v; }; return *this; }
    template <typename S>
        requires lerp::kit::SignalOf<S, bool>
    HttpPollBuilder& activeWhen(S sig) { m_activeFn = [sig]() { return sig.get(); }; return *this; }

    HttpPollBuilder& parse(std::function<std::optional<T>(const HttpResult&)> fn) {
        m_parser = std::move(fn);
        return *this;
    }

    HttpPollBuilder& parseJson(std::function<std::optional<T>(const QJsonDocument&)> fn) {
        m_parser = [f = std::move(fn)](const HttpResult& r) -> std::optional<T> {
            if (!r.ok) return std::nullopt;
            QJsonParseError err{};
            const QJsonDocument doc = QJsonDocument::fromJson(r.body, &err);
            if (err.error != QJsonParseError::NoError) return std::nullopt;
            return f(doc);
        };
        return *this;
    }

    [[nodiscard]] Resource<T> start() {
        Resource<T> res(std::move(m_initial));
        if (!m_ctx || !m_scope || !m_parser) return res;

        struct Runner {
            IPluginContext* ctx = nullptr;
            QPointer<QObject> scope;
            std::function<QString()> urlFn;
            std::function<int()> intervalFn;
            std::function<bool()> activeFn;
            std::function<std::optional<T>(const HttpResult&)> parser;
            QString method;
            QString unixSocket;
            QMap<QString, QString> headers;
            QByteArray body;
            QString bearerSecretKey;
            QString cachedBearer;
            bool bearerLoaded = false;
            bool etagCache = false;
            QString lastEtag;
            int timeoutMs = 15000;
            std::size_t maxBytes = 4u * 1024u * 1024u;
            int backoffMaxMs = 0;
            int failStreak = 0;
            int currentIntervalMs = 60000;
            bool active = true;
            QString currentUrl;
            TaskId activeTask = 0u;
            TaskId timerTask = 0u;
            std::uint64_t seq = 0u;
            Resource<T> res;

            void cancelAll() {
                ++seq;
                if (ctx && timerTask != 0u) ctx->cancelTask(timerTask);
                timerTask = 0u;
                if (ctx && activeTask != 0u) ctx->cancelTask(activeTask);
                activeTask = 0u;
                res.loading.set(false);
            }

            void scheduleNext(const std::shared_ptr<Runner>& self) {
                if (ctx && timerTask != 0u) ctx->cancelTask(timerTask);
                timerTask = 0u;
                if (!ctx || scope.isNull() || !active || currentIntervalMs <= 0) return;
                const int waitMs = backoffDelayMs(currentIntervalMs, backoffMaxMs, failStreak);
                std::weak_ptr<Runner> weak = self;
                timerTask = ctx->scheduleOnce(waitMs, [weak]() {
                    if (auto r = weak.lock()) {
                        r->timerTask = 0u;
                        r->trigger(r);
                    }
                });
            }

            void sendHttp(const std::shared_ptr<Runner>& self, std::uint64_t mySeq) {
                HttpRequest req;
                req.method = method;
                req.url = currentUrl;
                req.unixSocketPath = unixSocket;
                req.headers = headers;
                if (!cachedBearer.isEmpty()) {
                    req.headers.insert(QStringLiteral("Authorization"),
                                       QStringLiteral("Bearer ") + cachedBearer);
                }
                if (etagCache && !lastEtag.isEmpty()) {
                    req.headers.insert(QStringLiteral("If-None-Match"), lastEtag);
                }
                req.body = body;
                req.timeoutMs = timeoutMs;
                req.maxResponseBytes = maxBytes;

                std::weak_ptr<Runner> weak = self;
                activeTask = ctx->httpRequest(std::move(req), [weak, mySeq](const HttpResult& hr) {
                    auto r = weak.lock();
                    if (!r || r->scope.isNull() || r->seq != mySeq) return;
                    r->activeTask = 0u;
                    if (r->etagCache && hr.statusCode == 304) {
                        r->failStreak = 0;
                        lerp::kit::BatchScope batch;
                        r->res.loading.set(false);
                        r->res.error.set(QString{});
                        r->res.updatedAtMs.set(QDateTime::currentMSecsSinceEpoch());
                        r->scheduleNext(r);
                        return;
                    }
                    if (r->etagCache) {
                        const QString etag = hr.headers.value(QStringLiteral("etag"));
                        if (!etag.isEmpty()) r->lastEtag = etag;
                    }
                    auto parsed = r->parser ? r->parser(hr) : std::nullopt;
                    if (parsed.has_value()) {
                        r->failStreak = 0;
                        lerp::kit::BatchScope batch;
                        r->res.loading.set(false);
                        r->res.setValue(std::move(*parsed));
                    } else {
                        ++r->failStreak;
                        r->res.setFailure(hr.error.isEmpty()
                                              ? QStringLiteral("HTTP %1").arg(hr.statusCode)
                                              : hr.error);
                    }
                    r->scheduleNext(r);
                });
                if (activeTask == 0u) {
                    ++failStreak;
                    res.setFailure(QStringLiteral("failed to issue HTTP request"));
                    scheduleNext(self);
                }
            }

            void trigger(const std::shared_ptr<Runner>& self) {
                if (!ctx || scope.isNull() || currentUrl.trimmed().isEmpty()) return;
                if (activeTask != 0u) {
                    ctx->cancelTask(activeTask);
                    activeTask = 0u;
                }
                const std::uint64_t mySeq = ++seq;
                res.loading.set(true);

                if (!bearerSecretKey.isEmpty() && !bearerLoaded) {
                    std::weak_ptr<Runner> weak = self;
                    activeTask = ctx->getSecret(bearerSecretKey, [weak, mySeq](const SecretResult& sr) {
                        auto r = weak.lock();
                        if (!r || r->scope.isNull() || r->seq != mySeq) return;
                        r->activeTask = 0u;
                        r->bearerLoaded = true;
                        if (sr.ok && sr.found) r->cachedBearer = sr.value;
                        r->sendHttp(r, mySeq);
                    });
                    if (activeTask != 0u) return;
                }
                sendHttp(self, mySeq);
            }
        };

        auto runner = std::make_shared<Runner>(Runner{
            m_ctx, m_scope, std::move(m_urlFn), std::move(m_intervalFn), std::move(m_activeFn),
            std::move(m_parser), std::move(m_method), std::move(m_unixSocket), std::move(m_headers),
            std::move(m_body), std::move(m_bearerSecretKey), {}, false, m_etagCache, {},
            m_timeoutMs, m_maxBytes, m_backoffMaxMs, 0, 60000, true, {}, 0u, 0u, 0u, res,
        });

        std::weak_ptr<Runner> weakRunner = runner;
        res.setControl(
            [weakRunner]() {
                if (auto r = weakRunner.lock()) {
                    if (r->ctx && r->timerTask != 0u) r->ctx->cancelTask(r->timerTask);
                    r->timerTask = 0u;
                    r->bearerLoaded = false;
                    r->trigger(r);
                }
            },
            [weakRunner]() {
                if (auto r = weakRunner.lock()) r->failStreak = 0;
            });

        lerp::kit::effect(m_scope, [runner]() -> std::function<void()> {
            const bool active = runner->activeFn ? runner->activeFn() : true;
            const int iv = runner->intervalFn ? runner->intervalFn() : 60000;
            const QString url = runner->urlFn ? runner->urlFn() : QString{};
            runner->active = active;
            runner->currentIntervalMs = iv;
            runner->currentUrl = url;
            if (active && !url.trimmed().isEmpty()) {
                lerp::kit::untrack([&]() { runner->trigger(runner); });
            }
            return [runner]() { runner->cancelAll(); };
        });

        return res;
    }

private:
    IPluginContext* m_ctx = nullptr;
    QObject* m_scope = nullptr;
    std::function<QString()> m_urlFn;
    std::function<int()> m_intervalFn = []() { return 60000; };
    std::function<bool()> m_activeFn = []() { return true; };
    std::function<std::optional<T>(const HttpResult&)> m_parser;
    QString m_method = QStringLiteral("GET");
    QString m_unixSocket;
    QMap<QString, QString> m_headers;
    QByteArray m_body;
    QString m_bearerSecretKey;
    bool m_etagCache = false;
    int m_timeoutMs = 15000;
    std::size_t m_maxBytes = 4u * 1024u * 1024u;
    int m_backoffMaxMs = 0;
    T m_initial{};
};

template <typename T>
class FileWatchBuilder final {
public:
    FileWatchBuilder(IPluginContext* ctx, QObject* scope, std::function<QString()> pathFn)
        : m_ctx(ctx), m_scope(scope), m_pathFn(std::move(pathFn)) {}

    FileWatchBuilder& debounce(int ms) { m_debounceMs = ms; return *this; }
    FileWatchBuilder& maxBytes(std::size_t bytes) { m_maxBytes = bytes; return *this; }
    FileWatchBuilder& initial(T val) { m_initial = std::move(val); return *this; }

    FileWatchBuilder& activeWhen(bool v) { m_activeFn = [v]() { return v; }; return *this; }
    template <typename S>
        requires lerp::kit::SignalOf<S, bool>
    FileWatchBuilder& activeWhen(S sig) { m_activeFn = [sig]() { return sig.get(); }; return *this; }

    FileWatchBuilder& parseBytes(std::function<std::optional<T>(const QByteArray&)> fn) {
        m_bytesParser = std::move(fn);
        m_jsonParser = nullptr;
        return *this;
    }

    FileWatchBuilder& parseJson(std::function<std::optional<T>(const QJsonDocument&)> fn) {
        m_jsonParser = std::move(fn);
        m_bytesParser = nullptr;
        return *this;
    }

    [[nodiscard]] Resource<T> start() {
        Resource<T> res(std::move(m_initial));
        if (!m_ctx || !m_scope || (!m_bytesParser && !m_jsonParser)) return res;

        struct Runner {
            IPluginContext* ctx = nullptr;
            QPointer<QObject> scope;
            std::function<QString()> pathFn;
            std::function<bool()> activeFn;
            std::function<std::optional<T>(const QByteArray&)> bytesParser;
            std::function<std::optional<T>(const QJsonDocument&)> jsonParser;
            int debounceMs = 50;
            std::size_t maxBytes = 4u * 1024u * 1024u;
            QString currentPath;
            TaskId watchTask = 0u;
            TaskId readTask = 0u;
            std::uint64_t seq = 0u;
            Resource<T> res;

            void cancelAll() {
                ++seq;
                if (ctx && watchTask != 0u) ctx->cancelTask(watchTask);
                watchTask = 0u;
                if (ctx && readTask != 0u) ctx->cancelTask(readTask);
                readTask = 0u;
                res.loading.set(false);
            }

            void readNow(const std::shared_ptr<Runner>& self) {
                if (!ctx || scope.isNull() || currentPath.trimmed().isEmpty()) return;
                if (readTask != 0u) {
                    ctx->cancelTask(readTask);
                    readTask = 0u;
                }
                const std::uint64_t mySeq = ++seq;
                res.loading.set(true);
                std::weak_ptr<Runner> weak = self;
                if (jsonParser) {
                    readTask = ctx->readJsonAsync(currentPath, maxBytes, [weak, mySeq](const JsonReadResult& jr) {
                        auto r = weak.lock();
                        if (!r || r->scope.isNull() || r->seq != mySeq) return;
                        r->readTask = 0u;
                        if (!jr.ok) {
                            r->res.setFailure(jr.error);
                            return;
                        }
                        auto parsed = r->jsonParser(jr.document);
                        if (parsed.has_value()) {
                            lerp::kit::BatchScope batch;
                            r->res.loading.set(false);
                            r->res.setValue(std::move(*parsed));
                        } else {
                            r->res.setFailure(QStringLiteral("JSON transform failed"));
                        }
                    });
                } else {
                    readTask = ctx->readFileAsync(currentPath, maxBytes, [weak, mySeq](const FileReadResult& fr) {
                        auto r = weak.lock();
                        if (!r || r->scope.isNull() || r->seq != mySeq) return;
                        r->readTask = 0u;
                        if (!fr.ok) {
                            r->res.setFailure(fr.error);
                            return;
                        }
                        auto parsed = r->bytesParser(fr.bytes);
                        if (parsed.has_value()) {
                            lerp::kit::BatchScope batch;
                            r->res.loading.set(false);
                            r->res.setValue(std::move(*parsed));
                        } else {
                            r->res.setFailure(QStringLiteral("file parse failed"));
                        }
                    });
                }
            }
        };

        auto runner = std::make_shared<Runner>(Runner{
            m_ctx, m_scope, std::move(m_pathFn), std::move(m_activeFn),
            std::move(m_bytesParser), std::move(m_jsonParser),
            m_debounceMs, m_maxBytes, {}, 0u, 0u, 0u, res,
        });

        std::weak_ptr<Runner> weakRunner = runner;
        res.setControl([weakRunner]() {
            if (auto r = weakRunner.lock()) r->readNow(r);
        });

        lerp::kit::effect(m_scope, [runner]() -> std::function<void()> {
            const bool active = runner->activeFn ? runner->activeFn() : true;
            const QString path = runner->pathFn ? runner->pathFn() : QString{};
            runner->currentPath = path;
            if (active && !path.trimmed().isEmpty()) {
                lerp::kit::untrack([&]() {
                    std::weak_ptr<Runner> weak = runner;
                    runner->watchTask = runner->ctx->watchFile(
                        path,
                        [weak]() {
                            if (auto r = weak.lock()) r->readNow(r);
                        },
                        runner->debounceMs);
                    runner->readNow(runner);
                });
            }
            return [runner]() { runner->cancelAll(); };
        });

        return res;
    }

private:
    IPluginContext* m_ctx = nullptr;
    QObject* m_scope = nullptr;
    std::function<QString()> m_pathFn;
    std::function<bool()> m_activeFn = []() { return true; };
    std::function<std::optional<T>(const QByteArray&)> m_bytesParser;
    std::function<std::optional<T>(const QJsonDocument&)> m_jsonParser;
    int m_debounceMs = 50;
    std::size_t m_maxBytes = 4u * 1024u * 1024u;
    T m_initial{};
};

template <typename T>
class ProcPollBuilder final {
public:
    ProcPollBuilder(IPluginContext* ctx, QObject* scope, QString path)
        : m_ctx(ctx), m_scope(scope), m_path(std::move(path)) {}

    ProcPollBuilder& interval(int ms) { m_intervalFn = [ms]() { return ms; }; return *this; }
    template <typename S>
        requires lerp::kit::SignalOf<S, int>
    ProcPollBuilder& interval(S sig) { m_intervalFn = [sig]() { return sig.get(); }; return *this; }

    ProcPollBuilder& activeWhen(bool v) { m_activeFn = [v]() { return v; }; return *this; }
    template <typename S>
        requires lerp::kit::SignalOf<S, bool>
    ProcPollBuilder& activeWhen(S sig) { m_activeFn = [sig]() { return sig.get(); }; return *this; }

    ProcPollBuilder& maxBytes(std::size_t bytes) { m_maxBytes = bytes; return *this; }
    ProcPollBuilder& initial(T val) { m_initial = std::move(val); return *this; }
    ProcPollBuilder& parse(std::function<std::optional<T>(const QByteArray&)> fn) {
        m_parser = std::move(fn);
        return *this;
    }

    [[nodiscard]] Resource<T> start() {
        Resource<T> res(std::move(m_initial));
        if (!m_ctx || !m_scope || !m_parser) return res;

        struct Runner {
            IPluginContext* ctx = nullptr;
            QPointer<QObject> scope;
            QString path;
            std::function<int()> intervalFn;
            std::function<bool()> activeFn;
            std::function<std::optional<T>(const QByteArray&)> parser;
            std::size_t maxBytes = 256u * 1024u;
            TaskId timerTask = 0u;
            Resource<T> res;

            void sample() {
                if (!ctx || scope.isNull() || !parser) return;
                QByteArray bytes;
                if (!ctx->readFileSync(path, &bytes, maxBytes)) {
                    res.setFailure(QStringLiteral("failed to read ") + path);
                    return;
                }
                auto parsed = parser(bytes);
                if (parsed.has_value()) {
                    res.setValue(std::move(*parsed));
                }
            }
        };

        auto runner = std::make_shared<Runner>(Runner{
            m_ctx, m_scope, std::move(m_path), std::move(m_intervalFn),
            std::move(m_activeFn), std::move(m_parser), m_maxBytes, 0u, res,
        });

        std::weak_ptr<Runner> weakRunner = runner;
        res.setControl([weakRunner]() {
            if (auto r = weakRunner.lock()) r->sample();
        });

        lerp::kit::effect(m_scope, [runner]() -> std::function<void()> {
            const bool active = runner->activeFn ? runner->activeFn() : true;
            const int iv = runner->intervalFn ? runner->intervalFn() : 1000;
            if (active) {
                lerp::kit::untrack([&]() {
                    runner->sample();
                    if (iv > 0) {
                        std::weak_ptr<Runner> weak = runner;
                        runner->timerTask = runner->ctx->scheduleInterval(iv, [weak]() {
                            if (auto r = weak.lock()) r->sample();
                        });
                    }
                });
            }
            return [runner]() {
                if (runner->ctx && runner->timerTask != 0u) runner->ctx->cancelTask(runner->timerTask);
                runner->timerTask = 0u;
            };
        });

        return res;
    }

private:
    IPluginContext* m_ctx = nullptr;
    QObject* m_scope = nullptr;
    QString m_path;
    std::function<int()> m_intervalFn = []() { return 1000; };
    std::function<bool()> m_activeFn = []() { return true; };
    std::function<std::optional<T>(const QByteArray&)> m_parser;
    std::size_t m_maxBytes = 256u * 1024u;
    T m_initial{};
};

} // namespace detail

// Public free-function resource factories (usable from ReactivePlugin or helper controller classes).
template <typename T>
[[nodiscard]] inline detail::CommandPollBuilder<T> pollCommand(
    IPluginContext* ctx, QObject* scope, QString program, QStringList args = {}) {
    return detail::CommandPollBuilder<T>(ctx, scope, std::move(program), std::move(args));
}

template <typename T>
[[nodiscard]] inline detail::CommandStreamBuilder<T> streamCommand(
    IPluginContext* ctx, QObject* scope, QString program, QStringList args = {}) {
    return detail::CommandStreamBuilder<T>(ctx, scope, std::move(program), std::move(args));
}

template <typename T>
[[nodiscard]] inline detail::HttpPollBuilder<T> pollHttp(
    IPluginContext* ctx, QObject* scope, QString url) {
    return detail::HttpPollBuilder<T>(ctx, scope, [u = std::move(url)]() { return u; });
}

template <typename T, typename S>
    requires lerp::kit::SignalOf<S, QString>
[[nodiscard]] inline detail::HttpPollBuilder<T> pollHttp(
    IPluginContext* ctx, QObject* scope, S urlSig) {
    return detail::HttpPollBuilder<T>(ctx, scope, [urlSig]() { return urlSig.get(); });
}

template <typename T>
[[nodiscard]] inline detail::FileWatchBuilder<T> watchFile(
    IPluginContext* ctx, QObject* scope, QString path) {
    return detail::FileWatchBuilder<T>(ctx, scope, [p = std::move(path)]() { return p; });
}

template <typename T, typename S>
    requires lerp::kit::SignalOf<S, QString>
[[nodiscard]] inline detail::FileWatchBuilder<T> watchFile(
    IPluginContext* ctx, QObject* scope, S pathSig) {
    return detail::FileWatchBuilder<T>(ctx, scope, [pathSig]() { return pathSig.get(); });
}

template <typename T>
[[nodiscard]] inline detail::ProcPollBuilder<T> pollProcFile(
    IPluginContext* ctx, QObject* scope, QString path) {
    return detail::ProcPollBuilder<T>(ctx, scope, std::move(path));
}

struct CommandSpec {
    QString id{};
    QString title{};
    QString subtitle{};
    QString icon{};
    std::function<bool()> when{};
    std::function<void()> run{};
};

// Declarative reactive base class built on LerpKit's signal graph and PluginBase::scope().
// Automatically handles equality-deduped PluginChange notifications, setting sync,
// conditional commands, panel/overlay/service reactive state, and unload cleanup.
class ReactivePlugin : public PluginBase {
public:
    bool onLoad(IPluginContext* c) final {
        if (c) m_theme.set(c->theme());
        return PluginBase::onLoad(c);
    }

    void onUnload() final {
        PluginBase::onUnload();
        m_panelOpen.set(false);
        m_overlayOpen.set(false);
        m_serviceRunning.set(false);
        m_settingSyncers.clear();
        m_commands.clear();
        m_surfaceMethods.clear();
        m_menuActions.clear();
        m_panelBuilder = nullptr;
        m_overlayBuilder = nullptr;
        m_barLeftClick = nullptr;
        m_barRightClick = nullptr;
        m_barMiddleClick = nullptr;
        m_controlToggle = nullptr;
        m_controlValue = nullptr;
        m_dockClick = nullptr;
        m_menuFallback = nullptr;
        m_panelOpenHook = nullptr;
        m_panelCloseHook = nullptr;
    }

    void onSettingsChanged(const QString& key) override {
        lerp::kit::BatchScope batch;
        for (const auto& entry : m_settingSyncers) {
            if (key.isEmpty() || entry.key == key) entry.sync();
        }
        onSettingUpdated(key);
    }

    void onThemeChanged() override {
        if (hasCtx()) m_theme.set(ctx()->theme());
    }

    void startService() override {
        m_serviceRunning.set(true);
        notifyChanged(PluginChange::Service);
    }

    void stopService() override {
        m_serviceRunning.set(false);
        notifyChanged(PluginChange::Service);
    }

    [[nodiscard]] bool isServiceRunning() const override { return m_serviceRunning.peek(); }
    [[nodiscard]] QJsonObject serviceStatus() const override { return m_serviceStatus; }

    [[nodiscard]] BarWidgetState barWidgetState() const override { return m_barState; }
    void onBarWidgetClicked(int button, const SurfaceAnchor& anchor) override {
        if (button == static_cast<int>(Qt::RightButton)) {
            if (m_barRightClick) m_barRightClick(anchor);
        } else if (button == static_cast<int>(Qt::MiddleButton)) {
            if (m_barMiddleClick) m_barMiddleClick(anchor);
        } else {
            if (m_barLeftClick) m_barLeftClick(anchor);
        }
    }

    [[nodiscard]] DockItemState dockItemState() const override { return m_dockState; }
    void onDockItemClicked() override {
        if (m_dockClick) m_dockClick();
    }

    [[nodiscard]] ControlTileState controlTileState() const override { return m_controlTileState; }
    void toggleControlTile() override {
        if (m_controlToggle) m_controlToggle();
    }
    void setControlTileValue(double v) override {
        if (m_controlValue) m_controlValue(v);
    }

    [[nodiscard]] QVector<PluginCommandItem> commands() const override {
        QVector<PluginCommandItem> out;
        const QString pid = hasCtx() ? ctx()->pluginId() : QString{};
        for (const auto& cmd : m_commands) {
            if (!cmd.visible) continue;
            PluginCommandItem item;
            item.pluginId = pid;
            item.id = cmd.spec.id;
            item.title = cmd.spec.title;
            item.subtitle = cmd.spec.subtitle;
            item.icon = cmd.spec.icon;
            out.append(std::move(item));
        }
        return out;
    }

    bool runCommand(const QString& commandId) override {
        for (const auto& cmd : m_commands) {
            if (cmd.spec.id == commandId) {
                if (cmd.spec.run) cmd.spec.run();
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] QVector<PluginMenuItem> menuItems() const override { return m_menuItems; }
    bool runMenuItem(const QString& itemId) override {
        if (const auto it = m_menuActions.find(itemId); it != m_menuActions.end() && it->second) {
            it->second();
            return true;
        }
        return m_menuFallback ? m_menuFallback(itemId) : false;
    }

    QQuickItem* createPanelContent(QQuickItem* parent) override {
        return m_panelBuilder ? m_panelBuilder(parent) : nullptr;
    }
    void onPanelOpen(const QString& payload) override {
        m_panelOpen.set(true);
        if (m_panelOpenHook) m_panelOpenHook(payload);
    }
    void onPanelClose() override {
        m_panelOpen.set(false);
        if (m_panelCloseHook) m_panelCloseHook();
    }

    QQuickItem* createOverlayContent(QQuickItem* parent) override {
        return m_overlayBuilder ? m_overlayBuilder(parent) : nullptr;
    }
    void onOverlayOpen(const QString&) override { m_overlayOpen.set(true); }
    void onOverlayClose() override { m_overlayOpen.set(false); }

    QString surfaceCall(const QString& method, const QString& arg, QString* errorOut) override {
        if (const auto it = m_surfaceMethods.find(method); it != m_surfaceMethods.end() && it->second) {
            return it->second(arg, errorOut);
        }
        return PluginBase::surfaceCall(method, arg, errorOut);
    }

protected:
    virtual void onSettingUpdated(const QString&) {}

    [[nodiscard]] lerp::kit::State<bool> panelOpen() const { return m_panelOpen; }
    [[nodiscard]] lerp::kit::State<bool> overlayOpen() const { return m_overlayOpen; }
    [[nodiscard]] lerp::kit::State<bool> serviceRunning() const { return m_serviceRunning; }
    [[nodiscard]] lerp::kit::State<ThemeSnapshot> theme() const { return m_theme; }

    template <typename T>
    [[nodiscard]] Setting<T> setting(const QString& key, T fallback = T{}) {
        Setting<T> s(ctx(), key, std::move(fallback));
        m_settingSyncers.push_back(SettingSyncer{key, [s]() { s.syncFromHost(); }});
        return s;
    }

    template <typename T>
    [[nodiscard]] Persisted<T> persisted(const QString& key, T fallback = T{}) const {
        return Persisted<T>(ctx(), key, std::move(fallback));
    }

    template <typename T>
    [[nodiscard]] detail::CommandPollBuilder<T> pollCommand(QString program, QStringList args = {}) const {
        return lerp::shell::plugin::pollCommand<T>(ctx(), scope(), std::move(program), std::move(args));
    }

    template <typename T>
    [[nodiscard]] detail::CommandStreamBuilder<T> streamCommand(QString program, QStringList args = {}) const {
        return lerp::shell::plugin::streamCommand<T>(ctx(), scope(), std::move(program), std::move(args));
    }

    template <typename T>
    [[nodiscard]] detail::HttpPollBuilder<T> pollHttp(QString url) const {
        return lerp::shell::plugin::pollHttp<T>(ctx(), scope(), std::move(url));
    }

    template <typename T, typename S>
        requires lerp::kit::SignalOf<S, QString>
    [[nodiscard]] detail::HttpPollBuilder<T> pollHttp(S urlSig) const {
        return lerp::shell::plugin::pollHttp<T>(ctx(), scope(), std::move(urlSig));
    }

    template <typename T>
    [[nodiscard]] detail::FileWatchBuilder<T> watchFile(QString path) const {
        return lerp::shell::plugin::watchFile<T>(ctx(), scope(), std::move(path));
    }

    template <typename T, typename S>
        requires lerp::kit::SignalOf<S, QString>
    [[nodiscard]] detail::FileWatchBuilder<T> watchFile(S pathSig) const {
        return lerp::shell::plugin::watchFile<T>(ctx(), scope(), std::move(pathSig));
    }

    template <typename T>
    [[nodiscard]] detail::ProcPollBuilder<T> pollProcFile(QString path) const {
        return lerp::shell::plugin::pollProcFile<T>(ctx(), scope(), std::move(path));
    }

    [[nodiscard]] CommandTask makeCommandTask() const { return CommandTask(ctx(), scope()); }
    [[nodiscard]] Debouncer makeDebouncer() const { return Debouncer(ctx(), scope()); }

    template <typename S>
        requires lerp::kit::detail::AnySignal<S>
    [[nodiscard]] auto debounced(const S& signal, int delayMs) const {
        return lerp::shell::plugin::debounced(ctx(), scope(), signal, delayMs);
    }

    // Declarative surface binders
    void bindBarWidget(std::function<BarWidgetState()> fn) {
        bindSurface(m_barState, PluginChange::BarWidget, std::move(fn));
    }

    void onBarLeftClick(std::function<void(const SurfaceAnchor&)> fn) { m_barLeftClick = std::move(fn); }
    void onBarLeftClick(std::function<void()> fn) {
        m_barLeftClick = [f = std::move(fn)](const SurfaceAnchor&) { if (f) f(); };
    }
    void onBarRightClick(std::function<void(const SurfaceAnchor&)> fn) { m_barRightClick = std::move(fn); }
    void onBarRightClick(std::function<void()> fn) {
        m_barRightClick = [f = std::move(fn)](const SurfaceAnchor&) { if (f) f(); };
    }
    void onBarMiddleClick(std::function<void(const SurfaceAnchor&)> fn) { m_barMiddleClick = std::move(fn); }
    void onBarMiddleClick(std::function<void()> fn) {
        m_barMiddleClick = [f = std::move(fn)](const SurfaceAnchor&) { if (f) f(); };
    }

    void bindControlTile(std::function<ControlTileState()> fn) {
        bindSurface(m_controlTileState, PluginChange::ControlTile, std::move(fn));
    }

    void onControlTileToggle(std::function<void()> fn) { m_controlToggle = std::move(fn); }
    void onControlTileValue(std::function<void(double)> fn) { m_controlValue = std::move(fn); }

    void bindDockItem(std::function<DockItemState()> fn) {
        bindSurface(m_dockState, PluginChange::DockItem, std::move(fn));
    }
    void onDockClick(std::function<void()> fn) { m_dockClick = std::move(fn); }

    void bindMenu(std::function<QVector<PluginMenuItem>()> fn) {
        bindSurface(m_menuItems, PluginChange::Menu, std::move(fn));
    }
    void onMenuAction(QString id, std::function<void()> fn) { m_menuActions[std::move(id)] = std::move(fn); }
    void onMenuItem(std::function<bool(const QString&)> fn) { m_menuFallback = std::move(fn); }

    void bindServiceStatus(std::function<QJsonObject()> fn) {
        bindSurface(m_serviceStatus, PluginChange::Service, std::move(fn));
    }

    void addCommand(CommandSpec spec) {
        const std::size_t idx = m_commands.size();
        const bool hasWhen = static_cast<bool>(spec.when);
        m_commands.push_back(CommandEntry{std::move(spec), true});
        if (hasWhen && scope()) {
            auto initialized = std::make_shared<bool>(false);
            lerp::kit::effect(scope(), [this, idx, initialized]() {
                if (idx >= m_commands.size()) return;
                const bool vis = m_commands[idx].spec.when();
                if (!*initialized) {
                    *initialized = true;
                    m_commands[idx].visible = vis;
                    return;
                }
                if (vis != m_commands[idx].visible) {
                    m_commands[idx].visible = vis;
                    notifyChanged(PluginChange::Commands);
                }
            });
        }
    }

    void addSurfaceMethod(QString name,
                          std::function<QString(const QString& arg, QString* errorOut)> fn) {
        m_surfaceMethods[std::move(name)] = std::move(fn);
    }

    void bindPanel(std::function<QQuickItem*(QQuickItem*)> fn) { m_panelBuilder = std::move(fn); }
    void onPanelOpened(std::function<void(const QString&)> fn) { m_panelOpenHook = std::move(fn); }
    void onPanelClosed(std::function<void()> fn) { m_panelCloseHook = std::move(fn); }
    void bindOverlay(std::function<QQuickItem*(QQuickItem*)> fn) { m_overlayBuilder = std::move(fn); }

private:
    template <typename T>
    void bindSurface(T& slot, PluginChange flag, std::function<T()> fn) {
        if (!scope() || !fn) return;
        auto initialized = std::make_shared<bool>(false);
        lerp::kit::effect(scope(), [this, &slot, flag, f = std::move(fn), initialized]() {
            T next = f();
            if (!*initialized) {
                *initialized = true;
                slot = std::move(next);
                return;
            }
            if (next != slot) {
                slot = std::move(next);
                notifyChanged(flag);
            }
        });
    }

    struct SettingSyncer {
        QString key;
        std::function<void()> sync;
    };

    struct CommandEntry {
        CommandSpec spec;
        bool visible = true;
    };

    lerp::kit::State<bool> m_panelOpen{false};
    lerp::kit::State<bool> m_overlayOpen{false};
    lerp::kit::State<bool> m_serviceRunning{false};
    lerp::kit::State<ThemeSnapshot> m_theme{};

    std::vector<SettingSyncer> m_settingSyncers;
    std::vector<CommandEntry> m_commands;
    std::unordered_map<QString, std::function<QString(const QString&, QString*)>> m_surfaceMethods;
    std::unordered_map<QString, std::function<void()>> m_menuActions;

    BarWidgetState m_barState;
    DockItemState m_dockState;
    ControlTileState m_controlTileState;
    QVector<PluginMenuItem> m_menuItems;
    QJsonObject m_serviceStatus;

    std::function<QQuickItem*(QQuickItem*)> m_panelBuilder;
    std::function<QQuickItem*(QQuickItem*)> m_overlayBuilder;
    std::function<void(const SurfaceAnchor&)> m_barLeftClick;
    std::function<void(const SurfaceAnchor&)> m_barRightClick;
    std::function<void(const SurfaceAnchor&)> m_barMiddleClick;
    std::function<void()> m_controlToggle;
    std::function<void(double)> m_controlValue;
    std::function<void()> m_dockClick;
    std::function<bool(const QString&)> m_menuFallback;
    std::function<void(const QString&)> m_panelOpenHook;
    std::function<void()> m_panelCloseHook;
};

} // namespace lerp::shell::plugin

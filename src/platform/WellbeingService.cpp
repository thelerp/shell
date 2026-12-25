#include "platform/WellbeingService.hpp"

#include "platform/HyprClient.hpp"
#include "platform/IdleController.hpp"
#include "platform/NotifDaemon.hpp"
#include "platform/SessionLockMonitor.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>
#include <utility>

namespace lerp::shell {

namespace {

constexpr int kTickIntervalMs = 60'000;
constexpr int kEyesightBreakMinutes = 20;
constexpr int kMinMovementBreakMinutes = 15;
constexpr int kMaxMovementBreakMinutes = 120;
constexpr int kInvertClearResyncDelayMs = 250;

constexpr QByteArrayView kGrayscaleShaderSource =
    "#version 300 es\n"
    "precision mediump float;\n"
    "\n"
    "in vec2 v_texcoord;\n"
    "uniform sampler2D tex;\n"
    "out vec4 fragColor;\n"
    "\n"
    "// Wellbeing grayscale screen shader for Hyprland (decoration:screen_shader).\n"
    "void main() {\n"
    "    vec4 pixColor = texture(tex, v_texcoord);\n"
    "    float luma = dot(pixColor.rgb, vec3(0.2126, 0.7152, 0.0722));\n"
    "    fragColor = vec4(vec3(luma), pixColor.a);\n"
    "}\n";

QString luaEscapeString(const QString& input) {
    QString out;
    out.reserve(input.size() + 8);
    for (const QChar c : input) {
        if (c == u'\\') {
            out += QStringLiteral("\\\\");
        } else if (c == u'"') {
            out += QStringLiteral("\\\"");
        } else if (c == u'\n') {
            out += QStringLiteral("\\n");
        } else if (c == u'\r') {
            out += QStringLiteral("\\r");
        } else {
            out += c;
        }
    }
    return out;
}

} // namespace

WellbeingService::WellbeingService(IdleController* idle,
                                   SessionLockMonitor* sessionLock,
                                   NotifDaemon* notif,
                                   HyprClient* hypr,
                                   QObject* parent)
    : QObject(parent)
    , m_idle(idle)
    , m_sessionLock(sessionLock)
    , m_notif(notif)
    , m_hypr(hypr)
    , m_currentDate(QDate::currentDate()) {
    m_tickTimer.setInterval(kTickIntervalMs);
    m_tickTimer.setTimerType(Qt::VeryCoarseTimer);
    connect(&m_tickTimer, &QTimer::timeout, this, &WellbeingService::onTick);

    m_grayscaleResyncTimer.setSingleShot(true);
    m_grayscaleResyncTimer.setInterval(kInvertClearResyncDelayMs);
    connect(&m_grayscaleResyncTimer, &QTimer::timeout, this, [this]() {
        if (m_started) {
            syncGrayscale(/*forceApply=*/true);
        }
    });

    if (m_idle) {
        m_dpmsOff = m_idle->isDpmsOff();
        connect(m_idle, &IdleController::dpmsChanged, this, &WellbeingService::onDpmsChanged);
    }

    if (m_sessionLock) {
        m_sessionLocked = m_sessionLock->probeLockedNow();
        m_sleeping = m_sessionLock->isSleeping();
        connect(m_sessionLock, &SessionLockMonitor::lockedChanged,
                this, &WellbeingService::onLockedChanged);
        connect(m_sessionLock, &SessionLockMonitor::sleepingChanged,
                this, &WellbeingService::onSleepingChanged);
    }

    if (m_hypr) {
        connect(m_hypr, &HyprClient::connectedChanged, this, [this](bool connected) {
            if (connected && m_started && m_grayscaleApplied) {
                syncGrayscale(/*forceApply=*/true);
            }
        });
    }
}

WellbeingService::~WellbeingService() {
    stop();
}

void WellbeingService::start() {
    if (m_started) {
        return;
    }
    m_started = true;
    m_currentDate = QDate::currentDate();
    if (m_idle) {
        m_dpmsOff = m_idle->isDpmsOff();
    }
    if (m_sessionLock) {
        m_sessionLocked = m_sessionLock->probeLockedNow();
        m_sleeping = m_sessionLock->isSleeping();
    }

    loadState();
    evaluateScreenTimeLimit();
    updateTimerState();
}

void WellbeingService::stop() {
    if (!m_started) {
        return;
    }
    m_started = false;
    m_tickTimer.stop();
    m_grayscaleResyncTimer.stop();

    if (m_grayscaleApplied) {
        setGrayscaleShader(false, /*synchronous=*/true);
        m_grayscaleApplied = false;
    }
}

void WellbeingService::setConfig(const WellbeingConfig& config) {
    if (m_config == config) {
        return;
    }

    rolloverDateIfNeeded();

    const bool invertJustDisabled = m_config.a11yInvertActive && !config.a11yInvertActive;

    if (!config.breakEyesight) {
        m_eyesightMinutes = 0;
    }
    if (!config.breakMovement) {
        m_movementMinutes = 0;
    }

    m_config = config;

    if (m_started) {
        const bool deferGrayscale =
            invertJustDisabled && isLimitReached() && m_config.screenTimeGrayscale;
        if (deferGrayscale) {
            // Wait for lerp-apply.lua to clear a11y-invert*.glsl before applying grayscale
            // so we neither lose the race nor latch m_grayscaleApplied = true prematurely.
            m_grayscaleResyncTimer.start();
        } else if (m_config.a11yInvertActive || !m_config.screenTimeGrayscale || !isLimitReached()) {
            m_grayscaleResyncTimer.stop();
        }
        evaluateScreenTimeLimit(deferGrayscale);
        updateTimerState();
    }
}

void WellbeingService::setPlaySoundCallback(std::function<void()> callback) {
    m_playSound = std::move(callback);
}

bool WellbeingService::isAnyFeatureEnabled() const noexcept {
    return m_config.screenTimeLimitEnabled || m_config.breakEyesight || m_config.breakMovement;
}

bool WellbeingService::isLimitReached() const noexcept {
    if (!m_config.screenTimeLimitEnabled) {
        return false;
    }
    const int limitHours = std::max(1, m_config.screenTimeLimitHours);
    return m_activeMinutesToday >= (limitHours * 60);
}

void WellbeingService::updateTimerState() {
    const bool shouldRun = m_started && isAnyFeatureEnabled() && !isPaused();
    if (shouldRun) {
        if (!m_tickTimer.isActive()) {
            m_tickTimer.start();
        }
    } else if (m_tickTimer.isActive()) {
        m_tickTimer.stop();
    }
}

void WellbeingService::rolloverDateIfNeeded() {
    const QDate today = QDate::currentDate();
    if (today == m_currentDate) {
        return;
    }

    m_currentDate = today;
    m_activeMinutesToday = 0;
    m_eyesightMinutes = 0;
    m_movementMinutes = 0;
    m_limitNotifiedToday = false;

    saveState();
    emit activeMinutesChanged(m_activeMinutesToday);
    syncGrayscale();
}

void WellbeingService::onTick() {
    rolloverDateIfNeeded();

    if (m_sessionLock && m_sessionLock->probeLockedNow()) {
        m_sessionLock->refreshLockState();
        m_sessionLocked = true;
        updateTimerState();
        return;
    }

    if (!m_started || !isAnyFeatureEnabled() || isPaused()) {
        updateTimerState();
        return;
    }

    ++m_activeMinutesToday;
    saveState();
    emit activeMinutesChanged(m_activeMinutesToday);

    if (m_config.breakEyesight) {
        ++m_eyesightMinutes;
        if (m_eyesightMinutes >= kEyesightBreakMinutes) {
            m_eyesightMinutes = 0;
            sendNotification(QStringLiteral("preferences-desktop-display"),
                             QStringLiteral("Time for an eye break"),
                             QStringLiteral("Look at something 20 feet away for 20 seconds."));
        }
    }

    if (m_config.breakMovement) {
        ++m_movementMinutes;
        const int interval = std::clamp(m_config.breakMovementMins,
                                        kMinMovementBreakMinutes,
                                        kMaxMovementBreakMinutes);
        if (m_movementMinutes >= interval) {
            m_movementMinutes = 0;
            sendNotification(QStringLiteral("appointment-soon"),
                             QStringLiteral("Time for a movement break"),
                             QStringLiteral("Stand up and stretch for a minute."));
        }
    }

    evaluateScreenTimeLimit();
}

void WellbeingService::evaluateScreenTimeLimit(bool deferGrayscale) {
    const bool reached = isLimitReached();
    if (reached) {
        if (!m_limitNotifiedToday) {
            m_limitNotifiedToday = true;
            const int limitHours = std::max(1, m_config.screenTimeLimitHours);
            const QString body = (limitHours == 1)
                ? QStringLiteral("You have reached your daily limit of 1 hour.")
                : QStringLiteral("You have reached your daily limit of %1 hours.").arg(limitHours);
            sendNotification(QStringLiteral("clock"),
                             QStringLiteral("Daily screen time limit reached"),
                             body);
        }
    } else {
        m_limitNotifiedToday = false;
    }

    if (!deferGrayscale) {
        syncGrayscale();
    }
}

void WellbeingService::syncGrayscale(bool forceApply) {
    const bool wantGrayscale =
        m_started && isLimitReached() && m_config.screenTimeGrayscale && !m_config.a11yInvertActive;

    if (wantGrayscale) {
        if (!m_grayscaleApplied || forceApply) {
            if (ensureGrayscaleShaderFile()) {
                setGrayscaleShader(true, /*synchronous=*/false);
                m_grayscaleApplied = true;
            }
        }
    } else if (m_grayscaleApplied) {
        setGrayscaleShader(false, /*synchronous=*/false);
        m_grayscaleApplied = false;
    }
}

void WellbeingService::setGrayscaleShader(bool enable, bool synchronous) {
    if (!m_hypr) {
        return;
    }
    const QString shaderPath = grayscaleShaderPath();
    if (shaderPath.isEmpty()) {
        return;
    }
    const QString esc = luaEscapeString(shaderPath);

    QString luaExpr;
    if (enable) {
        // Apply grayscale ONLY if no user or accessibility shader is active.
        luaExpr = QStringLiteral(
                      "local cur = tostring(hl.get_config(\"decoration.screen_shader\") or \"\"); "
                      "if cur == \"\" or cur == \"[[EMPTY]]\" or cur == \"%1\" then "
                      "hl.config({ decoration = { screen_shader = \"%1\" } }) end")
                      .arg(esc);
    } else {
        // Clear ONLY if our own wellbeing grayscale shader is currently active.
        luaExpr = QStringLiteral(
                      "local cur = tostring(hl.get_config(\"decoration.screen_shader\") or \"\"); "
                      "if cur == \"%1\" then "
                      "hl.config({ decoration = { screen_shader = \"\" } }) end")
                      .arg(esc);
    }

    m_hypr->evalLua(luaExpr, synchronous);
}

void WellbeingService::sendNotification(const QString& icon,
                                        const QString& summary,
                                        const QString& body) {
    if (m_notif) {
        (void)m_notif->pushNotification(QStringLiteral("Wellbeing"),
                                        0,
                                        icon,
                                        summary,
                                        body,
                                        {},
                                        {{QStringLiteral("category"), QStringLiteral("device")}},
                                        8000);
    }
    if (m_config.breakSounds && m_playSound) {
        m_playSound();
    }
}

void WellbeingService::onDpmsChanged(bool off) {
    if (m_dpmsOff == off) {
        return;
    }
    m_dpmsOff = off;
    if (!off) {
        rolloverDateIfNeeded();
    }
    updateTimerState();
}

void WellbeingService::onLockedChanged(bool locked) {
    if (m_sessionLocked == locked) {
        return;
    }
    m_sessionLocked = locked;
    if (!locked) {
        rolloverDateIfNeeded();
    }
    updateTimerState();
}

void WellbeingService::onSleepingChanged(bool sleeping) {
    if (m_sleeping == sleeping) {
        return;
    }
    m_sleeping = sleeping;
    if (!sleeping) {
        rolloverDateIfNeeded();
    }
    updateTimerState();
}

void WellbeingService::loadState() {
    m_currentDate = QDate::currentDate();
    m_activeMinutesToday = 0;
    m_eyesightMinutes = 0;
    m_movementMinutes = 0;
    m_limitNotifiedToday = false;

    QFile f(stateFilePath());
    if (!f.open(QIODevice::ReadOnly)) {
        return;
    }

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.read(64 * 1024), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return;
    }

    const QJsonObject obj = doc.object();
    const QString savedDate = obj.value(QLatin1StringView("date")).toString();
    if (savedDate == m_currentDate.toString(Qt::ISODate)) {
        m_activeMinutesToday = std::max(0, obj.value(QLatin1StringView("activeMinutes")).toInt(0));
    }
}

void WellbeingService::saveState() const {
    const QString dirPath = stateDirPath();
    if (!QDir().mkpath(dirPath)) {
        return;
    }

    QJsonObject obj;
    obj.insert(QStringLiteral("date"), m_currentDate.toString(Qt::ISODate));
    obj.insert(QStringLiteral("activeMinutes"), m_activeMinutesToday);

    QSaveFile out(stateFilePath());
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return;
    }
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact) + '\n';
    if (out.write(bytes) != bytes.size()) {
        out.cancelWriting();
        return;
    }
    (void)out.commit();
}

bool WellbeingService::ensureGrayscaleShaderFile() const {
    const QString path = grayscaleShaderPath();
    const QFileInfo fi(path);
    if (fi.exists() && fi.isFile() && fi.size() > 0) {
        return true;
    }

    if (!QDir().mkpath(stateDirPath())) {
        return false;
    }

    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    if (out.write(kGrayscaleShaderSource.data(), kGrayscaleShaderSource.size())
        != kGrayscaleShaderSource.size()) {
        out.cancelWriting();
        return false;
    }
    return out.commit();
}

QString WellbeingService::stateDirPath() const {
    QString base = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (base.isEmpty() || !QDir::isAbsolutePath(base)) {
        base = QDir::homePath() + QStringLiteral("/.local/state");
    }
    return QDir::cleanPath(base) + QStringLiteral("/lerp");
}

QString WellbeingService::stateFilePath() const {
    return stateDirPath() + QStringLiteral("/wellbeing.json");
}

QString WellbeingService::grayscaleShaderPath() const {
    return stateDirPath() + QStringLiteral("/wellbeing-grayscale.glsl");
}

} // namespace lerp::shell

#include "platform/DesktopPolicyService.hpp"

#include "platform/HyprClient.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSaveFile>
#include <QThreadPool>
#include <QTimeZone>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>
#include <array>
#include <cmath>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace lerp::shell {

namespace {

constexpr int kNightTickIntervalMs = 60'000;
constexpr int kHousekeepingInitialDelayMs = 2 * 60 * 1000;
constexpr int kHousekeepingPeriodicIntervalMs = 6 * 60 * 60 * 1000;
constexpr qint64 kLayoutSwitchSuppressMs = 150;
constexpr int kMaxWalkDepth = 16;
constexpr qint64 kMaxTrashInfoBytes = 16 * 1024;
constexpr qint64 kMaxXbelBytes = 16 * 1024 * 1024;
constexpr double kTwoPi = 6.283185307179586476925286766559;

bool isSafeSinglePathComponent(const QString& name) {
    if (name.isEmpty() || name == QLatin1StringView(".") || name == QLatin1StringView("..")) {
        return false;
    }
    return !name.contains(u'/') && !name.contains(u'\\') && !name.contains(QChar(u'\0'));
}

bool lstatPath(const QString& path, struct stat* outSt) {
    const QByteArray encoded = QFile::encodeName(path);
    return !encoded.isEmpty() && ::lstat(encoded.constData(), outSt) == 0;
}

QDateTime parseIsoTimestampUtc(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    QDateTime dt = QDateTime::fromString(trimmed, Qt::ISODateWithMs);
    if (!dt.isValid()) {
        dt = QDateTime::fromString(trimmed, Qt::ISODate);
    }
    if (!dt.isValid()) {
        return {};
    }
    return dt.toUTC();
}

QDateTime parseTrashDeletionDateUtc(const QString& trashInfoPath) {
    QFile f(trashInfoPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    const QByteArray data = f.read(kMaxTrashInfoBytes);
    bool inTrashInfoSection = false;
    for (const QByteArray& rawLine : data.split('\n')) {
        const QString line = QString::fromUtf8(rawLine).trimmed();
        if (line.isEmpty() || line.startsWith(u'#')) {
            continue;
        }
        if (line.startsWith(u'[') && line.endsWith(u']')) {
            inTrashInfoSection = (line == QLatin1StringView("[Trash Info]"));
            continue;
        }
        if (!inTrashInfoSection) {
            continue;
        }
        constexpr QLatin1StringView kPrefix{"DeletionDate="};
        if (line.startsWith(kPrefix)) {
            return parseIsoTimestampUtc(line.mid(kPrefix.size()));
        }
    }
    return {};
}

// Removes a regular directory tree safely without ever following symlinks.
// Returns true if the target directory was completely removed.
bool removeDirTreeNoFollow(const QString& dirPath, int depth = 0) {
    if (depth > kMaxWalkDepth) {
        return false;
    }
    struct stat st{};
    if (!lstatPath(dirPath, &st)) {
        return true;
    }
    if (S_ISLNK(st.st_mode)) {
        return false;
    }
    if (!S_ISDIR(st.st_mode)) {
        return QFile::remove(dirPath);
    }

    QDir dir(dirPath);
    const QStringList entries = dir.entryList(
        QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    bool allRemoved = true;
    for (const QString& entry : entries) {
        if (!isSafeSinglePathComponent(entry)) {
            allRemoved = false;
            continue;
        }
        const QString child = dirPath + u'/' + entry;
        struct stat childSt{};
        if (!lstatPath(child, &childSt)) {
            continue;
        }
        if (S_ISLNK(childSt.st_mode)) {
            // Remove the symlink itself without following it so trashed directories with symlinks empty cleanly.
            if (!QFile::remove(child)) {
                allRemoved = false;
            }
            continue;
        }
        if (S_ISDIR(childSt.st_mode)) {
            if (!removeDirTreeNoFollow(child, depth + 1)) {
                allRemoved = false;
            }
        } else {
            if (!QFile::remove(child)) {
                allRemoved = false;
            }
        }
    }
    if (!allRemoved) {
        return false;
    }
    return QDir().rmdir(dirPath);
}

QString resolveXdgDir(const char* envVar, const QString& fallbackSuffix) {
    const QString env = qEnvironmentVariable(envVar).trimmed();
    if (!env.isEmpty() && QDir::isAbsolutePath(env)) {
        return QDir::cleanPath(env);
    }
    return QDir::cleanPath(QDir::homePath() + fallbackSuffix);
}

void pruneXbelFileOnDisk(const QString& xbelPath, const QDateTime& cutoffUtc, bool clearAll) {
    struct stat st{};
    if (!lstatPath(xbelPath, &st) || !S_ISREG(st.st_mode) || st.st_size > kMaxXbelBytes) {
        return;
    }
    QFile in(xbelPath);
    if (!in.open(QIODevice::ReadOnly)) {
        return;
    }
    const QByteArray original = in.read(kMaxXbelBytes);
    in.close();
    if (original.trimmed().isEmpty()) {
        return;
    }

    const QByteArray pruned = DesktopPolicyService::pruneRecentXbel(original, cutoffUtc, clearAll);
    if (pruned == original || pruned.isEmpty()) {
        return;
    }

    QSaveFile out(xbelPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return;
    }
    if (out.write(pruned) != pruned.size()) {
        out.cancelWriting();
        return;
    }
    (void)out.commit();
}

qsizetype xkbCodeMatchLength(const QString& codeLower, const QString& nameLower) {
    if (codeLower.isEmpty() || nameLower.isEmpty()) {
        return 0;
    }

    qsizetype best = 0;

    // Match parenthetical country/layout code such as "english (us)" -> "(us)".
    const QString parenCode = QString(u'(' + codeLower + u')');
    if (nameLower.contains(parenCode)) {
        best = std::max(best, parenCode.size());
    }

    // Common XKB layout code -> XKB human description prefixes.
    static constexpr std::array<std::pair<QLatin1StringView, QLatin1StringView>, 30> kLayoutPrefixes{{
        {QLatin1StringView("us"), QLatin1StringView("english (us)")},
        {QLatin1StringView("gb"), QLatin1StringView("english (uk)")},
        {QLatin1StringView("uk"), QLatin1StringView("english (uk)")},
        {QLatin1StringView("de"), QLatin1StringView("german")},
        {QLatin1StringView("fr"), QLatin1StringView("french")},
        {QLatin1StringView("es"), QLatin1StringView("spanish")},
        {QLatin1StringView("it"), QLatin1StringView("italian")},
        {QLatin1StringView("pt"), QLatin1StringView("portuguese")},
        {QLatin1StringView("br"), QLatin1StringView("portuguese (brazil)")},
        {QLatin1StringView("ru"), QLatin1StringView("russian")},
        {QLatin1StringView("ua"), QLatin1StringView("ukrainian")},
        {QLatin1StringView("pl"), QLatin1StringView("polish")},
        {QLatin1StringView("jp"), QLatin1StringView("japanese")},
        {QLatin1StringView("kr"), QLatin1StringView("korean")},
        {QLatin1StringView("cn"), QLatin1StringView("chinese")},
        {QLatin1StringView("se"), QLatin1StringView("swedish")},
        {QLatin1StringView("no"), QLatin1StringView("norwegian")},
        {QLatin1StringView("dk"), QLatin1StringView("danish")},
        {QLatin1StringView("fi"), QLatin1StringView("finnish")},
        {QLatin1StringView("nl"), QLatin1StringView("dutch")},
        {QLatin1StringView("cz"), QLatin1StringView("czech")},
        {QLatin1StringView("sk"), QLatin1StringView("slovak")},
        {QLatin1StringView("tr"), QLatin1StringView("turkish")},
        {QLatin1StringView("il"), QLatin1StringView("hebrew")},
        {QLatin1StringView("ara"), QLatin1StringView("arabic")},
        {QLatin1StringView("gr"), QLatin1StringView("greek")},
        {QLatin1StringView("hu"), QLatin1StringView("hungarian")},
        {QLatin1StringView("ro"), QLatin1StringView("romanian")},
        {QLatin1StringView("bg"), QLatin1StringView("bulgarian")},
        {QLatin1StringView("latam"), QLatin1StringView("spanish (latin american)")},
    }};

    for (const auto& [code, prefix] : kLayoutPrefixes) {
        if (codeLower == code && nameLower.startsWith(prefix)) {
            best = std::max(best, prefix.size());
        }
    }
    return best;
}

} // namespace

// PerWindowLayoutTracker

void PerWindowLayoutTracker::setCurrentLayout(int layoutIdx) noexcept {
    if (layoutIdx >= 0) {
        m_currentLayout = layoutIdx;
    }
}

std::optional<int> PerWindowLayoutTracker::savedLayout(const QString& addr) const {
    const auto it = m_entries.find(addr);
    if (it == m_entries.end()) {
        return std::nullopt;
    }
    return it->second.first;
}

void PerWindowLayoutTracker::recordWindowLayout(const QString& addr, int layoutIdx) {
    if (layoutIdx < 0) {
        return;
    }
    m_currentLayout = layoutIdx;
    if (!addr.isEmpty()) {
        touchOrInsert(addr, layoutIdx);
    }
}

std::optional<int> PerWindowLayoutTracker::onWindowFocused(const QString& addr) {
    m_activeWindow = addr;
    if (addr.isEmpty()) {
        return std::nullopt;
    }
    const auto it = m_entries.find(addr);
    if (it != m_entries.end()) {
        m_lru.splice(m_lru.begin(), m_lru, it->second.second);
        const int saved = it->second.first;
        if (saved != m_currentLayout) {
            m_currentLayout = saved;
            return saved;
        }
        return std::nullopt;
    }

    touchOrInsert(addr, m_currentLayout);
    return std::nullopt;
}

void PerWindowLayoutTracker::onWindowClosed(const QString& addr) {
    if (addr.isEmpty()) {
        return;
    }
    const auto it = m_entries.find(addr);
    if (it != m_entries.end()) {
        m_lru.erase(it->second.second);
        m_entries.erase(it);
    }
    if (m_activeWindow == addr) {
        m_activeWindow.clear();
    }
}

void PerWindowLayoutTracker::clear() {
    m_entries.clear();
    m_lru.clear();
    m_activeWindow.clear();
}

void PerWindowLayoutTracker::touchOrInsert(const QString& addr, int layoutIdx) {
    const auto it = m_entries.find(addr);
    if (it != m_entries.end()) {
        it->second.first = layoutIdx;
        m_lru.splice(m_lru.begin(), m_lru, it->second.second);
        return;
    }
    while (m_entries.size() >= kMaxTrackedWindows && !m_lru.empty()) {
        const QString oldest = m_lru.back();
        m_lru.pop_back();
        m_entries.erase(oldest);
    }
    m_lru.push_front(addr);
    m_entries.emplace(addr, std::make_pair(layoutIdx, m_lru.begin()));
}

// DesktopPolicyService

DesktopPolicyService::DesktopPolicyService(HyprClient* hypr, QObject* parent)
    : QObject(parent)
    , m_hypr(hypr)
    , m_housekeepingInFlight(std::make_shared<std::atomic<bool>>(false)) {
    m_monoClock.start();

    m_nightTimer.setInterval(kNightTickIntervalMs);
    m_nightTimer.setTimerType(Qt::VeryCoarseTimer);
    connect(&m_nightTimer, &QTimer::timeout, this, &DesktopPolicyService::onNightTick);

    m_housekeepingInitTimer.setSingleShot(true);
    m_housekeepingInitTimer.setInterval(kHousekeepingInitialDelayMs);
    m_housekeepingInitTimer.setTimerType(Qt::VeryCoarseTimer);
    connect(&m_housekeepingInitTimer, &QTimer::timeout, this, [this]() {
        onHousekeepingTick();
        if (m_started && isHousekeepingActive() && !m_housekeepingPeriodicTimer.isActive()) {
            m_housekeepingPeriodicTimer.start();
        }
    });

    m_housekeepingPeriodicTimer.setInterval(kHousekeepingPeriodicIntervalMs);
    m_housekeepingPeriodicTimer.setTimerType(Qt::VeryCoarseTimer);
    connect(&m_housekeepingPeriodicTimer, &QTimer::timeout,
            this, &DesktopPolicyService::onHousekeepingTick);

    if (m_hypr) {
        connect(m_hypr, &HyprClient::activeWindowAddressChanged,
                this, &DesktopPolicyService::onActiveWindowAddressChanged);
        connect(m_hypr, &HyprClient::windowClosed,
                this, &DesktopPolicyService::onWindowClosed);
        connect(m_hypr, &HyprClient::activeLayoutChanged,
                this, &DesktopPolicyService::onActiveLayoutChanged);
    }
}

DesktopPolicyService::~DesktopPolicyService() {
    stop();
}

void DesktopPolicyService::start() {
    if (m_started) {
        return;
    }
    m_started = true;
    m_configuredLayouts = parseConfiguredLayouts(m_config.kbLayout);
    if (m_hypr) {
        m_layoutTracker.setCurrentLayout(m_hypr->activeLayoutIndex());
        const QString activeAddr = m_hypr->activeWindow().address;
        if (m_config.kbSwitchPerWindow && !activeAddr.isEmpty()) {
            (void)m_layoutTracker.onWindowFocused(activeAddr);
        }
    }

    syncNightScheduler(/*resetState=*/true);
    syncHousekeepingScheduler();
}

void DesktopPolicyService::stop() {
    if (!m_started) {
        return;
    }
    m_started = false;
    m_nightTimer.stop();
    m_housekeepingInitTimer.stop();
    m_housekeepingPeriodicTimer.stop();
    m_lastScheduledNightState.reset();
    m_layoutTracker.clear();
    m_learnedLayoutIndices.clear();
}

void DesktopPolicyService::setConfig(const DesktopPolicyConfig& config) {
    if (m_config == config) {
        return;
    }

    const bool nightChanged = (m_config.nightSchedule != config.nightSchedule)
        || (m_config.nightStartHour != config.nightStartHour)
        || (m_config.nightEndHour != config.nightEndHour);
    const bool kbLayoutChanged = (m_config.kbLayout != config.kbLayout);
    const bool kbSwitchChanged = (m_config.kbSwitchPerWindow != config.kbSwitchPerWindow);

    m_config = config;

    if (kbLayoutChanged) {
        m_configuredLayouts = parseConfiguredLayouts(m_config.kbLayout);
        m_learnedLayoutIndices.clear();
        m_layoutTracker.clear();
    }
    if (kbSwitchChanged) {
        if (!m_config.kbSwitchPerWindow) {
            m_layoutTracker.clear();
            m_learnedLayoutIndices.clear();
        } else if (m_hypr) {
            m_layoutTracker.setCurrentLayout(m_hypr->activeLayoutIndex());
            const QString activeAddr = m_hypr->activeWindow().address;
            if (!activeAddr.isEmpty()) {
                (void)m_layoutTracker.onWindowFocused(activeAddr);
            }
        }
    }

    if (m_started) {
        if (nightChanged) {
            syncNightScheduler(/*resetState=*/true);
        }
        syncHousekeepingScheduler();
    }
}

void DesktopPolicyService::setNightLightCallback(std::function<void(bool enabled)> callback) {
    m_nightLightCallback = std::move(callback);
}

bool DesktopPolicyService::isNightScheduleActive() const noexcept {
    const QString mode = m_config.nightSchedule.trimmed().toLower();
    return mode == QLatin1StringView("custom") || mode == QLatin1StringView("sunset");
}

bool DesktopPolicyService::isHousekeepingActive() const noexcept {
    const bool pruneHistory = !m_config.fileHistoryEnabled || m_config.fileHistoryDays > 0;
    return pruneHistory || m_config.autoEmptyTrash || m_config.autoDeleteTemp;
}

void DesktopPolicyService::syncNightScheduler(bool resetState) {
    if (!m_started || !isNightScheduleActive()) {
        m_nightTimer.stop();
        m_lastScheduledNightState.reset();
        return;
    }

    if (resetState) {
        m_lastScheduledNightState.reset();
    }
    evaluateNightLightAt(QDateTime::currentDateTime());
    if (!m_nightTimer.isActive()) {
        m_nightTimer.start();
    }
}

void DesktopPolicyService::evaluateNightLightAt(const QDateTime& localNow) {
    if (!isNightScheduleActive() || !localNow.isValid()) {
        return;
    }
    const QTime t = localNow.time();
    const int minuteOfDay = t.hour() * 60 + t.minute();
    const int dayOfYear = localNow.date().dayOfYear();

    const bool shouldBeOn = isInsideNightWindow(
        minuteOfDay, m_config.nightSchedule, m_config.nightStartHour, m_config.nightEndHour, dayOfYear);

    if (!m_lastScheduledNightState.has_value() || *m_lastScheduledNightState != shouldBeOn) {
        m_lastScheduledNightState = shouldBeOn;
        if (m_nightLightCallback) {
            m_nightLightCallback(shouldBeOn);
        }
    }
}

void DesktopPolicyService::onNightTick() {
    if (!m_started || !isNightScheduleActive()) {
        m_nightTimer.stop();
        return;
    }
    evaluateNightLightAt(QDateTime::currentDateTime());
}

void DesktopPolicyService::syncHousekeepingScheduler() {
    if (!m_started || !isHousekeepingActive()) {
        m_housekeepingInitTimer.stop();
        m_housekeepingPeriodicTimer.stop();
        return;
    }

    if (!m_housekeepingInitTimer.isActive() && !m_housekeepingPeriodicTimer.isActive()) {
        m_housekeepingInitTimer.start();
    }
}

void DesktopPolicyService::onHousekeepingTick() {
    if (!m_started || !isHousekeepingActive()) {
        m_housekeepingInitTimer.stop();
        m_housekeepingPeriodicTimer.stop();
        return;
    }
    runHousekeepingAsync();
}

void DesktopPolicyService::runHousekeepingAsync() {
    bool expected = false;
    if (!m_housekeepingInFlight->compare_exchange_strong(expected, true)) {
        return;
    }

    const DesktopPolicyConfig snapshot = m_config;
    const QString dataHome = resolveXdgDir("XDG_DATA_HOME", QStringLiteral("/.local/share"));
    const QString cacheHome = resolveXdgDir("XDG_CACHE_HOME", QStringLiteral("/.cache"));
    const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
    auto inFlight = m_housekeepingInFlight;

    QThreadPool::globalInstance()->start([snapshot, dataHome, cacheHome, nowUtc, inFlight = std::move(inFlight)]() {
        struct ReleaseGuard {
            std::shared_ptr<std::atomic<bool>> flag;
            ~ReleaseGuard() { flag->store(false); }
        } guard{inFlight};

        if (!snapshot.fileHistoryEnabled) {
            pruneXbelFileOnDisk(dataHome + QStringLiteral("/recently-used.xbel"), nowUtc, /*clearAll=*/true);
        } else if (snapshot.fileHistoryDays > 0) {
            const QDateTime cutoff = nowUtc.addDays(-snapshot.fileHistoryDays);
            pruneXbelFileOnDisk(dataHome + QStringLiteral("/recently-used.xbel"), cutoff, /*clearAll=*/false);
        }

        const int deleteDays = std::max(1, snapshot.autoDeleteDays);
        const QDateTime deleteCutoff = nowUtc.addDays(-deleteDays);

        if (snapshot.autoEmptyTrash) {
            (void)pruneOldTrashEntries(dataHome + QStringLiteral("/Trash"), deleteCutoff);
        }

        if (snapshot.autoDeleteTemp) {
            (void)pruneOldFilesInDir(cacheHome + QStringLiteral("/thumbnails"), deleteCutoff);
            (void)pruneOldFilesInDir(cacheHome + QStringLiteral("/lerp/tmp"), deleteCutoff);
        }
    });
}

void DesktopPolicyService::onActiveWindowAddressChanged(const QString& address) {
    if (!m_started || !m_config.kbSwitchPerWindow || !m_hypr) {
        return;
    }
    if (!m_configuredLayouts.isEmpty() && m_configuredLayouts.size() <= 1) {
        return;
    }

    const std::optional<int> targetIdx = m_layoutTracker.onWindowFocused(address);
    if (!targetIdx.has_value()) {
        return;
    }

    m_suppressLayoutRecordUntilMs = m_monoClock.elapsed() + kLayoutSwitchSuppressMs;
    const QString device = m_hypr->mainKeyboardName().isEmpty()
        ? QStringLiteral("current")
        : m_hypr->mainKeyboardName();
    m_hypr->switchXkbLayout(device, QString::number(*targetIdx));
}

void DesktopPolicyService::onWindowClosed(const QString& address) {
    if (!m_started || !m_config.kbSwitchPerWindow) {
        return;
    }
    m_layoutTracker.onWindowClosed(address);
}

void DesktopPolicyService::onActiveLayoutChanged(const QString& keyboardName, const QString& layoutName) {
    if (!m_started || !m_config.kbSwitchPerWindow) {
        return;
    }
    if (m_monoClock.elapsed() < m_suppressLayoutRecordUntilMs) {
        return;
    }
    if (m_hypr && !m_hypr->mainKeyboardName().isEmpty() && !keyboardName.isEmpty()
        && keyboardName != m_hypr->mainKeyboardName()) {
        return;
    }

    int idx = resolveLayoutIndex(layoutName, m_configuredLayouts);
    if (idx < 0) {
        const auto learned = m_learnedLayoutIndices.constFind(layoutName);
        if (learned != m_learnedLayoutIndices.constEnd()) {
            idx = learned.value();
        }
    }

    const QString activeAddr = !m_layoutTracker.activeWindow().isEmpty()
        ? m_layoutTracker.activeWindow()
        : (m_hypr ? m_hypr->activeWindow().address : QString());

    if (idx >= 0) {
        m_layoutTracker.recordWindowLayout(activeAddr, idx);
    } else {
        queryDeviceLayoutIndexAsync(keyboardName, layoutName, activeAddr);
    }
}

void DesktopPolicyService::queryDeviceLayoutIndexAsync(const QString& keyboardName,
                                                       const QString& layoutName,
                                                       const QString& activeWindowAddr) {
    if (!m_hypr || layoutName.isEmpty()) {
        return;
    }
    QPointer<DesktopPolicyService> self(this);
    m_hypr->requestJsonAsync(
        QStringLiteral("j/devices"),
        [self, keyboardName, layoutName, activeWindowAddr](QJsonDocument doc, bool ok) {
            DesktopPolicyService* svc = self.data();
            if (!svc || !ok || !doc.isObject() || !svc->m_started || !svc->m_config.kbSwitchPerWindow) {
                return;
            }
            const QJsonArray keyboards = doc.object().value(QLatin1StringView("keyboards")).toArray();
            int resolved = -1;
            for (const QJsonValue& val : keyboards) {
                const QJsonObject kb = val.toObject();
                const QString name = kb.value(QLatin1StringView("name")).toString();
                const QString activeKm = kb.value(QLatin1StringView("active_keymap")).toString();
                if ((!keyboardName.isEmpty() && name == keyboardName)
                    || kb.value(QLatin1StringView("main")).toBool()) {
                    if (activeKm == layoutName) {
                        resolved = kb.value(QLatin1StringView("active_layout_index")).toInt(-1);
                        break;
                    }
                }
            }
            if (resolved >= 0) {
                svc->m_learnedLayoutIndices.insert(layoutName, resolved);
                if (svc->m_monoClock.elapsed() >= svc->m_suppressLayoutRecordUntilMs) {
                    svc->m_layoutTracker.recordWindowLayout(activeWindowAddr, resolved);
                }
            }
        });
}

QStringList DesktopPolicyService::parseConfiguredLayouts(const QString& kbLayout) {
    QStringList out;
    for (const QString& part : kbLayout.split(u',', Qt::SkipEmptyParts)) {
        const QString trimmed = part.trimmed();
        if (!trimmed.isEmpty()) {
            out.push_back(trimmed);
        }
    }
    return out;
}

bool DesktopPolicyService::isInsideNightWindow(int currentMinuteOfDay,
                                               const QString& schedule,
                                               int startHour,
                                               int endHour,
                                               int dayOfYear) {
    const QString mode = schedule.trimmed().toLower();
    if (mode == QLatin1StringView("manual")) {
        return false;
    }

    const int minute = ((currentMinuteOfDay % 1440) + 1440) % 1440;

    if (mode == QLatin1StringView("custom")) {
        const int sHour = std::clamp(startHour, 0, 23);
        const int eHour = std::clamp(endHour, 0, 23);
        if (sHour == eHour) {
            return false;
        }
        const int startMin = sHour * 60;
        const int endMin = eHour * 60;
        if (startMin < endMin) {
            return minute >= startMin && minute < endMin;
        }
        // Midnight wrap (e.g., 21:00 -> 07:00)
        return minute >= startMin || minute < endMin;
    }

    if (mode == QLatin1StringView("sunset")) {
        // Smooth cosine seasonal twilight model (zero network/GPS dependency):
        // Summer solstice (~day 172): sunset ~20:30 (1230m), sunrise ~05:30 (330m).
        // Winter solstice (~day 355): sunset ~17:30 (1050m), sunrise ~07:30 (450m).
        const int day = std::clamp(dayOfYear, 1, 366);
        const double season = std::cos(kTwoPi * static_cast<double>(day - 172) / 365.0);
        const double summerFactor = 0.5 * (season + 1.0);
        const int sunsetMin = static_cast<int>(std::lround(1050.0 + summerFactor * 180.0));
        const int sunriseMin = static_cast<int>(std::lround(450.0 - summerFactor * 120.0));
        return minute >= sunsetMin || minute < sunriseMin;
    }

    return false;
}

QByteArray DesktopPolicyService::pruneRecentXbel(const QByteArray& xml,
                                                 const QDateTime& cutoffUtc,
                                                 bool clearAll) {
    if (xml.trimmed().isEmpty()) {
        return xml;
    }
    if (!clearAll && !cutoffUtc.isValid()) {
        return xml;
    }

    QXmlStreamReader reader(xml);
    reader.setNamespaceProcessing(false);

    QByteArray out;
    out.reserve(xml.size());
    QXmlStreamWriter writer(&out);
    writer.setAutoFormatting(true);
    writer.setAutoFormattingIndent(2);
    bool droppedAny = false;

    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        switch (token) {
        case QXmlStreamReader::StartDocument: {
            const QString ver = reader.documentVersion().toString();
            writer.writeStartDocument(ver.isEmpty() ? QStringLiteral("1.0") : ver);
            break;
        }
        case QXmlStreamReader::EndDocument:
            writer.writeEndDocument();
            break;
        case QXmlStreamReader::DTD:
            writer.writeDTD(reader.text().toString());
            break;
        case QXmlStreamReader::StartElement: {
            const QString elemName = reader.qualifiedName().toString();
            if (elemName == QLatin1StringView("bookmark")) {
                bool drop = clearAll;
                if (!drop) {
                    const QXmlStreamAttributes attrs = reader.attributes();
                    QDateTime newestTs;
                    for (const QLatin1StringView attrName :
                         {QLatin1StringView("modified"),
                          QLatin1StringView("visited"),
                          QLatin1StringView("added")}) {
                        if (attrs.hasAttribute(attrName)) {
                            const QDateTime parsed = parseIsoTimestampUtc(attrs.value(attrName).toString());
                            if (parsed.isValid() && (!newestTs.isValid() || parsed > newestTs)) {
                                newestTs = parsed;
                            }
                        }
                    }
                    if (newestTs.isValid() && newestTs < cutoffUtc) {
                        drop = true;
                    }
                }
                if (drop) {
                    droppedAny = true;
                    reader.skipCurrentElement();
                    break;
                }
            }
            writer.writeStartElement(elemName);
            for (const QXmlStreamAttribute& attr : reader.attributes()) {
                writer.writeAttribute(attr.qualifiedName().toString(), attr.value().toString());
            }
            break;
        }
        case QXmlStreamReader::EndElement:
            writer.writeEndElement();
            break;
        case QXmlStreamReader::Characters:
            if (reader.isCDATA()) {
                writer.writeCDATA(reader.text().toString());
            } else if (!reader.isWhitespace()) {
                writer.writeCharacters(reader.text().toString());
            }
            break;
        case QXmlStreamReader::Comment:
            writer.writeComment(reader.text().toString());
            break;
        case QXmlStreamReader::ProcessingInstruction:
            writer.writeProcessingInstruction(reader.processingInstructionTarget().toString(),
                                              reader.processingInstructionData().toString());
            break;
        case QXmlStreamReader::EntityReference:
            writer.writeEntityReference(reader.name().toString());
            break;
        case QXmlStreamReader::Invalid:
        case QXmlStreamReader::NoToken:
            break;
        }
    }

    if (reader.hasError() || !droppedAny) {
        return xml;
    }
    return out;
}

int DesktopPolicyService::pruneOldTrashEntries(const QString& trashDir,
                                               const QDateTime& cutoffUtc) {
    if (trashDir.isEmpty() || !cutoffUtc.isValid()) {
        return 0;
    }

    struct stat rootSt{};
    if (!lstatPath(trashDir, &rootSt) || S_ISLNK(rootSt.st_mode) || !S_ISDIR(rootSt.st_mode)) {
        return 0;
    }
    const QString canonicalTrash = QFileInfo(trashDir).canonicalFilePath();
    if (canonicalTrash.isEmpty()) {
        return 0;
    }

    const QString infoDirPath = canonicalTrash + QStringLiteral("/info");
    const QString filesDirPath = canonicalTrash + QStringLiteral("/files");
    struct stat infoSt{};
    struct stat filesSt{};
    if (!lstatPath(infoDirPath, &infoSt) || S_ISLNK(infoSt.st_mode) || !S_ISDIR(infoSt.st_mode)) {
        return 0;
    }
    if (!lstatPath(filesDirPath, &filesSt) || S_ISLNK(filesSt.st_mode) || !S_ISDIR(filesSt.st_mode)) {
        return 0;
    }

    const QString canonicalFilesPrefix = filesDirPath + u'/';
    QDir infoDir(infoDirPath);
    const QStringList infoNames = infoDir.entryList(
        QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot | QDir::NoSymLinks);

    int removedCount = 0;
    constexpr QLatin1StringView kSuffix{".trashinfo"};

    for (const QString& infoName : infoNames) {
        if (!infoName.endsWith(kSuffix) || !isSafeSinglePathComponent(infoName)) {
            continue;
        }
        const QString entryName = infoName.chopped(kSuffix.size());
        if (!isSafeSinglePathComponent(entryName)) {
            continue;
        }

        const QString infoPath = infoDirPath + u'/' + infoName;
        struct stat entryInfoSt{};
        if (!lstatPath(infoPath, &entryInfoSt) || S_ISLNK(entryInfoSt.st_mode) || !S_ISREG(entryInfoSt.st_mode)) {
            continue;
        }

        const QString targetPath = filesDirPath + u'/' + entryName;
        struct stat targetSt{};
        const bool targetExists = lstatPath(targetPath, &targetSt);
        if (targetExists) {
            if (S_ISLNK(targetSt.st_mode)) {
                // Reject symlinks: never follow or delete symlink targets outside trashDir.
                continue;
            }
            const QString canonicalTarget = QFileInfo(targetPath).canonicalFilePath();
            if (canonicalTarget.isEmpty() || !canonicalTarget.startsWith(canonicalFilesPrefix)) {
                continue;
            }
        }

        QDateTime entryTsUtc = parseTrashDeletionDateUtc(infoPath);
        if (!entryTsUtc.isValid()) {
            if (targetExists) {
                entryTsUtc = QDateTime::fromSecsSinceEpoch(targetSt.st_mtim.tv_sec, QTimeZone::utc());
            } else {
                entryTsUtc = QDateTime::fromSecsSinceEpoch(entryInfoSt.st_mtim.tv_sec, QTimeZone::utc());
            }
        }
        if (!entryTsUtc.isValid() || entryTsUtc >= cutoffUtc) {
            continue;
        }

        bool payloadRemoved = true;
        if (targetExists) {
            if (S_ISDIR(targetSt.st_mode)) {
                payloadRemoved = removeDirTreeNoFollow(targetPath);
            } else {
                payloadRemoved = QFile::remove(targetPath);
            }
        }
        if (payloadRemoved && QFile::remove(infoPath)) {
            ++removedCount;
        }
    }

    return removedCount;
}

int DesktopPolicyService::pruneOldFilesInDir(const QString& dir, const QDateTime& cutoffUtc) {
    if (dir.isEmpty() || !cutoffUtc.isValid()) {
        return 0;
    }

    struct stat rootSt{};
    if (!lstatPath(dir, &rootSt) || S_ISLNK(rootSt.st_mode) || !S_ISDIR(rootSt.st_mode)) {
        return 0;
    }
    if (rootSt.st_uid != ::geteuid()) {
        return 0;
    }

    const QString canonicalRoot = QFileInfo(dir).canonicalFilePath();
    if (canonicalRoot.isEmpty()) {
        return 0;
    }

    struct WalkItem {
        QString path;
        int depth = 0;
    };
    std::vector<WalkItem> stack;
    stack.push_back({canonicalRoot, 0});

    int removedCount = 0;
    while (!stack.empty()) {
        const WalkItem cur = std::move(stack.back());
        stack.pop_back();
        if (cur.depth > kMaxWalkDepth) {
            continue;
        }

        QDir qdir(cur.path);
        const QStringList entries = qdir.entryList(
            QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const QString& entry : entries) {
            if (!isSafeSinglePathComponent(entry)) {
                continue;
            }
            const QString childPath = cur.path + u'/' + entry;
            struct stat childSt{};
            if (!lstatPath(childPath, &childSt) || S_ISLNK(childSt.st_mode)) {
                continue;
            }
            if (S_ISDIR(childSt.st_mode)) {
                if (childSt.st_uid == ::geteuid()) {
                    stack.push_back({childPath, cur.depth + 1});
                }
                continue;
            }
            if (S_ISREG(childSt.st_mode)) {
                const QDateTime mtimeUtc =
                    QDateTime::fromSecsSinceEpoch(childSt.st_mtim.tv_sec, QTimeZone::utc());
                if (mtimeUtc.isValid() && mtimeUtc < cutoffUtc) {
                    if (QFile::remove(childPath)) {
                        ++removedCount;
                    }
                }
            }
        }
    }

    return removedCount;
}

int DesktopPolicyService::resolveLayoutIndex(const QString& layoutName,
                                             const QStringList& configuredLayouts) {
    const QString nameLower = layoutName.trimmed().toLower();
    if (nameLower.isEmpty() || configuredLayouts.isEmpty()) {
        return -1;
    }

    // Pass 1: exact match against configured layout codes/names (ambiguous duplicates -> -1).
    int exactIdx = -1;
    for (int i = 0; i < configuredLayouts.size(); ++i) {
        if (configuredLayouts[i].trimmed().toLower() == nameLower) {
            if (exactIdx >= 0) {
                return -1;
            }
            exactIdx = i;
        }
    }
    if (exactIdx >= 0) {
        return exactIdx;
    }

    // Pass 2: longest XKB code/prefix match (e.g., "br" -> "portuguese (brazil)" beats "pt" -> "portuguese").
    // Ties or duplicate base codes (e.g., "de,de") return -1 so queryDeviceLayoutIndexAsync() resolves the exact index.
    int bestIdx = -1;
    qsizetype bestLen = 0;
    bool tied = false;
    for (int i = 0; i < configuredLayouts.size(); ++i) {
        const QString codeLower = configuredLayouts[i].trimmed().toLower();
        const qsizetype len = xkbCodeMatchLength(codeLower, nameLower);
        if (len <= 0) {
            continue;
        }
        if (len > bestLen) {
            bestLen = len;
            bestIdx = i;
            tied = false;
        } else if (len == bestLen) {
            tied = true;
        }
    }

    return tied ? -1 : bestIdx;
}

} // namespace lerp::shell

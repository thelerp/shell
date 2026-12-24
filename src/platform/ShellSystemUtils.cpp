#include "platform/ShellSystemUtils.hpp"

#include "platform/HyprClient.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QScreen>

#include <algorithm>

namespace lerp::shell {

namespace sys {

bool detectSysfsEthernetUp() {
    const QDir netDir(QStringLiteral("/sys/class/net"));
    for (const QString& iface : netDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (iface == QLatin1String("lo")
            || iface.startsWith(QLatin1String("wl"))
            || iface.startsWith(QLatin1String("virbr"))
            || iface.startsWith(QLatin1String("docker"))
            || iface.startsWith(QLatin1String("br-"))
            || iface.startsWith(QLatin1String("veth"))
            || iface.startsWith(QLatin1String("tailscale"))
            || iface.startsWith(QLatin1String("wg"))
            || iface.startsWith(QLatin1String("tun"))
            || iface.startsWith(QLatin1String("tap"))) {
            continue;
        }
        if (QFileInfo::exists(netDir.filePath(iface + QStringLiteral("/wireless")))) continue;
        QFile f(netDir.filePath(iface + QStringLiteral("/operstate")));
        if (f.open(QIODevice::ReadOnly) && f.read(16).trimmed() == "up") return true;
    }
    return false;
}

bool detectWifiHardware() {
    const QDir netDir(QStringLiteral("/sys/class/net"));
    for (const QString& iface : netDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (QFileInfo::exists(netDir.filePath(iface + QStringLiteral("/wireless")))) return true;
    }
    return false;
}

bool detectBluetoothAdapter() {
    const QDir btDir(QStringLiteral("/sys/class/bluetooth"));
    if (!btDir.exists()) return false;
    return !btDir.entryList({QStringLiteral("hci*")}, QDir::Dirs | QDir::System | QDir::NoDotAndDotDot).isEmpty();
}

bool hasRfkillWlanDevice() {
    const QDir rfDir(QStringLiteral("/sys/class/rfkill"));
    if (!rfDir.exists()) return false;
    for (const QString& entry : rfDir.entryList({QStringLiteral("rfkill*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile f(rfDir.filePath(entry + QStringLiteral("/type")));
        if (f.open(QIODevice::ReadOnly) && f.read(16).trimmed() == "wlan") return true;
    }
    return false;
}

qreal speakerGlyphLevel(double volume01, bool muted) noexcept {
    if (muted || volume01 <= 0.001) return 0.0;
    if (volume01 > 0.66) return 3.0;
    if (volume01 > 0.33) return 2.0;
    return 1.0;
}

qreal wifiSignalLevel(int signalPct, bool active) noexcept {
    if (!active) return 0.0;
    if (signalPct > 66) return 3.0;
    if (signalPct > 33) return 2.0;
    return 1.0;
}

namespace {

QString xdgDir(const char* envName, QLatin1StringView fallbackSuffix) {
    const QString v = qEnvironmentVariable(envName).trimmed();
    return QDir::cleanPath(v.isEmpty() ? (QDir::homePath() + fallbackSuffix) : v);
}

} // namespace

QString xdgConfigHome() { return xdgDir("XDG_CONFIG_HOME", QLatin1StringView("/.config")); }
QString xdgDataHome() { return xdgDir("XDG_DATA_HOME", QLatin1StringView("/.local/share")); }
QString xdgStateHome() { return xdgDir("XDG_STATE_HOME", QLatin1StringView("/.local/state")); }
QString xdgCacheHome() { return xdgDir("XDG_CACHE_HOME", QLatin1StringView("/.cache")); }

QString expandHomePath(const QString& raw, const QString& homePath) {
    const QString base = homePath.trimmed().isEmpty()
        ? QDir::homePath()
        : QDir::cleanPath(homePath.trimmed());
    const QString t = raw.trimmed();
    if (t == QLatin1String("~")) return base;
    if (t.startsWith(QLatin1String("~/"))) return base.isEmpty() ? QString() : (base + t.mid(1));
    return t;
}

QString compactHomePath(const QString& raw) {
    const QString home = QDir::homePath();
    if (raw == home) return QStringLiteral("~");
    if (raw.startsWith(home + u'/')) return QStringLiteral("~") + raw.mid(home.size());
    return raw;
}

const MonitorState* monitorForScreen(const HyprClient* hypr, const QString& screenName) {
    if (!hypr) return nullptr;
    if (!screenName.isEmpty()) {
        for (const MonitorState& m : hypr->monitors()) {
            if (m.name == screenName) return &m;
        }
        return nullptr;
    }
    return hypr->focusedMonitor();
}

QScreen* focusedScreen(const HyprClient* hypr, QScreen* preferred) {
    if (preferred) return preferred;
    if (const MonitorState* mon = hypr ? hypr->focusedMonitor() : nullptr) {
        for (QScreen* s : QGuiApplication::screens()) {
            if (s && s->name() == mon->name) return s;
        }
    }
    return QGuiApplication::primaryScreen();
}

QString findOppositeWallpaperSibling(const QString& currentPath, bool wantDark) {
    if (currentPath.isEmpty()) return {};
    const QFileInfo fi(currentPath);
    const QString dirPath = fi.absolutePath();
    const QString base = fi.fileName();
    if (dirPath.isEmpty() || base.isEmpty()) return {};

    auto findInDir = [&](const QString& stem, const QString& swappedToken, const QString& ext) -> QString {
        const QString exact = dirPath + u'/' + stem + swappedToken + ext;
        if (QFileInfo::exists(exact) && QFileInfo(exact).isFile()) return exact;

        const QString targetPrefix = (stem + swappedToken + QLatin1Char('.')).toLower();
        const QDir dir(dirPath);
        for (const QFileInfo& cfi : dir.entryInfoList(QDir::Files | QDir::Readable, QDir::NoSort)) {
            const QString lower = cfi.fileName().toLower();
            if (lower.size() > targetPrefix.size() && lower.startsWith(targetPrefix)) {
                return cfi.absoluteFilePath();
            }
        }
        return {};
    };

    static const QRegularExpression kSepPairRe(
        QStringLiteral(R"(^(.*[-_ ])(light|dark|day|night)(\.[^./]+)$)"),
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = kSepPairRe.match(base); m.hasMatch()) {
        const QString stem = m.captured(1);
        const QString rawToken = m.captured(2);
        const QString token = rawToken.toLower();
        const QString ext = m.captured(3);
        const bool isCurrentlyDark = (token == QLatin1String("dark") || token == QLatin1String("night"));
        if (isCurrentlyDark == wantDark) return {};

        QString swapped;
        if (token == QLatin1String("light")) swapped = rawToken[0].isUpper() ? QStringLiteral("Dark") : QStringLiteral("dark");
        else if (token == QLatin1String("dark")) swapped = rawToken[0].isUpper() ? QStringLiteral("Light") : QStringLiteral("light");
        else if (token == QLatin1String("day")) swapped = rawToken[0].isUpper() ? QStringLiteral("Night") : QStringLiteral("night");
        else swapped = rawToken[0].isUpper() ? QStringLiteral("Day") : QStringLiteral("day");
        return findInDir(stem, swapped, ext);
    }

    static const QRegularExpression kCamelPairRe(QStringLiteral(R"(^(.*)(Dark|Light)(\.[^./]+)$)"));
    if (const QRegularExpressionMatch m = kCamelPairRe.match(base); m.hasMatch()) {
        const QString stem = m.captured(1);
        const QString rawToken = m.captured(2);
        const QString ext = m.captured(3);
        const bool isCurrentlyDark = (rawToken == QLatin1String("Dark"));
        if (isCurrentlyDark == wantDark) return {};
        const QString swapped = isCurrentlyDark ? QStringLiteral("Light") : QStringLiteral("Dark");
        return findInDir(stem, swapped, ext);
    }

    return {};
}

} // namespace sys

CoalescedProcess::CoalescedProcess(QObject* parent)
    : QObject(parent) {}

CoalescedProcess::~CoalescedProcess() {
    cancel();
}

void CoalescedProcess::cancel() {
    ++m_gen;
    if (m_proc) {
        m_proc->disconnect(this);
        if (m_proc->state() != QProcess::NotRunning) {
            m_proc->kill();
        }
        m_proc->deleteLater();
        m_proc = nullptr;
    }
}

void CoalescedProcess::run(const QString& program,
                           const QStringList& args,
                           std::function<void(int exitCode, const QByteArray& stdoutData)> onDone) {
    cancel();
    const std::uint64_t gen = m_gen;
    auto* proc = new QProcess(this);
    m_proc = proc;

    connect(proc, &QProcess::finished, this,
            [this, proc, gen, onDone = std::move(onDone)](int exitCode, QProcess::ExitStatus status) {
                const QByteArray out = proc->readAllStandardOutput();
                proc->deleteLater();
                if (m_proc == proc) m_proc = nullptr;
                if (gen != m_gen) return;
                if (onDone) onDone(status == QProcess::NormalExit ? exitCode : -1, out);
            });
    connect(proc, &QProcess::errorOccurred, this, [this, proc]() {
        if (m_proc == proc) m_proc = nullptr;
        proc->deleteLater();
    });
    proc->start(program, args);
}

} // namespace lerp::shell

#include "platform/AppCatalog.hpp"

#include "platform/ShellSystemUtils.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>

namespace lerp::shell {

namespace {

QString tailSegment(const QString& norm) {
    const qsizetype dot = norm.lastIndexOf(u'.');
    return (dot >= 0 && dot + 1 < norm.size()) ? norm.mid(dot + 1) : QString();
}

QString resolveExecBinary(const QStringList& argv) {
    qsizetype idx = 0;
    if (idx < argv.size() && QFileInfo(argv[idx]).fileName() == QLatin1String("env")) {
        ++idx;
        while (idx < argv.size()) {
            const QString& tok = argv[idx];
            if (tok == QLatin1String("--")) {
                ++idx;
                break;
            }
            if (tok.startsWith(u'-') || tok.contains(u'=')) {
                ++idx;
                continue;
            }
            break;
        }
    }
    return idx < argv.size() ? argv[idx] : QString();
}

bool isGenericExecTarget(QStringView name) {
    static constexpr QLatin1StringView kGeneric[]{
        QLatin1StringView("sh"), QLatin1StringView("bash"), QLatin1StringView("dash"),
        QLatin1StringView("zsh"), QLatin1StringView("fish"), QLatin1StringView("env"),
        QLatin1StringView("python"), QLatin1StringView("python3"),
        QLatin1StringView("node"), QLatin1StringView("electron"), QLatin1StringView("java"),
    };
    for (const QLatin1StringView g : kGeneric) {
        if (name == g) return true;
    }
    return false;
}

QString canonicalExecTarget(const QString& cmd) {
    const QString path = (!QDir::isAbsolutePath(cmd) && !cmd.contains(u'/'))
        ? QStandardPaths::findExecutable(cmd)
        : cmd;
    if (path.isEmpty()) return {};
    const QFileInfo fi(path);
    if (!fi.isSymLink()) return {};
    const QString canonical = fi.canonicalFilePath();
    if (canonical.isEmpty()) return {};
    const QString target = normalizeAppId(QFileInfo(canonical).fileName());
    return isGenericExecTarget(target) ? QString() : target;
}

QStringList candidateDesktopDirs() {
    QStringList dirs;
    auto add = [&](const QString& d) {
        const QString clean = QDir::cleanPath(d);
        if (!clean.isEmpty() && !dirs.contains(clean)) dirs.push_back(clean);
    };
    add(sys::xdgDataHome() + QStringLiteral("/applications"));
    add(sys::xdgDataHome() + QStringLiteral("/flatpak/exports/share/applications"));
    const QString xdgDirs = qEnvironmentVariable("XDG_DATA_DIRS");
    const QStringList roots = xdgDirs.isEmpty()
        ? QStringList{QStringLiteral("/usr/local/share"), QStringLiteral("/usr/share")}
        : xdgDirs.split(u':', Qt::SkipEmptyParts);
    for (const QString& r : roots) add(r + QStringLiteral("/applications"));
    add(QStringLiteral("/var/lib/flatpak/exports/share/applications"));
    return dirs;
}

} // namespace

QString normalizeAppId(QStringView raw) {
    QString s = raw.trimmed().toString().toLower();
    constexpr QLatin1StringView kDesktopSuffix(".desktop");
    if (s.endsWith(kDesktopSuffix)) {
        s.chop(kDesktopSuffix.size());
    }
    return s;
}

AppCatalog::AppCatalog(QObject* parent)
    : QObject(parent), m_appDirsWatcher(this), m_rebuildDebounce(this), m_pinsFile(this) {
    m_rebuildDebounce.setSingleShot(true);
    m_rebuildDebounce.setInterval(300);
    connect(&m_rebuildDebounce, &QTimer::timeout, this, [this]() {
        watchAppDirs();
        rebuild();
    });
    connect(&m_appDirsWatcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString&) {
        m_rebuildDebounce.start();
    });
    watchAppDirs();

    m_pinsFile.setPath(sys::xdgConfigHome() + QStringLiteral("/lerp/dock/pinned.json"), 600);
    connect(&m_pinsFile, &WatchedJsonFile::externalChanged, this, [this]() {
        loadPinnedIdsFromDisk(true);
    });
    rebuild();
    loadPinnedIdsFromDisk(false);
}

void AppCatalog::watchAppDirs() {
    const QStringList current = m_appDirsWatcher.directories();
    if (!current.isEmpty()) m_appDirsWatcher.removePaths(current);
    for (const QString& dir : candidateDesktopDirs()) {
        if (QFileInfo(dir).isDir()) {
            m_appDirsWatcher.addPath(dir);
        } else {
            const QString parent = QFileInfo(dir).absolutePath();
            if (QFileInfo(parent).isDir() && !m_appDirsWatcher.directories().contains(parent)) {
                m_appDirsWatcher.addPath(parent);
            }
        }
    }
}

void AppCatalog::rebuild() {
    m_allApps = scanInstalledApps(/*includeNoDisplay=*/true);
    m_launchable.clear();
    m_launchable.reserve(m_allApps.size());
    m_byExactId.clear();
    m_byNormId.clear();
    m_byWmClass.clear();
    m_byExecBase.clear();
    m_byExecTarget.clear();
    m_byTail.clear();

    for (qsizetype i = 0; i < m_allApps.size(); ++i) {
        const InstalledApp& app = m_allApps[i];
        if (!app.noDisplay) m_launchable.push_back(app);

        const QString exact = app.id.toLower();
        const QString norm = normalizeAppId(app.id);
        m_byExactId.try_emplace(exact, i);
        if (!norm.isEmpty()) m_byNormId.try_emplace(norm, i);
        if (app.noDisplay) continue;

        if (const QString tail = tailSegment(norm); !tail.isEmpty()) {
            m_byTail.try_emplace(tail, i);
        }
        if (!app.startupWmClass.isEmpty()) {
            m_byWmClass.try_emplace(normalizeAppId(app.startupWmClass), i);
        }
        if (const QString cmd = resolveExecBinary(parseDesktopExec(app.exec)); !cmd.isEmpty()) {
            const QString base = normalizeAppId(QFileInfo(cmd).fileName());
            if (!base.isEmpty()) m_byExecBase.try_emplace(base, i);
            if (const QString target = canonicalExecTarget(cmd); !target.isEmpty() && target != base) {
                if (const auto [it, inserted] = m_byExecTarget.try_emplace(target, i); !inserted) {
                    it->second = -1;
                }
            }
        }
    }
    emit appsChanged();
}

const InstalledApp* AppCatalog::findById(QStringView rawId) const {
    const QString raw = rawId.trimmed().toString();
    if (raw.isEmpty()) return nullptr;
    const QString exact = raw.endsWith(QLatin1String(".desktop"), Qt::CaseInsensitive)
        ? raw.left(raw.size() - 8).toLower()
        : raw.toLower();
    if (const auto it = m_byExactId.find(exact); it != m_byExactId.end()) return &m_allApps[it->second];
    const QString norm = normalizeAppId(raw);
    if (const auto it = m_byNormId.find(norm); it != m_byNormId.end()) return &m_allApps[it->second];
    return nullptr;
}

const InstalledApp* AppCatalog::lookupSingle(QStringView raw) const {
    if (const InstalledApp* byId = findById(raw)) return byId;
    const QString norm = normalizeAppId(raw);
    if (norm.isEmpty()) return nullptr;
    auto findIn = [this](const std::unordered_map<QString, qsizetype>& map, const QString& key)
        -> const InstalledApp* {
        const auto it = map.find(key);
        return (it != map.end() && it->second >= 0) ? &m_allApps[it->second] : nullptr;
    };
    if (const auto* m = findIn(m_byWmClass, norm)) return m;
    if (const auto* m = findIn(m_byExecBase, norm)) return m;
    if (const auto* m = findIn(m_byExecTarget, norm)) return m;
    if (const auto* m = findIn(m_byTail, norm)) return m;
    if (const QString tail = tailSegment(norm); !tail.isEmpty()) {
        if (const auto* m = findIn(m_byNormId, tail)) return m;
        if (const auto* m = findIn(m_byExecBase, tail)) return m;
        if (const auto* m = findIn(m_byExecTarget, tail)) return m;
        if (const auto* m = findIn(m_byTail, tail)) return m;
    }
    return nullptr;
}

const InstalledApp* AppCatalog::findForWindow(QStringView appClass, QStringView initialClass) const {
    if (const InstalledApp* m = lookupSingle(appClass)) return m;
    if (!initialClass.isEmpty() && initialClass != appClass) {
        if (const InstalledApp* m = lookupSingle(initialClass)) return m;
    }
    return nullptr;
}

AppMetadata AppCatalog::toAppMetadata(const InstalledApp& app) {
    return {
        .appId = app.id,
        .title = app.name.isEmpty() ? app.id : app.name,
        .iconName = app.icon,
        .exec = app.exec,
    };
}

bool AppCatalog::setPinnedIds(const QStringList& ids) {
    QJsonArray arr;
    for (const QString& id : ids) arr.push_back(id);
    if (!m_pinsFile.write(QJsonDocument(arr), QJsonDocument::Indented)) return false;
    const bool wasPersisted = m_hasPersistedPins;
    m_hasPersistedPins = true;
    if (!wasPersisted || m_pinnedIds != ids) {
        m_pinnedIds = ids;
        emit pinnedIdsChanged();
    }
    return true;
}

void AppCatalog::reloadPinnedIds() {
    loadPinnedIdsFromDisk(true);
}

void AppCatalog::loadPinnedIdsFromDisk(bool emitIfChanged) {
    QStringList next;
    bool ok = false;
    const QJsonDocument doc = m_pinsFile.read(&ok);
    const bool persisted = ok && doc.isArray();
    if (persisted) {
        for (const QJsonValue& v : doc.array()) {
            const QString raw = v.toString().trimmed();
            if (!raw.isEmpty()) next.push_back(raw);
        }
    }
    if (next != m_pinnedIds || persisted != m_hasPersistedPins) {
        m_hasPersistedPins = persisted;
        m_pinnedIds = std::move(next);
        if (emitIfChanged) emit pinnedIdsChanged();
    }
}

} // namespace lerp::shell

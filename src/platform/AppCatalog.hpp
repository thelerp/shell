#pragma once

#include "platform/SystemActions.hpp"
#include "platform/WatchedJsonFile.hpp"

#include <QFileSystemWatcher>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QTimer>
#include <QVector>

#include <optional>
#include <unordered_map>

namespace lerp::shell {

struct AppMetadata {
    QString appId;
    QString title;
    QString iconName;
    QString exec;
};

[[nodiscard]] QString normalizeAppId(QStringView raw);

// Process-wide XDG application catalog + watched pinned-apps store.
// Replaces per-surface .desktop scanners and duplicate pinned.json watchers across
// DockWindow, TaskbarAppsModule, SpotlightWindow, and SwitcherWindow.
class AppCatalog final : public QObject {
    Q_OBJECT

public:
    explicit AppCatalog(QObject* parent = nullptr);

    void rebuild();

    // Launchable applications (excludes NoDisplay=true, sorted alphabetically).
    [[nodiscard]] const QVector<InstalledApp>& launchableApps() const noexcept { return m_launchable; }

    // Strict desktop-ID lookup (includes NoDisplay entries) for filtering pinned apps.
    [[nodiscard]] const InstalledApp* findById(QStringView rawId) const;

    // Broad O(1) lookup for live Wayland windows (exact ID, normalized ID, StartupWMClass,
    // Exec basename, unique canonical Exec symlink target, or reverse-DNS tail segment).
    [[nodiscard]] const InstalledApp* findForWindow(QStringView appClass,
                                                    QStringView initialClass = {}) const;

    [[nodiscard]] static AppMetadata toAppMetadata(const InstalledApp& app);

    // Watched pinned-apps store (~/.config/lerp/dock/pinned.json).
    [[nodiscard]] const QString& pinsFilePath() const noexcept { return m_pinsFile.path(); }
    [[nodiscard]] bool hasPersistedPins() const noexcept { return m_hasPersistedPins; }
    [[nodiscard]] QStringList pinnedIds() const noexcept { return m_pinnedIds; }
    bool setPinnedIds(const QStringList& ids);
    void reloadPinnedIds();

signals:
    void appsChanged();
    void pinnedIdsChanged();

private:
    [[nodiscard]] const InstalledApp* lookupSingle(QStringView raw) const;
    void loadPinnedIdsFromDisk(bool emitIfChanged);
    void watchAppDirs();

    QVector<InstalledApp> m_allApps;
    QVector<InstalledApp> m_launchable;
    std::unordered_map<QString, qsizetype> m_byExactId;
    std::unordered_map<QString, qsizetype> m_byNormId;
    std::unordered_map<QString, qsizetype> m_byWmClass;
    std::unordered_map<QString, qsizetype> m_byExecBase;
    std::unordered_map<QString, qsizetype> m_byExecTarget;
    std::unordered_map<QString, qsizetype> m_byTail;

    QFileSystemWatcher m_appDirsWatcher;
    QTimer m_rebuildDebounce;
    WatchedJsonFile m_pinsFile;
    bool m_hasPersistedPins = false;
    QStringList m_pinnedIds;
};

} // namespace lerp::shell

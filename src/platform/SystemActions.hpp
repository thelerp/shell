#pragma once

#include <functional>

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace lerp::shell {

// Installed XDG desktop application metadata.
struct InstalledApp {
    QString id;
    QString name;
    QString genericName;
    QString comment;
    QString icon;
    QString exec;
    QString workingDir;
    QStringList categories;
    QStringList mimeTypes;
    bool terminal = false;
    QString startupWmClass;
    bool noDisplay = false;
};

// Pure desktop Exec= parser: tokenizes quoted/escaped arguments, strips XDG field codes
// (%f/%F/%u/%U/%d/%D/%n/%N/%i/%c/%k/%v/%m), unescapes %% -> %, and injects args when non-empty.
[[nodiscard]] QStringList parseDesktopExec(const QString& exec, const QStringList& args);
[[nodiscard]] QStringList parseDesktopExec(const QString& exec, const QString& arg = {});

// Pure wallpaper custom-command script builder (normalizes {path}, %s, {}, $1 placeholders).
[[nodiscard]] QString buildWallpaperCommandScript(const QString& customCmd);

// Scans an explicit ordered list of XDG application directories (highest priority first).
// Respects Hidden=true / NoDisplay=true (including shadowing lower-priority entries) and
// deduplicates by normalized desktop ID. When includeNoDisplay is true, NoDisplay entries
// are retained (flagged via InstalledApp::noDisplay) for window-matching / pinned lookups.
[[nodiscard]] QVector<InstalledApp> scanDesktopDirs(const QStringList& dirs, bool includeNoDisplay = false);

// Scans standard XDG application directories cleanly.
[[nodiscard]] QVector<InstalledApp> scanInstalledApps(bool includeNoDisplay = false);

// Headless system/process/app-launching service for shell surfaces and overlays.
// Uses only non-blocking detached process invocations and async D-Bus calls.
class SystemActions final : public QObject {
    Q_OBJECT

public:
    explicit SystemActions(QObject* parent = nullptr);
    ~SystemActions() override = default;

    void launchDesktopApp(const InstalledApp& app, const QStringList& args) const;
    void launchDesktopApp(const InstalledApp& app, const QString& arg = {}) const;
    void launchAppById(const QString& appId,
                       const QString& execLine = {},
                       const QString& workDir = {},
                       bool terminal = false,
                       const QStringList& args = {}) const;

    bool openPath(const QString& path) const;
    bool openTrash() const;
    bool movePathsToTrash(const QStringList& paths) const;

    void runSessionAction(const QString& action) const;
    void openSettingsPage(const QString& page) const;

    void setNightLight(bool enabled, int tempKelvin) const;

    void setDefaultAudioSink(const QString& sinkName) const;
    void setDefaultAudioSource(const QString& sourceName) const;
    void setSinkVolumePercent(int percent) const;
    void setSinkMuted(bool muted) const;

    void applyWallpaper(const QString& path,
                        const QString& monitor = {},
                        const QString& customCmd = {}) const;

    void openFileInEditorOrDefault(const QString& path) const;

    void runDetachedTool(const QString& program,
                         const QStringList& args = {},
                         const QString& workDir = {}) const;

    void compressFilesAsync(const QString& dirPath,
                            const QString& baseName,
                            const QStringList& itemNames,
                            QObject* receiver,
                            std::function<void(bool ok)> onDone = {}) const;

    void pickFolderAsync(QObject* receiver,
                         std::function<void(const QString& path)> onDone) const;

    [[nodiscard]] QByteArray readProcessComm(qint64 pid) const;
    [[nodiscard]] qint64 readProcessRssMb(qint64 pid) const;
    [[nodiscard]] bool isWifiRfkillBlocked() const;
};

} // namespace lerp::shell

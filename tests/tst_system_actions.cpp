#include "platform/AppCatalog.hpp"
#include "platform/SystemActions.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include <optional>

using namespace lerp::shell;

namespace {

bool writeDesktopFile(const QString& path, const QByteArray& content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(content) == static_cast<qint64>(content.size());
}

struct ScopedEnvVar {
    QByteArray name;
    std::optional<QByteArray> prev;

    ScopedEnvVar(const char* key, const QByteArray& value)
        : name(key) {
        if (qEnvironmentVariableIsSet(key)) {
            prev = qgetenv(key);
        }
        qputenv(key, value);
    }

    ~ScopedEnvVar() {
        if (prev.has_value()) {
            qputenv(name.constData(), *prev);
        } else {
            qunsetenv(name.constData());
        }
    }
};

} // namespace

class TstSystemActions final : public QObject {
    Q_OBJECT

private slots:
    void parseDesktopExecEmptyInput() {
        QVERIFY(parseDesktopExec(QString()).isEmpty());
        QVERIFY(parseDesktopExec(QStringLiteral("   \t\n  ")).isEmpty());
        QVERIFY(parseDesktopExec(QString(), QStringLiteral("/tmp/file.txt")).isEmpty());
        QVERIFY(parseDesktopExec(QStringLiteral("   "), QStringLiteral("/tmp/file.txt")).isEmpty());
    }

    void parseDesktopExecStripsFieldCodes() {
        QCOMPARE(parseDesktopExec(QStringLiteral("firefox %u")),
                 QStringList{QStringLiteral("firefox")});
        QCOMPARE(parseDesktopExec(QStringLiteral("code --new-window %F")),
                 (QStringList{QStringLiteral("code"), QStringLiteral("--new-window")}));
        QCOMPARE(parseDesktopExec(QStringLiteral("app %f %F %u %U %d %D %n %N %i %c %k %v %m")),
                 QStringList{QStringLiteral("app")});
    }

    void parseDesktopExecUnescapesDoublePercent() {
        QCOMPARE(parseDesktopExec(QStringLiteral("app --fmt=100%%")),
                 (QStringList{QStringLiteral("app"), QStringLiteral("--fmt=100%")}));
        QCOMPARE(parseDesktopExec(QStringLiteral("app %%u")),
                 (QStringList{QStringLiteral("app"), QStringLiteral("%u")}));
        QCOMPARE(parseDesktopExec(QStringLiteral("app %%%% --unknown %z 50%")),
                 (QStringList{QStringLiteral("app"), QStringLiteral("%%"),
                              QStringLiteral("--unknown"), QStringLiteral("%z"), QStringLiteral("50%")}));
    }

    void parseDesktopExecQuotedAndEscapedArgs() {
        QCOMPARE(parseDesktopExec(QStringLiteral("\"/usr/bin/my app\" --title \"hello world\" %U")),
                 (QStringList{QStringLiteral("/usr/bin/my app"), QStringLiteral("--title"),
                              QStringLiteral("hello world")}));
        QCOMPARE(parseDesktopExec(QStringLiteral("sh -c 'echo hello world'")),
                 (QStringList{QStringLiteral("sh"), QStringLiteral("-c"),
                              QStringLiteral("echo hello world")}));
        QCOMPARE(parseDesktopExec(QStringLiteral("app \"say \\\"hi\\\"\" arg\\ with\\ spaces")),
                 (QStringList{QStringLiteral("app"), QStringLiteral("say \"hi\""),
                              QStringLiteral("arg with spaces")}));
        QCOMPARE(parseDesktopExec(QStringLiteral("code \"%F\""), QStringLiteral("/tmp/doc with spaces.md")),
                 (QStringList{QStringLiteral("code"), QStringLiteral("/tmp/doc with spaces.md")}));
    }

    void parseDesktopExecArgumentInjection() {
        const QString tricky = QStringLiteral("/tmp/a b; rm -rf / && $(id) %u 100%%");
        QCOMPARE(parseDesktopExec(QStringLiteral("editor %f --wait"), tricky),
                 (QStringList{QStringLiteral("editor"), tricky, QStringLiteral("--wait")}));
        QCOMPARE(parseDesktopExec(QStringLiteral("editor --open=%u"), tricky),
                 (QStringList{QStringLiteral("editor"), QStringLiteral("--open=") + tricky}));
        // Appends arg once when no file/URL field code is present.
        QCOMPARE(parseDesktopExec(QStringLiteral("editor --wait"), tricky),
                 (QStringList{QStringLiteral("editor"), QStringLiteral("--wait"), tricky}));
        // Literal %%u does not consume arg, so arg is appended at the end.
        QCOMPARE(parseDesktopExec(QStringLiteral("editor %%u"), tricky),
                 (QStringList{QStringLiteral("editor"), QStringLiteral("%u"), tricky}));
        // Multiple file/URL codes only inject arg once.
        QCOMPARE(parseDesktopExec(QStringLiteral("editor %f %u"), tricky),
                 (QStringList{QStringLiteral("editor"), tricky}));
    }

    void parseDesktopExecMultiFileInjection() {
        const QStringList files{
            QStringLiteral("/tmp/first file.png"),
            QStringLiteral("/tmp/second.png"),
        };
        // %F and %U expand all dropped files as separate arguments.
        QCOMPARE(parseDesktopExec(QStringLiteral("photos %F --present"), files),
                 (QStringList{QStringLiteral("photos"), files[0], files[1], QStringLiteral("--present")}));
        QCOMPARE(parseDesktopExec(QStringLiteral("firefox %U"), files),
                 (QStringList{QStringLiteral("firefox"), files[0], files[1]}));
        // %f and %u only take the first file per XDG spec.
        QCOMPARE(parseDesktopExec(QStringLiteral("viewer %f"), files),
                 (QStringList{QStringLiteral("viewer"), files[0]}));
        // Embedded --open=%u injects the first arg inline.
        QCOMPARE(parseDesktopExec(QStringLiteral("app --open=%u"), files),
                 (QStringList{QStringLiteral("app"), QStringLiteral("--open=") + files[0]}));
        // No file placeholder appends all dropped files.
        QCOMPARE(parseDesktopExec(QStringLiteral("code --reuse-window"), files),
                 (QStringList{QStringLiteral("code"), QStringLiteral("--reuse-window"), files[0], files[1]}));
    }

    void buildWallpaperScriptHandlesPlaceholders() {
        QVERIFY(buildWallpaperCommandScript(QStringLiteral("   ")).isEmpty());
        QCOMPARE(buildWallpaperCommandScript(QStringLiteral("swaybg -i {path} -m fill")),
                 QStringLiteral("swaybg -i \"$1\" -m fill"));
        QCOMPARE(buildWallpaperCommandScript(QStringLiteral("feh --bg-fill %s")),
                 QStringLiteral("feh --bg-fill \"$1\""));
        QCOMPARE(buildWallpaperCommandScript(QStringLiteral("setwp {}")),
                 QStringLiteral("setwp \"$1\""));
        QCOMPARE(buildWallpaperCommandScript(QStringLiteral("setwp \"$1\"")),
                 QStringLiteral("setwp \"$1\""));
        QCOMPARE(buildWallpaperCommandScript(QStringLiteral("setwp --fade")),
                 QStringLiteral("setwp --fade \"$1\""));
    }

    void scanDesktopDirsFiltersAndDeduplicates() {
        QTemporaryDir userDir;
        QTemporaryDir sysDir;
        QVERIFY(userDir.isValid());
        QVERIFY(sysDir.isValid());

        // Higher-priority override for org.example.Editor
        QVERIFY(writeDesktopFile(
            userDir.filePath(QStringLiteral("org.example.Editor.desktop")),
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=User Editor\n"
            "GenericName=Code Editor\n"
            "Comment=Edit text files\n"
            "Icon=editor-user\n"
            "Exec=editor-user %F\n"
            "Path=/tmp\n"
            "Categories=Development;Utility;\n"
            "MimeType=text/plain;\n"
            "Terminal=true\n"
            "\n"
            "[Desktop Action new-window]\n"
            "Name=Should Be Ignored\n"
            "Exec=should-be-ignored\n"));

        // Lower-priority duplicate with different casing should be deduplicated
        QVERIFY(writeDesktopFile(
            sysDir.filePath(QStringLiteral("org.example.editor.desktop")),
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=System Editor\n"
            "Exec=editor-sys %F\n"));

        // Hidden=true in user dir must shadow system entry with the same ID
        QVERIFY(writeDesktopFile(
            userDir.filePath(QStringLiteral("shadowed.desktop")),
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=Hidden App\n"
            "Exec=hidden-app\n"
            "Hidden=true\n"));
        QVERIFY(writeDesktopFile(
            sysDir.filePath(QStringLiteral("shadowed.desktop")),
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=System Shadowed App\n"
            "Exec=shadowed-sys\n"));

        // NoDisplay=true should be excluded
        QVERIFY(writeDesktopFile(
            sysDir.filePath(QStringLiteral("nodisplay.desktop")),
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=Helper\n"
            "Exec=helper-bin\n"
            "NoDisplay=true\n"));

        // Type=Link should be excluded
        QVERIFY(writeDesktopFile(
            sysDir.filePath(QStringLiteral("link.desktop")),
            "[Desktop Entry]\n"
            "Type=Link\n"
            "Name=Website\n"
            "Exec=firefox\n"));

        // Nested subdirectory desktop entry -> sub-nested ID
        QVERIFY(writeDesktopFile(
            sysDir.filePath(QStringLiteral("sub/alpha.desktop")),
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=Alpha App\n"
            "Exec=alpha %u\n"));

        const QVector<InstalledApp> apps = scanDesktopDirs({userDir.path(), sysDir.path()});
        QCOMPARE(apps.size(), qsizetype{2});

        // Sorted alphabetically by Name
        QCOMPARE(apps[0].id, QStringLiteral("sub-alpha"));
        QCOMPARE(apps[0].name, QStringLiteral("Alpha App"));
        QCOMPARE(apps[0].exec, QStringLiteral("alpha %u"));
        QCOMPARE(apps[0].terminal, false);

        QCOMPARE(apps[1].id, QStringLiteral("org.example.Editor"));
        QCOMPARE(apps[1].name, QStringLiteral("User Editor"));
        QCOMPARE(apps[1].genericName, QStringLiteral("Code Editor"));
        QCOMPARE(apps[1].comment, QStringLiteral("Edit text files"));
        QCOMPARE(apps[1].icon, QStringLiteral("editor-user"));
        QCOMPARE(apps[1].exec, QStringLiteral("editor-user %F"));
        QCOMPARE(apps[1].workingDir, QStringLiteral("/tmp"));
        QCOMPARE(apps[1].categories, (QStringList{QStringLiteral("Development"), QStringLiteral("Utility")}));
        QCOMPARE(apps[1].mimeTypes, QStringList{QStringLiteral("text/plain")});
        QCOMPARE(apps[1].terminal, true);
    }

    void scanInstalledAppsRunsGracefully() {
        const QVector<InstalledApp> apps = scanInstalledApps();
        QSet<QString> seenIds;
        for (const InstalledApp& app : apps) {
            QVERIFY(!app.id.isEmpty());
            QVERIFY(!app.name.isEmpty());
            QVERIFY(!app.exec.isEmpty());
            const QString norm = app.id.trimmed().toLower();
            QVERIFY(!seenIds.contains(norm));
            seenIds.insert(norm);
        }
    }

    void appCatalogMatchesUniqueSymlinkExecTarget() {
        QTemporaryDir root;
        QVERIFY(root.isValid());

        const QString dataHome = root.filePath(QStringLiteral("data"));
        const QString configHome = root.filePath(QStringLiteral("config"));
        const QString appsDir = dataHome + QStringLiteral("/applications");
        QVERIFY(QDir().mkpath(appsDir));
        QVERIFY(QDir().mkpath(configHome));

        auto addApp = [&](const QString& id, const QString& targetRel, const QString& linkRel,
                          const QByteArray& execPrefix = {}, const QByteArray& extraFields = {}) {
            const QString target = root.filePath(targetRel);
            const QString link = root.filePath(linkRel);
            QDir().mkpath(QFileInfo(target).absolutePath());
            QDir().mkpath(QFileInfo(link).absolutePath());
            if (!QFileInfo::exists(target)) {
                QFile f(target);
                QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            }
            QVERIFY(QFile::link(target, link));
            QVERIFY(writeDesktopFile(
                appsDir + QLatin1Char('/') + id + QStringLiteral(".desktop"),
                QByteArray("[Desktop Entry]\nType=Application\nName=") + id.toUtf8()
                    + "\nIcon=" + id.toUtf8() + "\n" + extraFields
                    + "Exec=" + execPrefix + link.toUtf8() + " %U\n"));
        };

        addApp(QStringLiteral("acme-widget"), QStringLiteral("opt/acme/acme-widget-bin"),
               QStringLiteral("bin/acme-widget"), {}, "StartupWMClass=AcmeWidget\n");
        addApp(QStringLiteral("acme-env"), QStringLiteral("opt/envapp/acme-env-real"),
               QStringLiteral("bin/acme-env-link"), "env FOO=1 ");
        addApp(QStringLiteral("acme-shared-a"), QStringLiteral("opt/shared/acme-shared-launcher"),
               QStringLiteral("bin/acme-shared-a"));
        addApp(QStringLiteral("acme-shared-b"), QStringLiteral("opt/shared/acme-shared-launcher"),
               QStringLiteral("bin/acme-shared-b"));
        addApp(QStringLiteral("acme-shell-wrapper"), QStringLiteral("opt/shells/bash"),
               QStringLiteral("bin/acme-shell-wrapper"));

        const ScopedEnvVar dataGuard("XDG_DATA_HOME", dataHome.toUtf8());
        const ScopedEnvVar cfgGuard("XDG_CONFIG_HOME", configHome.toUtf8());

        AppCatalog catalog;

        const InstalledApp* uniqueMatch = catalog.findForWindow(QStringLiteral("acme-widget-bin"));
        QVERIFY(uniqueMatch != nullptr);
        QCOMPARE(uniqueMatch->id, QStringLiteral("acme-widget"));
        QCOMPARE(uniqueMatch->icon, QStringLiteral("acme-widget"));

        const InstalledApp* envMatch = catalog.findForWindow(QStringLiteral("acme-env-real"));
        QVERIFY(envMatch != nullptr);
        QCOMPARE(envMatch->id, QStringLiteral("acme-env"));

        QCOMPARE(catalog.findForWindow(QStringLiteral("acme-shared-launcher")), nullptr);
        QCOMPARE(catalog.findForWindow(QStringLiteral("bash")), nullptr);
    }

    void systemActionsHandlesEmptyInputsSafely() {
        SystemActions actions;
        QVERIFY(!actions.openPath(QString()));
        actions.applyWallpaper(QString());
        actions.setDefaultAudioSink(QString());
        actions.setDefaultAudioSource(QString());
        actions.openFileInEditorOrDefault(QString());
        actions.runDetachedTool(QString());
        actions.runSessionAction(QString());
        actions.launchAppById(QString());
    }
};

QTEST_MAIN(TstSystemActions)
#include "tst_system_actions.moc"

#include "platform/SystemActions.hpp"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>
#include <QUrl>

#include <algorithm>
#include <utility>
#include <unistd.h>

namespace lerp::shell {

namespace {

QString resolveExecutableCandidate(const QString& candidate) {
    const QString trimmed = candidate.trimmed();
    if (trimmed.isEmpty()) return {};
    if (trimmed.contains(u'/')) {
        const QFileInfo fi(trimmed);
        return (fi.isFile() && fi.isExecutable()) ? fi.filePath() : QString();
    }
    return QStandardPaths::findExecutable(trimmed);
}

QString resolveWorkingDir(const QString& workDir) {
    if (workDir.isEmpty()) return {};
    return QFileInfo(workDir).isDir() ? workDir : QString();
}

} // namespace

QStringList parseDesktopExec(const QString& exec, const QStringList& rawArgs) {
    QStringList nonEmptyArgs;
    nonEmptyArgs.reserve(rawArgs.size());
    for (const QString& a : rawArgs) {
        if (!a.isEmpty()) nonEmptyArgs.push_back(a);
    }

    QStringList rawTokens;
    QString cur;
    bool inSingle = false;
    bool inDouble = false;
    bool escaped = false;

    for (const QChar ch : exec) {
        if (escaped) {
            cur.append(ch);
            escaped = false;
            continue;
        }
        if (ch == u'\\' && !inSingle) {
            escaped = true;
            continue;
        }
        if (ch == u'\'' && !inDouble) {
            inSingle = !inSingle;
            continue;
        }
        if (ch == u'"' && !inSingle) {
            inDouble = !inDouble;
            continue;
        }
        if (ch.isSpace() && !inSingle && !inDouble) {
            if (!cur.isEmpty()) {
                rawTokens.push_back(std::move(cur));
                cur.clear();
            }
            continue;
        }
        cur.append(ch);
    }
    if (!cur.isEmpty()) {
        rawTokens.push_back(std::move(cur));
    }

    QStringList cleaned;
    cleaned.reserve(rawTokens.size() + nonEmptyArgs.size());
    bool insertedArgs = false;

    for (const QString& raw : rawTokens) {
        if (raw == QLatin1String("%F") || raw == QLatin1String("%U")) {
            if (!nonEmptyArgs.isEmpty() && !insertedArgs) {
                cleaned.append(nonEmptyArgs);
                insertedArgs = true;
            }
            continue;
        }
        if (raw == QLatin1String("%f") || raw == QLatin1String("%u")) {
            if (!nonEmptyArgs.isEmpty() && !insertedArgs) {
                cleaned.push_back(nonEmptyArgs.first());
                insertedArgs = true;
            }
            continue;
        }

        QString tok;
        tok.reserve(raw.size());
        for (qsizetype i = 0; i < raw.size(); ++i) {
            if (raw[i] == u'%' && i + 1 < raw.size()) {
                const QChar next = raw[i + 1];
                if (next == u'%') {
                    tok.append(u'%');
                    ++i;
                    continue;
                }
                if (next == u'f' || next == u'F' || next == u'u' || next == u'U') {
                    if (!nonEmptyArgs.isEmpty() && !insertedArgs) {
                        tok.append(nonEmptyArgs.first());
                        insertedArgs = true;
                    }
                    ++i;
                    continue;
                }
                if (QStringView(u"dDnNickvm").contains(next)) {
                    ++i;
                    continue;
                }
            }
            tok.append(raw[i]);
        }
        if (!tok.isEmpty()) {
            cleaned.push_back(std::move(tok));
        }
    }

    if (!nonEmptyArgs.isEmpty() && !insertedArgs && !cleaned.isEmpty()) {
        cleaned.append(nonEmptyArgs);
    }
    return cleaned;
}

QStringList parseDesktopExec(const QString& exec, const QString& arg) {
    return arg.isEmpty() ? parseDesktopExec(exec, QStringList{}) : parseDesktopExec(exec, QStringList{arg});
}

QString buildWallpaperCommandScript(const QString& customCmd) {
    QString script = customCmd.trimmed();
    if (script.isEmpty()) return {};
    if (script.contains(QLatin1String("{path}"))
        || script.contains(QLatin1String("%s"))
        || script.contains(QLatin1String("{}"))) {
        script.replace(QLatin1String("{path}"), QStringLiteral("\"$1\""));
        script.replace(QLatin1String("%s"), QStringLiteral("\"$1\""));
        script.replace(QLatin1String("{}"), QStringLiteral("\"$1\""));
    } else if (!script.contains(QLatin1String("$1"))) {
        script.append(QStringLiteral(" \"$1\""));
    }
    return script;
}

QVector<InstalledApp> scanDesktopDirs(const QStringList& dirs, bool includeNoDisplay) {
    QVector<InstalledApp> out;
    QSet<QString> seen;

    for (const QString& dirPath : dirs) {
        const QDir base(dirPath);
        if (!base.exists()) continue;

        QDirIterator it(dirPath,
                        {QStringLiteral("*.desktop")},
                        QDir::Files | QDir::Readable,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString filePath = it.next();
            QString id = base.relativeFilePath(filePath);
            if (id.endsWith(QLatin1String(".desktop"), Qt::CaseInsensitive)) {
                id.chop(8);
            }
            id.replace(u'/', u'-');
            const QString key = id.trimmed().toLower();
            if (key.isEmpty() || seen.contains(key)) continue;

            QFile f(filePath);
            if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;

            bool inEntry = false;
            bool hidden = false;
            bool noDisplay = false;
            bool terminal = false;
            QString type;
            QString name;
            QString genericName;
            QString comment;
            QString icon;
            QString exec;
            QString workDir;
            QString wmClass;
            QStringList categories;
            QStringList mimeTypes;

            QTextStream in(&f);
            while (!in.atEnd()) {
                const QString line = in.readLine().trimmed();
                if (line.isEmpty() || line.startsWith(u'#')) continue;
                if (line.startsWith(u'[') && line.endsWith(u']')) {
                    if (inEntry) break;
                    inEntry = (line == QLatin1String("[Desktop Entry]"));
                    continue;
                }
                const qsizetype eq = inEntry ? line.indexOf(u'=') : -1;
                if (eq <= 0) continue;

                const QStringView k = QStringView(line).left(eq).trimmed();
                const QString v = line.mid(eq + 1).trimmed();
                if (k == u"Type") type = v;
                else if (k == u"Name" && name.isEmpty()) name = v;
                else if (k == u"GenericName" && genericName.isEmpty()) genericName = v;
                else if (k == u"Comment" && comment.isEmpty()) comment = v;
                else if (k == u"Icon" && icon.isEmpty()) icon = v;
                else if (k == u"Exec" && exec.isEmpty()) exec = v;
                else if (k == u"Path" && workDir.isEmpty()) workDir = v;
                else if (k == u"StartupWMClass" && wmClass.isEmpty()) wmClass = v;
                else if (k == u"Categories" && categories.isEmpty()) categories = v.split(u';', Qt::SkipEmptyParts);
                else if (k == u"MimeType" && mimeTypes.isEmpty()) mimeTypes = v.split(u';', Qt::SkipEmptyParts);
                else if (k == u"Terminal") terminal = (v.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
                else if (k == u"Hidden") hidden = (v.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
                else if (k == u"NoDisplay") noDisplay = (v.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
            }

            if (hidden || (noDisplay && !includeNoDisplay)) {
                seen.insert(key);
                continue;
            }
            if ((!type.isEmpty() && type != QLatin1String("Application")) || name.isEmpty() || exec.isEmpty()) {
                continue;
            }

            seen.insert(key);
            out.push_back(InstalledApp{
                std::move(id),
                std::move(name),
                std::move(genericName),
                std::move(comment),
                std::move(icon),
                std::move(exec),
                std::move(workDir),
                std::move(categories),
                std::move(mimeTypes),
                terminal,
                std::move(wmClass),
                noDisplay,
            });
        }
    }

    std::sort(out.begin(), out.end(), [](const InstalledApp& a, const InstalledApp& b) {
        const int cmp = a.name.compare(b.name, Qt::CaseInsensitive);
        if (cmp != 0) return cmp < 0;
        return a.id.compare(b.id, Qt::CaseInsensitive) < 0;
    });
    return out;
}

QVector<InstalledApp> scanInstalledApps(bool includeNoDisplay) {
    QStringList dirs;
    auto addDir = [&dirs](const QString& raw) {
        const QString cleaned = QDir::cleanPath(raw);
        if (!cleaned.isEmpty() && !dirs.contains(cleaned)) {
            dirs.push_back(cleaned);
        }
    };

    const QString dataHome = qEnvironmentVariable("XDG_DATA_HOME").trimmed();
    const QString userShare = dataHome.isEmpty()
        ? (QDir::homePath() + QStringLiteral("/.local/share"))
        : dataHome;
    addDir(userShare + QStringLiteral("/applications"));
    addDir(QDir::homePath() + QStringLiteral("/.local/share/flatpak/exports/share/applications"));

    const QString dataDirs = qEnvironmentVariable("XDG_DATA_DIRS").trimmed();
    if (!dataDirs.isEmpty()) {
        for (const QString& part : dataDirs.split(u':', Qt::SkipEmptyParts)) {
            const QString trimmed = part.trimmed();
            if (!trimmed.isEmpty()) {
                addDir(trimmed + QStringLiteral("/applications"));
            }
        }
    }

    addDir(QStringLiteral("/var/lib/flatpak/exports/share/applications"));
    addDir(QStringLiteral("/usr/local/share/applications"));
    addDir(QStringLiteral("/usr/share/applications"));

    return scanDesktopDirs(dirs, includeNoDisplay);
}

SystemActions::SystemActions(QObject* parent)
    : QObject(parent) {}

void SystemActions::launchDesktopApp(const InstalledApp& app, const QStringList& rawArgs) const {
    QStringList cleanArgs;
    cleanArgs.reserve(rawArgs.size());
    for (const QString& a : rawArgs) {
        if (!a.isEmpty()) cleanArgs.push_back(a);
    }

    const QStringList argv = parseDesktopExec(app.exec, cleanArgs);
    const QString workDir = resolveWorkingDir(app.workingDir);

    if (!argv.isEmpty()) {
        if (app.terminal) {
            const QStringList terms{
                qEnvironmentVariable("TERMINAL").trimmed(),
                QStringLiteral("ghostty"),
                QStringLiteral("kitty"),
                QStringLiteral("foot"),
                QStringLiteral("alacritty"),
                QStringLiteral("xterm"),
            };
            for (const QString& candidate : terms) {
                const QString bin = resolveExecutableCandidate(candidate);
                if (!bin.isEmpty()) {
                    QStringList fullArgs{QStringLiteral("-e")};
                    fullArgs.append(argv);
                    (void)QProcess::startDetached(bin, fullArgs, workDir);
                    return;
                }
            }
        }
        (void)QProcess::startDetached(argv.first(), argv.mid(1), workDir);
        return;
    }

    if (!app.id.isEmpty()) {
        if (const QString gl = QStandardPaths::findExecutable(QStringLiteral("gtk-launch")); !gl.isEmpty()) {
            QStringList args{app.id};
            args.append(cleanArgs);
            (void)QProcess::startDetached(gl, args);
        } else if (const QString exe = resolveExecutableCandidate(app.id); !exe.isEmpty()) {
            (void)QProcess::startDetached(exe, cleanArgs, workDir);
        }
    }
}

void SystemActions::launchDesktopApp(const InstalledApp& app, const QString& arg) const {
    launchDesktopApp(app, arg.isEmpty() ? QStringList{} : QStringList{arg});
}

void SystemActions::launchAppById(const QString& appId,
                                  const QString& execLine,
                                  const QString& workDir,
                                  bool terminal,
                                  const QStringList& args) const {
    InstalledApp app;
    app.id = appId;
    app.exec = execLine;
    app.workingDir = workDir;
    app.terminal = terminal;
    launchDesktopApp(app, args);
}

bool SystemActions::openPath(const QString& path) const {
    if (path.isEmpty()) return false;
    const QString xdgOpen = QStandardPaths::findExecutable(QStringLiteral("xdg-open"));
    if (xdgOpen.isEmpty()) return false;
    return QProcess::startDetached(xdgOpen, {path});
}

bool SystemActions::openTrash() const {
    return openPath(QStringLiteral("trash:///"));
}

bool SystemActions::movePathsToTrash(const QStringList& paths) const {
    const QString home = QDir::cleanPath(QDir::homePath());
    bool movedAny = false;
    for (const QString& raw : paths) {
        const QString p = QDir::cleanPath(raw.trimmed());
        if (p.isEmpty() || p == QLatin1String("/") || p == home) continue;
        if (!QFileInfo::exists(p) && !QFileInfo(p).isSymLink()) continue;
        if (QFile::moveToTrash(p)) movedAny = true;
    }
    return movedAny;
}

void SystemActions::runSessionAction(const QString& action) const {
    auto callLogin1 = [](const QString& method) {
        QDBusMessage msg = QDBusMessage::createMethodCall(
            QStringLiteral("org.freedesktop.login1"),
            QStringLiteral("/org/freedesktop/login1"),
            QStringLiteral("org.freedesktop.login1.Manager"),
            method);
        msg << false;
        (void)QDBusConnection::systemBus().asyncCall(msg);
    };

    if (action == QLatin1String("sleep") || action == QLatin1String("suspend")) {
        callLogin1(QStringLiteral("Suspend"));
    } else if (action == QLatin1String("restart") || action == QLatin1String("reboot")) {
        callLogin1(QStringLiteral("Reboot"));
    } else if (action == QLatin1String("shutdown") || action == QLatin1String("poweroff")) {
        callLogin1(QStringLiteral("PowerOff"));
    } else if (action == QLatin1String("lock")) {
        if (const QString lk = QStandardPaths::findExecutable(QStringLiteral("lerp-lock")); !lk.isEmpty()) {
            (void)QProcess::startDetached(lk, {});
        } else {
            (void)QProcess::startDetached(QStringLiteral("loginctl"), {QStringLiteral("lock-session")});
        }
    } else if (action == QLatin1String("logout")) {
        (void)QProcess::startDetached(QStringLiteral("hyprctl"),
                                      {QStringLiteral("dispatch"), QStringLiteral("hl.dsp.exit()")});
    } else if (action == QLatin1String("settings")) {
        openSettingsPage({});
    }
}

void SystemActions::openSettingsPage(const QString& page) const {
    QStringList args;
    if (!page.trimmed().isEmpty()) {
        args << QStringLiteral("--page") << page.trimmed();
    }
    if (const QString bin = QStandardPaths::findExecutable(QStringLiteral("lerp-settings")); !bin.isEmpty()) {
        (void)QProcess::startDetached(bin, args);
    } else {
        (void)QProcess::startDetached(QStringLiteral("gtk-launch"), {QStringLiteral("org.lerp.Settings")});
    }
}

void SystemActions::setNightLight(bool enabled, int tempKelvin) const {
    if (enabled) {
        const int clamped = std::clamp(tempKelvin, 1500, 6500);
        if (const QString bin = QStandardPaths::findExecutable(QStringLiteral("hyprsunset")); !bin.isEmpty()) {
            (void)QProcess::startDetached(bin, {QStringLiteral("-t"), QString::number(clamped)});
        }
    } else {
        (void)QProcess::startDetached(QStringLiteral("pkill"),
                                      {QStringLiteral("-x"), QStringLiteral("hyprsunset")});
    }
}

void SystemActions::setDefaultAudioSink(const QString& sinkName) const {
    if (sinkName.isEmpty()) return;
    (void)QProcess::startDetached(QStringLiteral("pactl"),
                                  {QStringLiteral("set-default-sink"), sinkName});
}

void SystemActions::setDefaultAudioSource(const QString& sourceName) const {
    if (sourceName.isEmpty()) return;
    (void)QProcess::startDetached(QStringLiteral("pactl"),
                                  {QStringLiteral("set-default-source"), sourceName});
}

void SystemActions::setSinkVolumePercent(int percent) const {
    const int clamped = std::clamp(percent, 0, 150);
    (void)QProcess::startDetached(QStringLiteral("pactl"),
                                  {QStringLiteral("set-sink-volume"),
                                   QStringLiteral("@DEFAULT_SINK@"),
                                   QStringLiteral("%1%").arg(clamped)});
}

void SystemActions::setSinkMuted(bool muted) const {
    (void)QProcess::startDetached(QStringLiteral("pactl"),
                                  {QStringLiteral("set-sink-mute"),
                                   QStringLiteral("@DEFAULT_SINK@"),
                                   muted ? QStringLiteral("1") : QStringLiteral("0")});
}

void SystemActions::applyWallpaper(const QString& path,
                                   const QString& monitor,
                                   const QString& customCmd) const {
    if (path.isEmpty()) return;

    const QString script = buildWallpaperCommandScript(customCmd);
    if (!script.isEmpty()) {
        QStringList args{QStringLiteral("-c"), script, QStringLiteral("lerp-wallpaper"), path};
        if (!monitor.trimmed().isEmpty()) {
            args.push_back(monitor.trimmed());
        }
        (void)QProcess::startDetached(QStringLiteral("/bin/sh"), args);
        return;
    }

    QStringList args{QStringLiteral("img"), path};
    if (!monitor.trimmed().isEmpty()) {
        args << QStringLiteral("-o") << monitor.trimmed();
    }
    args << QStringLiteral("--transition-type") << QStringLiteral("fade")
         << QStringLiteral("--transition-duration") << QStringLiteral("0.4");
    (void)QProcess::startDetached(QStringLiteral("awww"), args);
}

void SystemActions::openFileInEditorOrDefault(const QString& path) const {
    if (path.isEmpty()) return;
    if (openPath(path)) return;
    (void)QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void SystemActions::runDetachedTool(const QString& program,
                                    const QStringList& args,
                                    const QString& workDir) const {
    if (program.trimmed().isEmpty()) return;
    (void)QProcess::startDetached(program, args, resolveWorkingDir(workDir));
}

void SystemActions::compressFilesAsync(const QString& dirPath,
                                       const QString& baseName,
                                       const QStringList& itemNames,
                                       QObject* receiver,
                                       std::function<void(bool ok)> onDone) const {
    if (dirPath.isEmpty() || itemNames.isEmpty()) {
        if (onDone) onDone(false);
        return;
    }

    auto* proc = new QProcess(const_cast<SystemActions*>(this));
    const bool hasReceiver = (receiver != nullptr);
    QPointer<QObject> guard(receiver);

    const QString script = QStringLiteral(
        "d=\"$1\"; base=\"$2\"; shift 2; cd -- \"$d\" || exit 1; "
        "if command -v zip >/dev/null 2>&1; then "
        "  out=\"$base.zip\"; i=2; while [ -e \"$out\" ]; do out=\"$base $i.zip\"; i=$((i+1)); done; "
        "  zip -qr -- \"$out\" \"$@\"; "
        "else "
        "  out=\"$base.tar.gz\"; i=2; while [ -e \"$out\" ]; do out=\"$base $i.tar.gz\"; i=$((i+1)); done; "
        "  tar --force-local -czf \"./$out\" -- \"$@\"; "
        "fi");

    QStringList args;
    args.reserve(itemNames.size() + 4);
    args << QStringLiteral("-c") << script << QStringLiteral("lerp-compress") << dirPath << baseName;
    args.append(itemNames);

    QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                     this, [proc, hasReceiver, guard, onDone = std::move(onDone)](int code, QProcess::ExitStatus status) {
                         const bool ok = (status == QProcess::NormalExit && code == 0);
                         proc->deleteLater();
                         if (onDone && (!hasReceiver || !guard.isNull())) {
                             onDone(ok);
                         }
                     });
    QObject::connect(proc, &QProcess::errorOccurred,
                     this, [proc, guard](QProcess::ProcessError) {
                         if (proc->state() == QProcess::NotRunning) {
                             proc->deleteLater();
                         }
                     });
    proc->start(QStringLiteral("/bin/sh"), args);
}

void SystemActions::pickFolderAsync(QObject* receiver,
                                    std::function<void(const QString& path)> onDone) const {
    if (!onDone) return;

    QString program = QStandardPaths::findExecutable(QStringLiteral("zenity"));
    QStringList args;
    if (!program.isEmpty()) {
        args << QStringLiteral("--file-selection") << QStringLiteral("--directory")
             << QStringLiteral("--title=Choose a Folder");
    } else if (program = QStandardPaths::findExecutable(QStringLiteral("kdialog")); !program.isEmpty()) {
        args << QStringLiteral("--getexistingdirectory") << QDir::homePath();
    } else {
        onDone({});
        return;
    }

    auto* proc = new QProcess(const_cast<SystemActions*>(this));
    QPointer<QObject> guard(receiver);
    auto cb = std::make_shared<std::function<void(const QString&)>>(std::move(onDone));

    QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                     this, [proc, guard, cb](int code, QProcess::ExitStatus status) {
                         const QString out = (status == QProcess::NormalExit && code == 0)
                             ? QString::fromUtf8(proc->readAllStandardOutput()).trimmed()
                             : QString();
                         proc->deleteLater();
                         if (!guard.isNull() && *cb) {
                             (*cb)(out);
                         }
                     });
    QObject::connect(proc, &QProcess::errorOccurred,
                     this, [proc, guard, cb](QProcess::ProcessError) {
                         if (proc->state() == QProcess::NotRunning) {
                             proc->deleteLater();
                             if (!guard.isNull() && *cb) {
                                 (*cb)({});
                             }
                         }
                     });
    proc->start(program, args);
}

QByteArray SystemActions::readProcessComm(qint64 pid) const {
    if (pid <= 1) return {};
    QFile f(QStringLiteral("/proc/%1/comm").arg(pid));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.read(128).trimmed();
}

qint64 SystemActions::readProcessRssMb(qint64 pid) const {
    if (pid <= 1) return 0;
    QFile f(QStringLiteral("/proc/%1/statm").arg(pid));
    if (!f.open(QIODevice::ReadOnly)) return 0;
    const QList<QByteArray> parts = f.readAll().simplified().split(' ');
    if (parts.size() < 2) return 0;
    bool ok = false;
    const qint64 residentPages = parts[1].toLongLong(&ok);
    if (!ok || residentPages <= 0) return 0;
    static const qint64 pageSize = std::max<qint64>(4096, static_cast<qint64>(::sysconf(_SC_PAGESIZE)));
    const qint64 bytes = residentPages * pageSize;
    const qint64 mb = (bytes + (1048576 / 2)) / 1048576;
    return std::max<qint64>(1, mb);
}

bool SystemActions::isWifiRfkillBlocked() const {
    const QDir rfkillDir(QStringLiteral("/sys/class/rfkill"));
    if (!rfkillDir.exists()) return false;
    const QStringList entries = rfkillDir.entryList(QStringList{QStringLiteral("rfkill*")}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString& entry : entries) {
        QFile typeFile(rfkillDir.filePath(entry + QStringLiteral("/type")));
        if (!typeFile.open(QIODevice::ReadOnly)) continue;
        if (typeFile.readAll().trimmed() != "wlan") continue;
        QFile softFile(rfkillDir.filePath(entry + QStringLiteral("/soft")));
        if (softFile.open(QIODevice::ReadOnly) && softFile.readAll().trimmed() == "1") return true;
        QFile hardFile(rfkillDir.filePath(entry + QStringLiteral("/hard")));
        if (hardFile.open(QIODevice::ReadOnly) && hardFile.readAll().trimmed() == "1") return true;
    }
    return false;
}

} // namespace lerp::shell

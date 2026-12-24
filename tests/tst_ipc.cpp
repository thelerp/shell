#include "platform/IpcServer.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLocalSocket>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>

using namespace lerp::shell;

namespace {

QString sendRawIpc(const QString& socketPath, const QByteArray& line) {
    QLocalSocket sock;
    sock.connectToServer(socketPath);
    if (!sock.waitForConnected(2000)) {
        return {};
    }
    sock.write(line);
    sock.flush();

    QByteArray reply;
    const auto deadline = QDeadlineTimer(2000);
    while (!reply.contains('\n') && !deadline.hasExpired()) {
        QCoreApplication::processEvents();
        if (sock.waitForReadyRead(20)) {
            reply.append(sock.readAll());
        }
    }
    reply.append(sock.readAll());
    return QString::fromUtf8(reply).trimmed();
}

} // namespace

class TestIpcServer : public QObject {
    Q_OBJECT

private slots:
    void serverSocketPermissionsAndStaleCleanup();
    void pingCustomAndUnknownCommands();
    void preservesEmptyQuotedArguments();
    void targetsAndHelpIntrospection();
    void cliEndToEnd();
    void cliRichFeatures();
};

void TestIpcServer::serverSocketPermissionsAndStaleCleanup() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sockPath = dir.filePath(QStringLiteral("lerp-shell.sock"));

    // Leave a stale file behind to confirm cleanup on start().
    {
        QFile stale(sockPath);
        QVERIFY(stale.open(QIODevice::WriteOnly));
        stale.write("stale");
    }

    IpcServer server;
    QVERIFY(server.start(sockPath));
    QVERIFY(server.isListening());

    const QFileDevice::Permissions perms = QFileInfo(sockPath).permissions();
    QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
    QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
    QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
    QVERIFY(!perms.testFlag(QFileDevice::WriteGroup));
    QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
    QVERIFY(!perms.testFlag(QFileDevice::WriteOther));
}

void TestIpcServer::pingCustomAndUnknownCommands() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sockPath = dir.filePath(QStringLiteral("test.sock"));

    IpcServer server;
    server.registerHandler(QStringLiteral("dock"), QStringLiteral("pin"),
                           [](const QStringList& args) -> IpcResult {
                               if (args.isEmpty()) {
                                   return std::unexpected(QStringLiteral("missing app id"));
                               }
                               return QStringLiteral("pinned:") + args.join(u',');
                           });
    server.registerHandler(QStringLiteral("echo"), [](const QStringList& args) -> IpcResult {
        return args.join(u'|');
    });

    QVERIFY(server.start(sockPath));

    QCOMPARE(sendRawIpc(sockPath, "ping\n"), QStringLiteral("OK pong"));
    QCOMPARE(sendRawIpc(sockPath, "dock pin firefox\n"), QStringLiteral("OK pinned:firefox"));
    QCOMPARE(sendRawIpc(sockPath, "dock pin\n"), QStringLiteral("ERR missing app id"));
    QCOMPARE(sendRawIpc(sockPath, "echo \"hello world\" plain\n"),
             QStringLiteral("OK hello world|plain"));

    const QString unknown = sendRawIpc(sockPath, "bogus action\n");
    QVERIFY2(unknown.startsWith(QLatin1StringView("ERR unknown command:")), qPrintable(unknown));
}

void TestIpcServer::preservesEmptyQuotedArguments() {
    IpcServer server;
    QStringList captured;
    server.registerHandler(QStringLiteral("plugin"),
                           [&captured](const QStringList& args) -> IpcResult {
                               captured = args;
                               return QString::number(args.size());
                           });

    const IpcResult res = server.dispatchLine(QStringLiteral(R"(plugin settings set foo.bar key "")"));
    QVERIFY2(res.has_value(), qPrintable(res.has_value() ? QString() : res.error()));
    QCOMPARE(captured, (QStringList{
                           QStringLiteral("settings"),
                           QStringLiteral("set"),
                           QStringLiteral("foo.bar"),
                           QStringLiteral("key"),
                           QString(),
                       }));

    const IpcResult singleQuoted = server.dispatchLine(QStringLiteral("plugin '' mid \"\""));
    QVERIFY(singleQuoted.has_value());
    QCOMPARE(captured, (QStringList{
                           QString(),
                           QStringLiteral("mid"),
                           QString(),
                       }));
}

void TestIpcServer::targetsAndHelpIntrospection() {
    IpcServer server;
    server.registerHandler(
        QStringLiteral("zeta"),
        [](const QStringList&) -> IpcResult { return QStringLiteral("z"); });
    server.registerHandler(
        QStringLiteral("alpha"),
        [](const QStringList&) -> IpcResult { return QStringLiteral("a"); },
        QStringLiteral("Alpha test handler"));

    // Verify registeredTargets() is sorted by name and contains built-ins + custom handlers.
    const QVector<IpcTargetInfo> list = server.registeredTargets();
    QVERIFY(std::ranges::is_sorted(list, {}, &IpcTargetInfo::name));
    auto findInfo = [](const QVector<IpcTargetInfo>& items, const QString& name) -> const IpcTargetInfo* {
        for (const IpcTargetInfo& item : items) {
            if (item.name == name) return &item;
        }
        return nullptr;
    };
    const IpcTargetInfo* alphaInfo = findInfo(list, QStringLiteral("alpha"));
    QVERIFY(alphaInfo != nullptr);
    QCOMPARE(alphaInfo->description, QStringLiteral("Alpha test handler"));
    QVERIFY(findInfo(list, QStringLiteral("help")) != nullptr);
    QVERIFY(findInfo(list, QStringLiteral("ping")) != nullptr);
    QVERIFY(findInfo(list, QStringLiteral("targets")) != nullptr);
    const IpcTargetInfo* zetaInfo = findInfo(list, QStringLiteral("zeta"));
    QVERIFY(zetaInfo != nullptr);
    QVERIFY(zetaInfo->description.isEmpty());

    // Verify `targets` IPC returns compact JSON array matching registeredTargets().
    const IpcResult targetsRes = server.dispatchLine(QStringLiteral("targets"));
    QVERIFY2(targetsRes.has_value(),
             qPrintable(targetsRes.has_value() ? QString() : targetsRes.error()));
    QJsonParseError parseErr;
    const QJsonDocument targetsDoc = QJsonDocument::fromJson(targetsRes->toUtf8(), &parseErr);
    QCOMPARE(parseErr.error, QJsonParseError::NoError);
    QVERIFY(targetsDoc.isArray());
    const QJsonArray arr = targetsDoc.array();
    QCOMPARE(arr.size(), list.size());
    for (qsizetype i = 0; i < arr.size(); ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        QCOMPARE(obj.value(QStringLiteral("name")).toString(), list.at(i).name);
        QCOMPARE(obj.value(QStringLiteral("description")).toString(), list.at(i).description);
    }

    // Verify `help` with no args matches `targets`.
    const IpcResult helpAllRes = server.dispatchLine(QStringLiteral("help"));
    QVERIFY(helpAllRes.has_value());
    QCOMPARE(*helpAllRes, *targetsRes);

    // Verify `help <target>` returns description or error for unknown target.
    const IpcResult helpAlpha = server.dispatchLine(QStringLiteral("help alpha"));
    QVERIFY(helpAlpha.has_value());
    QCOMPARE(*helpAlpha, QStringLiteral("Alpha test handler"));

    const IpcResult helpTargets = server.dispatchLine(QStringLiteral("help targets"));
    QVERIFY(helpTargets.has_value());
    QCOMPARE(*helpTargets, QStringLiteral("List all registered IPC targets (shell + active plugins) as JSON"));

    const IpcResult helpUnknown = server.dispatchLine(QStringLiteral("help nonexistent"));
    QVERIFY(!helpUnknown.has_value());
    QCOMPARE(helpUnknown.error(), QStringLiteral("unknown target: nonexistent"));

    // Verify unregisterHandler removes target and its description.
    server.unregisterHandler(QStringLiteral("alpha"));
    QVERIFY(!server.hasHandler(QStringLiteral("alpha")));
    QVERIFY(findInfo(server.registeredTargets(), QStringLiteral("alpha")) == nullptr);
    const IpcResult helpRemoved = server.dispatchLine(QStringLiteral("help alpha"));
    QVERIFY(!helpRemoved.has_value());
    QCOMPARE(helpRemoved.error(), QStringLiteral("unknown target: alpha"));
}

void TestIpcServer::cliEndToEnd() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sockPath = dir.filePath(QStringLiteral("cli.sock"));

    IpcServer server;
    server.registerHandler(QStringLiteral("dock"), QStringLiteral("pin"),
                           [](const QStringList& args) -> IpcResult {
                               return QStringLiteral("ok:") + args.join(u' ');
                           });
    QVERIFY(server.start(sockPath));

    auto runCli = [&](const QStringList& args, int& exitCode, QString& out, QString& err) {
        QProcess proc;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        if (!env.value(QStringLiteral("LC_ALL")).contains(u"UTF-8", Qt::CaseInsensitive) &&
            !env.value(QStringLiteral("LANG")).contains(u"UTF-8", Qt::CaseInsensitive)) {
            env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
        }
        proc.setProcessEnvironment(env);
        proc.start(QStringLiteral(LERP_SHELL_CTL_PATH), args);
        QVERIFY(proc.waitForStarted(2000));
        QTRY_VERIFY_WITH_TIMEOUT(proc.state() == QProcess::NotRunning, 3000);
        exitCode = proc.exitCode();
        out = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        err = QString::fromUtf8(proc.readAllStandardError()).trimmed();
    };

    int code = -1;
    QString out, err;

    runCli({QStringLiteral("--socket"), sockPath, QStringLiteral("ping")}, code, out, err);
    QCOMPARE(code, 0);
    QCOMPARE(out, QStringLiteral("pong"));
    QVERIFY(err.isEmpty());

    runCli({QStringLiteral("--socket"), sockPath, QStringLiteral("dock"), QStringLiteral("pin"),
            QStringLiteral("org.mozilla.firefox")},
           code, out, err);
    QCOMPARE(code, 0);
    QCOMPARE(out, QStringLiteral("ok:org.mozilla.firefox"));

    runCli({QStringLiteral("--socket"), sockPath, QStringLiteral("missing"), QStringLiteral("cmd")},
           code, out, err);
    QCOMPARE(code, 1);
    QVERIFY(err.contains(QLatin1StringView("unknown command")));

    runCli({QStringLiteral("--socket"), dir.filePath(QStringLiteral("no-such.sock")),
            QStringLiteral("ping")},
           code, out, err);
    QCOMPARE(code, 2);
}

void TestIpcServer::cliRichFeatures() {
    auto runCli = [](const QStringList& args, int& exitCode, QString& out, QString& err) {
        QProcess proc;
        proc.start(QStringLiteral(LERP_SHELL_CTL_PATH), args);
        QVERIFY(proc.waitForStarted(2000));
        QTRY_VERIFY_WITH_TIMEOUT(proc.state() == QProcess::NotRunning, 3000);
        exitCode = proc.exitCode();
        out = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        err = QString::fromUtf8(proc.readAllStandardError()).trimmed();
    };

    int code = -1;
    QString out;
    QString err;

    // --help
    runCli({QStringLiteral("--help")}, code, out, err);
    QCOMPARE(code, 0);
    QVERIFY2(!out.isEmpty(), qPrintable(err));
    QVERIFY2(out.contains(QLatin1StringView("lerp-shell-ctl"), Qt::CaseInsensitive)
                 || out.contains(QLatin1StringView("usage"), Qt::CaseInsensitive),
             qPrintable(out));

    // --version
    runCli({QStringLiteral("--version")}, code, out, err);
    QCOMPARE(code, 0);
    QVERIFY2(out.contains(QLatin1StringView("1.0.0")), qPrintable(out));

    // --json ping against a live IpcServer
    QTemporaryDir sockDir;
    QVERIFY(sockDir.isValid());
    const QString sockPath = sockDir.filePath(QStringLiteral("rich.sock"));
    IpcServer server;
    QVERIFY(server.start(sockPath));

    runCli({QStringLiteral("--socket"), sockPath, QStringLiteral("--json"), QStringLiteral("ping")},
           code, out, err);
    QCOMPARE(code, 0);
    QJsonParseError parseErr;
    const QJsonDocument jsonDoc = QJsonDocument::fromJson(out.toUtf8(), &parseErr);
    QVERIFY2(parseErr.error == QJsonParseError::NoError && jsonDoc.isObject(), qPrintable(out));
    QVERIFY2(jsonDoc.object().value(QStringLiteral("ok")).toBool(), qPrintable(out));
    QVERIFY2(out.contains(QLatin1StringView("pong")), qPrintable(out));

    // completions bash | zsh | fish
    for (const QString& shell : {QStringLiteral("bash"), QStringLiteral("zsh"), QStringLiteral("fish")}) {
        runCli({QStringLiteral("completions"), shell}, code, out, err);
        QVERIFY2(code == 0, qPrintable(QString(shell + QStringLiteral(": ") + err)));
        QVERIFY2(!out.isEmpty(), qPrintable(shell));
        QVERIFY2(out.contains(QLatin1StringView("lerp-shell-ctl")), qPrintable(out));
    }

    // plugins new bench.demo <tmpDir>
    QTemporaryDir scaffoldParent;
    QVERIFY(scaffoldParent.isValid());
    const QString targetDir = scaffoldParent.filePath(QStringLiteral("bench-demo"));
    runCli({QStringLiteral("plugins"), QStringLiteral("new"), QStringLiteral("bench.demo"), targetDir},
           code, out, err);
    QVERIFY2(code == 0, qPrintable(QString(err + QStringLiteral(" | ") + out)));

    QDir rootDir(targetDir);
    if (!QFileInfo::exists(rootDir.filePath(QStringLiteral("manifest.json")))
        && QFileInfo::exists(rootDir.filePath(QStringLiteral("bench.demo/manifest.json")))) {
        rootDir.setPath(rootDir.filePath(QStringLiteral("bench.demo")));
    }
    const QString manifestPath = rootDir.filePath(QStringLiteral("manifest.json"));
    const QString cmakePath = rootDir.filePath(QStringLiteral("CMakeLists.txt"));
    const QString pluginCppPath = rootDir.filePath(QStringLiteral("Plugin.cpp"));
    QVERIFY2(QFileInfo::exists(manifestPath), qPrintable(manifestPath));
    QVERIFY2(QFileInfo::exists(cmakePath), qPrintable(cmakePath));
    QVERIFY2(QFileInfo::exists(pluginCppPath), qPrintable(pluginCppPath));

    QFile mf(manifestPath);
    QVERIFY(mf.open(QIODevice::ReadOnly));
    const QJsonDocument mfDoc = QJsonDocument::fromJson(mf.readAll(), &parseErr);
    QCOMPARE(parseErr.error, QJsonParseError::NoError);
    QVERIFY(mfDoc.isObject());
    QCOMPARE(mfDoc.object().value(QStringLiteral("id")).toString(), QStringLiteral("bench.demo"));
}

QTEST_MAIN(TestIpcServer)
#include "tst_ipc.moc"

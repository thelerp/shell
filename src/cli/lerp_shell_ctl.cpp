#include "cli/CliCommon.hpp"
#include "plugins/PluginElfAbi.hpp"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalSocket>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QtGlobal>

#include <algorithm>
#include <cstdio>

namespace lerp::shell::cli {

using namespace Qt::StringLiterals;

QString defaultSocketPath() {
    if (const QString overridePath = qEnvironmentVariable("LERP_SHELL_SOCKET");
        !overridePath.isEmpty()) {
        return overridePath;
    }
    const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    return runtimeDir.isEmpty() ? u"/tmp/lerp-shell.sock"_s
                                : QString(runtimeDir + u"/lerp-shell.sock"_s);
}

QString quoteArg(const QString& arg) {
    bool needsQuote = arg.isEmpty();
    for (const QChar ch : arg) {
        if (ch.isSpace() || ch == u'"' || ch == u'\'' || ch == u'\\') {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote) {
        return arg;
    }
    QString out = u"\""_s;
    for (const QChar ch : arg) {
        if (ch == u'"' || ch == u'\\') {
            out.append(u'\\');
        }
        out.append(ch);
    }
    out.append(u'"');
    return out;
}

IpcCallResult sendIpcCommand(const QString& socketPath, const QStringList& rawArgs, int timeoutMs) {
    IpcCallResult res;
    QLocalSocket socket;
    socket.connectToServer(socketPath);
    if (!socket.waitForConnected(timeoutMs)) {
        res.error = u"failed to connect to %1: %2"_s.arg(socketPath, socket.errorString());
        res.exitCode = 2;
        return res;
    }

    QStringList quoted;
    quoted.reserve(rawArgs.size());
    for (const QString& arg : rawArgs) {
        QString wireArg = arg;
        // Compact multiline JSON payloads so indented preset files traverse the line-oriented IPC safely.
        if (wireArg.contains(u'\n') || wireArg.contains(u'\r')) {
            const QString trimmed = wireArg.trimmed();
            if (trimmed.startsWith(u'{') || trimmed.startsWith(u'[')) {
                QJsonParseError err{};
                const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
                if (err.error == QJsonParseError::NoError) {
                    wireArg = QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
                }
            }
            wireArg.replace(u'\r', u' ');
            wireArg.replace(u'\n', u' ');
        }
        quoted.push_back(quoteArg(wireArg));
    }
    const QByteArray wire = quoted.join(u' ').toUtf8() + '\n';
    socket.write(wire);

    QDeadlineTimer writeDeadline(timeoutMs);
    while (socket.bytesToWrite() > 0 && !writeDeadline.hasExpired()) {
        const qint64 rem = std::max<qint64>(1, writeDeadline.remainingTime());
        if (!socket.waitForBytesWritten(static_cast<int>(rem))) {
            break;
        }
    }
    if (socket.bytesToWrite() > 0) {
        res.error = u"write failed: %1"_s.arg(socket.errorString());
        res.exitCode = 2;
        return res;
    }

    QByteArray response;
    QDeadlineTimer readDeadline(timeoutMs);
    while (!response.contains('\n') && !readDeadline.hasExpired()) {
        if (socket.bytesAvailable() > 0) {
            response.append(socket.readAll());
            continue;
        }
        if (socket.state() == QLocalSocket::UnconnectedState) {
            break;
        }
        const qint64 rem = std::max<qint64>(1, readDeadline.remainingTime());
        if (!socket.waitForReadyRead(static_cast<int>(rem))) {
            response.append(socket.readAll());
            break;
        }
        response.append(socket.readAll());
    }
    if (socket.bytesAvailable() > 0) {
        response.append(socket.readAll());
    }

    if (response.isEmpty()) {
        res.error = readDeadline.hasExpired()
            ? u"timed out waiting for response (%1 ms)"_s.arg(timeoutMs)
            : u"empty response from %1 (%2)"_s.arg(socketPath, socket.errorString());
        res.exitCode = 2;
        return res;
    }

    const qsizetype nl = response.indexOf('\n');
    QByteArray firstLine = (nl >= 0) ? response.left(nl) : response;
    while (firstLine.endsWith('\r')) {
        firstLine.chop(1);
    }
    const QString line = QString::fromUtf8(firstLine);

    res.transportOk = true;
    if (line == u"OK" || line == u"OK ") {
        res.ok = true;
        res.exitCode = 0;
        return res;
    }
    if (line.startsWith(u"OK ")) {
        res.ok = true;
        res.payload = line.sliced(3);
        res.exitCode = 0;
        return res;
    }
    if (line.startsWith(u"ERR ")) {
        res.ok = false;
        res.error = line.sliced(4);
        res.exitCode = 1;
        return res;
    }

    res.transportOk = false;
    res.error = u"malformed response: %1"_s.arg(line.trimmed());
    res.exitCode = 2;
    return res;
}

// Local service subcommands: `restart` & `logs`

namespace {

int handleRestart(const CliOptions& opts) {
    QProcess proc;
    proc.start(u"systemctl"_s, {u"--user"_s, u"restart"_s, u"lerp-shell.service"_s});
    if (!proc.waitForStarted(opts.timeoutMs)) {
        emitError(opts.outputMode, u"failed to start systemctl: "_s + proc.errorString(), true);
        return 1;
    }
    if (!proc.waitForFinished(std::max(opts.timeoutMs, 10000))) {
        proc.kill();
        emitError(opts.outputMode, u"systemctl restart lerp-shell.service timed out"_s, true);
        return 1;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const QString errOut = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        emitError(opts.outputMode,
                  errOut.isEmpty()
                      ? u"systemctl restart lerp-shell.service failed (exit %1)"_s.arg(proc.exitCode())
                      : u"systemctl restart lerp-shell.service failed: "_s + errOut,
                  true);
        return 1;
    }

    QElapsedTimer readyTimer;
    readyTimer.start();
    bool ready = false;
    while (readyTimer.elapsed() < kRestartPollBudgetMs) {
        const qint64 remaining = kRestartPollBudgetMs - readyTimer.elapsed();
        const int attemptTimeout = static_cast<int>(std::clamp<qint64>(remaining, 25, 200));
        const IpcCallResult ping = sendIpcCommand(opts.socketPath, {u"ping"_s}, attemptTimeout);
        if (ping.ok && ping.payload == u"pong") {
            ready = true;
            break;
        }
        const qint64 afterAttempt = kRestartPollBudgetMs - readyTimer.elapsed();
        if (afterAttempt <= 0) break;
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(kRestartPollIntervalMs, afterAttempt)));
    }

    if (!ready) {
        emitError(opts.outputMode,
                  u"lerp-shell.service restarted, but IPC socket %1 did not respond within %2 ms"_s
                      .arg(opts.socketPath).arg(kRestartPollBudgetMs),
                  true);
        return 1;
    }

    const qint64 readyMs = readyTimer.elapsed();
    if (opts.outputMode == OutputMode::Json) {
        writeLine(stdout, formatJsonCompact(QJsonObject{
            {u"ok"_s, true},
            {u"status"_s, u"restarted"_s},
            {u"readyMs"_s, readyMs},
            {u"socket"_s, opts.socketPath},
        }));
    } else if (opts.outputMode == OutputMode::Pretty) {
        writeLine(stdout, formatJsonPretty(QJsonValue(QJsonObject{
            {u"ok"_s, true},
            {u"status"_s, u"restarted"_s},
            {u"readyMs"_s, readyMs},
            {u"socket"_s, opts.socketPath},
        })));
    } else if (opts.outputMode == OutputMode::Raw) {
        writeLine(stdout, u"ok"_s);
    } else {
        const bool color = useAnsiColor();
        writeLine(stdout, styled(u"lerp-shell restarted"_s, kAnsiGreen, color)
                              + u" and ready in %1 ms"_s.arg(readyMs));
    }
    return 0;
}

int handleLogs(const CliOptions& opts, const QStringList& args) {
    int lines = 40;
    bool follow = false;

    for (qsizetype i = 1; i < args.size(); ++i) {
        const QString& a = args[i];
        if (a == u"-f" || a == u"--follow") {
            follow = true;
        } else if (a == u"-n" || a == u"--lines") {
            if (i + 1 >= args.size()) {
                emitError(opts.outputMode, u"logs: missing value for "_s + a, true);
                return 2;
            }
            bool ok = false;
            const int parsed = args[++i].toInt(&ok);
            if (!ok || parsed <= 0) {
                emitError(opts.outputMode, u"logs: invalid line count: "_s + args[i], true);
                return 2;
            }
            lines = parsed;
        } else if (a.startsWith(u"-n") && a.size() > 2) {
            bool ok = false;
            const int parsed = a.sliced(2).toInt(&ok);
            if (!ok || parsed <= 0) {
                emitError(opts.outputMode, u"logs: invalid line count: "_s + a.sliced(2), true);
                return 2;
            }
            lines = parsed;
        } else if (a.startsWith(u"--lines=")) {
            bool ok = false;
            const int parsed = a.sliced(8).toInt(&ok);
            if (!ok || parsed <= 0) {
                emitError(opts.outputMode, u"logs: invalid line count: "_s + a.sliced(8), true);
                return 2;
            }
            lines = parsed;
        } else {
            emitError(opts.outputMode, u"logs: unknown option: "_s + a, true);
            return 2;
        }
    }

    QStringList jArgs{u"--user"_s, u"-u"_s, u"lerp-shell.service"_s, u"-n"_s, QString::number(lines)};
    if (follow) {
        jArgs << u"-f"_s;
    } else {
        jArgs << u"--no-pager"_s;
    }

    QProcess proc;
    proc.setProcessChannelMode(QProcess::ForwardedChannels);
    proc.setInputChannelMode(QProcess::ForwardedInputChannel);
    proc.start(u"journalctl"_s, jArgs);
    if (!proc.waitForStarted(opts.timeoutMs)) {
        emitError(opts.outputMode, u"failed to start journalctl: "_s + proc.errorString(), true);
        return 1;
    }
    proc.waitForFinished(-1);
    return proc.exitStatus() == QProcess::NormalExit ? proc.exitCode() : 1;
}

} // namespace

} // namespace lerp::shell::cli

int main(int argc, char* argv[]) {
    using namespace lerp::shell::cli;
    using namespace Qt::StringLiterals;

    QCoreApplication app(argc, argv);
    const QStringList rawArgs = app.arguments().mid(1);

    CliOptions opts;
    opts.socketPath = defaultSocketPath();
    QStringList cmdArgs;

    bool parsingFlags = true;
    for (qsizetype i = 0; i < rawArgs.size(); ++i) {
        const QString& arg = rawArgs[i];
        if (!parsingFlags) {
            cmdArgs.push_back(arg);
            continue;
        }
        if (arg == u"--") {
            parsingFlags = false;
            continue;
        }
        if (!arg.startsWith(u'-') || arg == u"-") {
            parsingFlags = false;
            cmdArgs.push_back(arg);
            continue;
        }
        if (arg == u"-h" || arg == u"--help") {
            opts.showHelp = true;
        } else if (arg == u"-v" || arg == u"--version") {
            opts.showVersion = true;
        } else if (arg == u"--json") {
            opts.outputMode = OutputMode::Json;
        } else if (arg == u"--pretty") {
            opts.outputMode = OutputMode::Pretty;
        } else if (arg == u"--raw") {
            opts.outputMode = OutputMode::Raw;
        } else if (arg == u"-s" || arg == u"--socket") {
            if (i + 1 >= rawArgs.size()) {
                emitError(opts.outputMode, u"missing argument for "_s + arg, true);
                return 2;
            }
            opts.socketPath = rawArgs[++i];
        } else if (arg.startsWith(u"--socket=")) {
            opts.socketPath = arg.sliced(9);
        } else if (arg == u"-t" || arg == u"--timeout") {
            if (i + 1 >= rawArgs.size()) {
                emitError(opts.outputMode, u"missing argument for "_s + arg, true);
                return 2;
            }
            bool ok = false;
            const int parsed = rawArgs[++i].toInt(&ok);
            if (!ok) {
                emitError(opts.outputMode, u"invalid timeout value: "_s + rawArgs[i], true);
                return 2;
            }
            opts.timeoutMs = std::clamp(parsed, kMinTimeoutMs, kMaxTimeoutMs);
        } else if (arg.startsWith(u"--timeout=")) {
            bool ok = false;
            const int parsed = arg.sliced(10).toInt(&ok);
            if (!ok) {
                emitError(opts.outputMode, u"invalid timeout value: "_s + arg.sliced(10), true);
                return 2;
            }
            opts.timeoutMs = std::clamp(parsed, kMinTimeoutMs, kMaxTimeoutMs);
        } else {
            emitError(opts.outputMode, u"unknown option: "_s + arg + u" (try --help)"_s, true);
            return 2;
        }
    }

    if (opts.showHelp) {
        printMainHelp();
        return 0;
    }

    if (opts.showVersion) {
        using lerp::shell::plugin::kPluginElfAbiVersion;
        if (opts.outputMode == OutputMode::Json) {
            writeLine(stdout, formatJsonCompact(QJsonObject{
                {u"name"_s, u"lerp-shell-ctl"_s},
                {u"version"_s, QString(kCliVersion)},
                {u"qt"_s, QString::fromLatin1(QT_VERSION_STR)},
                {u"pluginAbi"_s, static_cast<qint64>(kPluginElfAbiVersion)},
            }));
        } else if (opts.outputMode == OutputMode::Pretty) {
            writeLine(stdout, formatJsonPretty(QJsonValue(QJsonObject{
                {u"name"_s, u"lerp-shell-ctl"_s},
                {u"version"_s, QString(kCliVersion)},
                {u"qt"_s, QString::fromLatin1(QT_VERSION_STR)},
                {u"pluginAbi"_s, static_cast<qint64>(kPluginElfAbiVersion)},
            })));
        } else {
            writeLine(stdout, u"lerp-shell-ctl %1 (Qt %2, Plugin ABI v%3)"_s
                                  .arg(kCliVersion, QString::fromLatin1(QT_VERSION_STR))
                                  .arg(kPluginElfAbiVersion));
        }
        return 0;
    }

    if (cmdArgs.isEmpty()) {
        emitError(opts.outputMode,
                  u"Usage: lerp-shell-ctl [OPTIONS] <command> [args...]\nRun 'lerp-shell-ctl --help' for all commands."_s,
                  false);
        return 2;
    }

    const QString cmd0 = cmdArgs[0].toLower();
    const QString cmd1 = cmdArgs.value(1).toLower();

    // Convenience: `<topic> --help` / `<topic> -h` for documented help topics.
    if (cmdArgs.size() == 2 && (cmd1 == u"-h" || cmd1 == u"--help")) {
        if (const auto topicHelp = helpForTopic(cmd0)) {
            writeOut(stdout, *topicHelp);
            return 0;
        }
    }

    // Built-in local subcommands (work even if lerp-shell is stopped).
    if (cmd0 == u"help") {
        return handleHelp(opts, cmdArgs);
    }
    if (cmd0 == u"restart") {
        return handleRestart(opts);
    }
    if (cmd0 == u"logs") {
        return handleLogs(opts, cmdArgs);
    }
    if (cmd0 == u"completions") {
        return handleCompletions(opts, cmdArgs);
    }
    if ((cmd0 == u"plugins" || cmd0 == u"plugin") && cmd1 == u"inspect") {
        return handlePluginsInspect(opts, cmdArgs);
    }
    if ((cmd0 == u"plugins" || cmd0 == u"plugin") && cmd1 == u"new") {
        return handlePluginsNew(opts, cmdArgs);
    }
    if ((cmd0 == u"plugins" || cmd0 == u"plugin") && cmd1 == u"install") {
        return handlePluginsInstall(opts, cmdArgs);
    }
    if ((cmd0 == u"plugins" || cmd0 == u"plugin") && cmd1 == u"add") {
        return handlePluginsAdd(opts, cmdArgs);
    }
    if ((cmd0 == u"plugins" || cmd0 == u"plugin") && cmd1 == u"update") {
        return handlePluginsUpdate(opts, cmdArgs);
    }
    if ((cmd0 == u"plugins" || cmd0 == u"plugin") && cmd1 == u"remove") {
        return handlePluginsRemove(opts, cmdArgs);
    }

    // Forward to lerp-shell IPC server.
    const IpcCallResult res = sendIpcCommand(opts.socketPath, cmdArgs, opts.timeoutMs);
    if (!res.ok) {
        emitError(opts.outputMode, res.error, !res.transportOk);
        return res.exitCode;
    }

    emitIpcSuccess(opts.outputMode, cmdArgs, res.payload);
    return 0;
}

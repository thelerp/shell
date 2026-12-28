#include "cli/CliCommon.hpp"
#include "plugins/PluginElfAbi.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QString>
#include <QStringList>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QtGlobal>

#include <cstdint>
#include <unistd.h>
#include <utility>
#include <vector>

namespace lerp::shell::cli {

using namespace Qt::StringLiterals;

// Offline ELF64 .note.lerp.abi inspector (shared with PluginHost via PluginElfAbi.hpp)

namespace {

using ElfAbiStatus = lerp::shell::plugin::ElfAbiCheckResult::Status;

[[nodiscard]] QString elfAbiStatusString(ElfAbiStatus st) {
    switch (st) {
    case ElfAbiStatus::Valid: return u"valid"_s;
    case ElfAbiStatus::Mismatch: return u"mismatch"_s;
    case ElfAbiStatus::MissingNote: return u"missing_note"_s;
    case ElfAbiStatus::InvalidElf: return u"invalid_elf"_s;
    }
    return u"invalid_elf"_s;
}

} // namespace

int handlePluginsInspect(const CliOptions& opts, const QStringList& args) {
    if (args.size() < 3) {
        emitError(opts.outputMode, u"usage: lerp-shell-ctl plugins inspect <path.so>"_s, true);
        return 2;
    }

    using lerp::shell::plugin::kPluginElfAbiVersion;
    using lerp::shell::plugin::kPluginElfApiSignature;
    const QString path = args[2];
    const auto res = lerp::shell::plugin::inspectPluginElfAbi(path, kPluginElfApiSignature);
    const QString detail = (res.status == ElfAbiStatus::Valid && res.error.isEmpty())
        ? u"ELF ABI note matches host"_s
        : res.error;
    const auto hexSig = [](std::uint32_t sig) {
        return u"0x%1"_s.arg(QString::number(sig, 16).rightJustified(8, u'0'));
    };
    const QJsonObject hostObj{
        {u"abiVersion"_s, static_cast<qint64>(kPluginElfAbiVersion)},
        {u"qtMajor"_s, QT_VERSION_MAJOR},
        {u"qtMinor"_s, QT_VERSION_MINOR},
        {u"apiSignature"_s, hexSig(kPluginElfApiSignature)},
    };
    QJsonObject jsonObj{
        {u"status"_s, elfAbiStatusString(res.status)},
        {u"path"_s, path},
        {u"abiVersion"_s, res.hasInfo ? QJsonValue(static_cast<qint64>(res.info.abiVersion)) : QJsonValue(QJsonValue::Null)},
        {u"qtMajor"_s, res.hasInfo ? QJsonValue(static_cast<qint64>(res.info.qtMajor)) : QJsonValue(QJsonValue::Null)},
        {u"qtMinor"_s, res.hasInfo ? QJsonValue(static_cast<qint64>(res.info.qtMinor)) : QJsonValue(QJsonValue::Null)},
        {u"apiSignature"_s, res.hasInfo ? QJsonValue(hexSig(res.info.apiSignature)) : QJsonValue(QJsonValue::Null)},
        {u"host"_s, hostObj},
    };
    if (!detail.isEmpty()) {
        jsonObj.insert(u"detail"_s, detail);
    }

    const int exitCode = (res.status == ElfAbiStatus::Valid || res.status == ElfAbiStatus::MissingNote) ? 0 : 1;

    if (opts.outputMode == OutputMode::Json || (opts.outputMode == OutputMode::Auto && !stdoutIsTty())
        || opts.outputMode == OutputMode::Raw) {
        writeLine(stdout, formatJsonCompact(jsonObj));
        return exitCode;
    }
    if (opts.outputMode == OutputMode::Pretty) {
        writeLine(stdout, formatJsonPretty(QJsonValue(jsonObj)));
        return exitCode;
    }

    const bool color = useAnsiColor();
    const char* statusColor = kAnsiRed;
    QString statusLabel = elfAbiStatusString(res.status);
    if (res.status == ElfAbiStatus::Valid) {
        statusColor = kAnsiGreen;
    } else if (res.status == ElfAbiStatus::MissingNote) {
        statusColor = kAnsiYellow;
        statusLabel = u"missing_note (warning)"_s;
    }

    std::vector<std::pair<QString, Cell>> rows;
    rows.push_back({u"Status"_s, {statusLabel, statusColor}});
    rows.push_back({u"Path"_s, {path, nullptr}});
    if (res.hasInfo) {
        rows.push_back({u"Plugin ABI"_s,
                        {u"v%1 (host v%2)"_s.arg(res.info.abiVersion).arg(kPluginElfAbiVersion),
                         res.info.abiVersion == kPluginElfAbiVersion ? kAnsiGreen : kAnsiRed}});
        rows.push_back({u"Plugin Qt"_s,
                        {u"%1.%2 (host %3.%4)"_s.arg(res.info.qtMajor).arg(res.info.qtMinor)
                             .arg(QT_VERSION_MAJOR).arg(QT_VERSION_MINOR),
                         (res.info.qtMajor == static_cast<std::uint32_t>(QT_VERSION_MAJOR)
                          && res.info.qtMinor <= static_cast<std::uint32_t>(QT_VERSION_MINOR))
                             ? kAnsiGreen : kAnsiRed}});
        rows.push_back({u"API Signature"_s,
                        {u"%1 (host %2)"_s.arg(hexSig(res.info.apiSignature), hexSig(kPluginElfApiSignature)),
                         res.info.apiSignature == kPluginElfApiSignature ? kAnsiGreen : kAnsiRed}});
    } else {
        rows.push_back({u"Host Expected"_s,
                        {u"ABI v%1, Qt %2.%3, API %4"_s
                             .arg(kPluginElfAbiVersion).arg(QT_VERSION_MAJOR)
                             .arg(QT_VERSION_MINOR).arg(hexSig(kPluginElfApiSignature)),
                         kAnsiDim}});
    }
    if (!detail.isEmpty()) {
        rows.push_back({u"Detail"_s, {detail, statusColor}});
    }
    renderKeyValueSummary(rows, color);
    return exitCode;
}

// Plugin scaffolder (`plugins new <plugin-id> [target-dir]`)

namespace {

bool isValidScaffoldPluginId(const QString& id) {
    if (id.isEmpty() || id.contains(u"..") || id.contains(u'/') || id.contains(u'\\')) {
        return false;
    }
    // Must match PluginRegistry::isValidPluginId exactly.
    static const QRegularExpression re(uR"(\A[a-z0-9]+(?:\.[a-z0-9-]+)+\z)"_s);
    return re.match(id).hasMatch();
}

QString pluginIdToSlug(const QString& id) {
    QString slug = id;
    slug.replace(u'.', u'_');
    slug.replace(u'-', u'_');
    return slug;
}

QString pluginIdToDisplayName(const QString& id) {
    const QString tail = id.section(u'.', -1);
    const QStringList parts = tail.split(QRegularExpression(u"[-_]+"_s), Qt::SkipEmptyParts);
    QStringList titled;
    for (QString part : parts) {
        if (!part.isEmpty()) {
            part[0] = part[0].toUpper();
            titled << part;
        }
    }
    return titled.isEmpty() ? u"Sample Plugin"_s : titled.join(u' ');
}

QString pluginIdToClassName(const QString& id) {
    const QStringList parts = id.split(QRegularExpression(u"[._-]+"_s), Qt::SkipEmptyParts);
    QString cls;
    for (QString part : parts) {
        if (!part.isEmpty()) {
            part[0] = part[0].toUpper();
            cls.append(part);
        }
    }
    if (cls.isEmpty() || !cls.front().isLetter()) {
        cls.prepend(u"Custom"_s);
    }
    if (!cls.endsWith(u"Plugin")) {
        cls.append(u"Plugin"_s);
    }
    return cls;
}

bool writeTextFile(const QString& path, const QString& content, QString* errorOut) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = u"failed to write %1: %2"_s.arg(path, f.errorString());
        return false;
    }
    const QByteArray bytes = content.toUtf8();
    if (f.write(bytes) != bytes.size()) {
        if (errorOut) *errorOut = u"incomplete write to %1"_s.arg(path);
        return false;
    }
    return true;
}

} // namespace

int handlePluginsNew(const CliOptions& opts, const QStringList& args) {
    if (args.size() < 3) {
        emitError(opts.outputMode, u"usage: lerp-shell-ctl plugins new <plugin-id> [target-dir]"_s, true);
        return 2;
    }

    const QString pluginId = args[2].trimmed();
    if (!isValidScaffoldPluginId(pluginId)) {
        emitError(opts.outputMode,
                  u"invalid plugin id '%1' (must be lowercase alphanumeric/dot/dash/underscore with at least one '.', e.g. acme.clock)"_s
                      .arg(pluginId),
                  true);
        return 2;
    }
    if (pluginId.startsWith(u"lerp.")) {
        emitError(opts.outputMode,
                  u"plugin id '%1' uses reserved 'lerp.' prefix (choose your own reverse-DNS namespace, e.g. acme.clock)"_s
                      .arg(pluginId),
                  true);
        return 2;
    }

    const QString targetDir = (args.size() >= 4 && !args[3].trimmed().isEmpty())
        ? args[3].trimmed()
        : QString(u"./"_s + pluginId);

    const QFileInfo targetInfo(targetDir);
    if (targetInfo.exists()) {
        if (!targetInfo.isDir()) {
            emitError(opts.outputMode, u"target path exists and is not a directory: "_s + targetDir, true);
            return 1;
        }
        const QDir existing(targetDir);
        if (!existing.entryList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden).isEmpty()) {
            emitError(opts.outputMode, u"refusing to overwrite non-empty directory: "_s + targetDir, true);
            return 1;
        }
    } else if (!QDir().mkpath(targetDir)) {
        emitError(opts.outputMode, u"failed to create directory: "_s + targetDir, true);
        return 1;
    }

    const QString slug = pluginIdToSlug(pluginId);
    const QString displayName = pluginIdToDisplayName(pluginId);
    const QString className = pluginIdToClassName(pluginId);
    const QString libName = u"lib%1.so"_s.arg(slug);
    const QDir dir(targetDir);

    QString manifestContent = uR"({
  "schemaVersion": 1,
  "apiVersion": 1,
  "id": "@PLUGIN_ID@",
  "name": "@DISPLAY_NAME@",
  "description": "Custom shell plugin",
  "version": "1.0.0",
  "author": "Author",
  "license": "MIT",
  "library": "@LIB_NAME@",
  "kinds": ["bar-widget", "panel"],
  "capabilities": [],
  "barWidget": {
    "displayName": "@DISPLAY_NAME@",
    "defaultSection": "rightBegin",
    "defaultIndex": 10
  },
  "panel": {
    "width": 280,
    "height": 180,
    "style": "popover"
  },
  "settings": {
    "defaults": {
      "label": "@DISPLAY_NAME@",
      "step": 1
    },
    "schema": [
      {
        "key": "label",
        "type": "string",
        "label": "Widget Label",
        "description": "Text displayed in the bar widget and popover"
      },
      {
        "key": "step",
        "type": "int",
        "label": "Counter Step",
        "description": "Increment applied when clicking the panel button",
        "min": 1,
        "max": 10,
        "step": 1
      }
    ]
  }
}
)"_s;
    manifestContent.replace(u"@PLUGIN_ID@"_s, pluginId);
    manifestContent.replace(u"@DISPLAY_NAME@"_s, displayName);
    manifestContent.replace(u"@LIB_NAME@"_s, libName);

    QString cmakeContent = uR"(cmake_minimum_required(VERSION 3.24)
project(@SLUG@ VERSION 1.0.0 LANGUAGES CXX)

set(LERP_PREFIX "/opt/lerp/current" CACHE PATH "Lerp runtime prefix")
list(PREPEND CMAKE_PREFIX_PATH "${LERP_PREFIX}")

find_package(LerpPluginSDK REQUIRED)

lerp_add_plugin(@SLUG@
    PLUGIN_ID @PLUGIN_ID@
    OUTPUT_NAME @SLUG@
    SOURCES Plugin.cpp
)
)"_s;
    cmakeContent.replace(u"@SLUG@"_s, slug);
    cmakeContent.replace(u"@PLUGIN_ID@"_s, pluginId);

    QString pluginCppContent = uR"(#include <lerp/kit/UI.hpp>
#include <lerp/shell/plugins/SDK.hpp>

#include <QFont>
#include <QString>

#include <algorithm>

namespace {

using namespace lerp::shell::plugin;
using namespace lerp::kit;
namespace T = lerp::kit::Tokens;
using namespace Qt::StringLiterals;

class @CLASS_NAME@ final : public ReactivePlugin {
public:
    bool onInit() override {
        m_label = setting<QString>(u"label"_s, u"@DISPLAY_NAME@"_s);
        m_step = setting<int>(u"step"_s, 1);

        bindBarWidget([this]() {
            const QString lbl = m_label.get().isEmpty() ? u"@DISPLAY_NAME@"_s : m_label.get();
            const int n = m_count.get();
            BarWidgetState st;
            st.icon = u"bolt"_s;
            st.text = u"%1: %2"_s.arg(lbl).arg(n);
            st.tooltip = u"Click to open %1"_s.arg(lbl);
            st.active = n > 0;
            return st;
        });

        onBarLeftClick([this](const SurfaceAnchor& anchor) {
            if (hasCtx()) ctx()->togglePanel({}, anchor);
        });

        bindPanel([this](QQuickItem* parent) {
            auto summary = computed(parent, [label = m_label, count = m_count]() {
                const QString lbl = label.get().isEmpty() ? u"@DISPLAY_NAME@"_s : label.get();
                return u"%1: %2"_s.arg(lbl).arg(count.get());
            });

            return ui::VStack()
                .spacing(T::Space::Md)
                .padding(T::Space::Lg)
                .children(
                    ui::Text(m_label)
                        .font(T::Type::Label, QFont::Medium)
                        .color(ColorRole::TextMuted),
                    ui::Text(summary)
                        .font(T::Type::TitleLg, QFont::DemiBold),
                    ui::HStack()
                        .spacing(T::Space::Sm)
                        .children(
                            ui::Button(u"Increment"_s)
                                .variant(ButtonVariant::Primary)
                                .onClick([this]() {
                                    m_count.set(m_count.peek() + std::clamp(m_step.peek(), 1, 10));
                                })
                                .grow(1.0),
                            ui::Button(u"Reset"_s)
                                .variant(ButtonVariant::Subtle)
                                .onClick([this]() { m_count.set(0); })))
                .mount(parent);
        });

        return true;
    }

private:
    Setting<QString> m_label;
    Setting<int> m_step;
    State<int> m_count{0};
};

} // namespace

LERP_DECLARE_PLUGIN(@CLASS_NAME@)
)"_s;
    pluginCppContent.replace(u"@CLASS_NAME@"_s, className);
    pluginCppContent.replace(u"@DISPLAY_NAME@"_s, displayName);

    QString workflowContent = uR"YAML(name: Build & Release Lerp Plugin

on:
  push:
    tags:
      - 'v*'
  workflow_dispatch:

permissions:
  contents: write

jobs:
  build:
    runs-on: ubuntu-24.04
    container:
      image: ghcr.io/lerp-desktop/plugin-sdk:1
    steps:
      - uses: actions/checkout@v4

      - name: Configure & Build
        run: |
          cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
          cmake --build build --target @SLUG@_bundle -j"$(nproc)"

      - name: Verify ELF ABI
        run: lerp-shell-ctl --json plugins inspect "build/@LIB_NAME@"

      - name: Publish Release Asset
        if: startsWith(github.ref, 'refs/tags/v')
        uses: softprops/action-gh-release@v2
        with:
          files: build/@PLUGIN_ID@-linux-x86_64.tar.zst
)YAML"_s;
    workflowContent.replace(u"@SLUG@"_s, slug);
    workflowContent.replace(u"@LIB_NAME@"_s, libName);
    workflowContent.replace(u"@PLUGIN_ID@"_s, pluginId);

    const QString manifestPath = dir.filePath(u"manifest.json"_s);
    const QString cmakePath = dir.filePath(u"CMakeLists.txt"_s);
    const QString cppPath = dir.filePath(u"Plugin.cpp"_s);
    const QString workflowDir = dir.filePath(u".github/workflows"_s);
    const QString workflowPath = dir.filePath(u".github/workflows/release.yml"_s);

    QString writeErr;
    if (!QDir().mkpath(workflowDir)
        || !writeTextFile(manifestPath, manifestContent, &writeErr)
        || !writeTextFile(cmakePath, cmakeContent, &writeErr)
        || !writeTextFile(cppPath, pluginCppContent, &writeErr)
        || !writeTextFile(workflowPath, workflowContent, &writeErr)) {
        emitError(opts.outputMode, writeErr.isEmpty() ? u"failed to create workflow directory"_s : writeErr, true);
        return 1;
    }

    const QString buildCmd = u"cmake -S %1 -B %1/build -DCMAKE_BUILD_TYPE=Release && cmake --build %1/build -j$(nproc)"_s
                                 .arg(targetDir);
    const QString enableCmd = u"lerp-shell-ctl plugins install %1 && lerp-shell-ctl plugins enable %2"_s
                                  .arg(targetDir, pluginId);

    const QJsonObject outObj{
        {u"ok"_s, true},
        {u"id"_s, pluginId},
        {u"directory"_s, QFileInfo(targetDir).absoluteFilePath()},
        {u"library"_s, libName},
        {u"files"_s, QJsonArray{manifestPath, cmakePath, cppPath, workflowPath}},
        {u"nextSteps"_s, QJsonArray{buildCmd, enableCmd}},
    };

    if (opts.outputMode == OutputMode::Json) {
        writeLine(stdout, formatJsonCompact(outObj));
        return 0;
    }
    if (opts.outputMode == OutputMode::Pretty) {
        writeLine(stdout, formatJsonPretty(QJsonValue(outObj)));
        return 0;
    }

    const bool color = useAnsiColor();
    writeLine(stdout, styled(u"Created plugin scaffold "_s + pluginId, kAnsiGreen, color)
                          + u" in "_s + targetDir + u':');
    writeLine(stdout, u"  • "_s + manifestPath);
    writeLine(stdout, u"  • "_s + cmakePath);
    writeLine(stdout, u"  • "_s + cppPath);
    writeLine(stdout, u"  • "_s + workflowPath);
    writeLine(stdout, {});
    writeLine(stdout, styled(u"Build, install & enable:"_s, kAnsiBold, color));
    writeLine(stdout, u"  "_s + buildCmd);
    writeLine(stdout, u"  "_s + enableCmd);
    return 0;
}

namespace {

QString userPluginsRootDir() {
    const QString cfgHome = qEnvironmentVariable("XDG_CONFIG_HOME").trimmed();
    return (cfgHome.isEmpty() ? (QDir::homePath() + u"/.config"_s) : cfgHome) + u"/lerp/plugins"_s;
}

QString hostArchName() {
#if defined(__x86_64__)
    return u"x86_64"_s;
#elif defined(__aarch64__)
    return u"aarch64"_s;
#elif defined(__riscv) && (__riscv_xlen == 64)
    return u"riscv64"_s;
#else
    return QSysInfo::currentCpuArchitecture();
#endif
}

QString detectLerpSdkPrefix() {
    if (QFileInfo::exists(u"/opt/lerp/current/lib/cmake/LerpPluginSDK/LerpPluginSDKConfig.cmake"_s)) {
        return u"/opt/lerp/current"_s;
    }
    if (QFileInfo::exists(u"/usr/lib/cmake/LerpPluginSDK/LerpPluginSDKConfig.cmake"_s)) {
        return u"/usr"_s;
    }
    if (QFileInfo::exists(u"/usr/local/lib/cmake/LerpPluginSDK/LerpPluginSDKConfig.cmake"_s)) {
        return u"/usr/local"_s;
    }
    const QString homeLocal = QDir::homePath() + u"/.local"_s;
    if (QFileInfo::exists(homeLocal + u"/lib/cmake/LerpPluginSDK/LerpPluginSDKConfig.cmake"_s)) {
        return homeLocal;
    }
    return u"/opt/lerp/current"_s;
}

bool writeBytesAtomic(const QString& dstPath, const QByteArray& bytes,
                      std::optional<QFileDevice::Permissions> perms, QString* errorOut) {
    QSaveFile dst(dstPath);
    if (!dst.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = u"failed to stage %1: %2"_s.arg(dstPath, dst.errorString());
        return false;
    }
    if (perms.has_value() && !dst.setPermissions(*perms)) {
        dst.cancelWriting();
        if (errorOut) *errorOut = u"failed to set permissions on %1: %2"_s.arg(dstPath, dst.errorString());
        return false;
    }
    if (dst.write(bytes) != bytes.size()) {
        dst.cancelWriting();
        if (errorOut) *errorOut = u"short write staging %1"_s.arg(dstPath);
        return false;
    }
    dst.flush();
    if (const int fd = dst.handle(); fd >= 0) {
        (void)::fsync(fd);
    }
    if (!dst.commit()) {
        if (errorOut) *errorOut = u"failed to commit %1: %2"_s.arg(dstPath, dst.errorString());
        return false;
    }
    return true;
}

bool copyFileAtomic(const QString& srcPath, const QString& dstPath,
                    QFileDevice::Permissions perms, QString* errorOut) {
    QFile src(srcPath);
    if (!src.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = u"failed to open %1: %2"_s.arg(srcPath, src.errorString());
        return false;
    }
    const QByteArray bytes = src.readAll();
    if (src.error() != QFile::NoError) {
        if (errorOut) *errorOut = u"failed to read %1: %2"_s.arg(srcPath, src.errorString());
        return false;
    }
    return writeBytesAtomic(dstPath, bytes, perms, errorOut);
}

bool writeJsonAtomic(const QString& dstPath, const QJsonObject& obj, QString* errorOut) {
    return writeBytesAtomic(dstPath, QJsonDocument(obj).toJson(QJsonDocument::Indented), std::nullopt, errorOut);
}

bool emitStructuredJson(const CliOptions& opts, const QJsonObject& obj) {
    if (opts.outputMode == OutputMode::Json || (opts.outputMode == OutputMode::Auto && !stdoutIsTty())
        || opts.outputMode == OutputMode::Raw) {
        writeLine(stdout, formatJsonCompact(obj));
        return true;
    }
    if (opts.outputMode == OutputMode::Pretty) {
        writeLine(stdout, formatJsonPretty(QJsonValue(obj)));
        return true;
    }
    return false;
}

struct SyncProcessResult {
    bool ok = false;
    int exitCode = -1;
    QString stdOut;
    QString stdErr;
};

SyncProcessResult runProcessSync(const QString& program, const QStringList& args,
                                 const QString& workDir = {}, int timeoutMs = 180000) {
    SyncProcessResult res;
    QProcess proc;
    if (!workDir.isEmpty()) proc.setWorkingDirectory(workDir);
    proc.start(program, args);
    if (!proc.waitForStarted(10000)) {
        res.stdErr = u"failed to start %1: %2"_s.arg(program, proc.errorString());
        return res;
    }
    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        proc.waitForFinished(2000);
        res.stdErr = u"%1 timed out"_s.arg(program);
        return res;
    }
    res.exitCode = proc.exitCode();
    res.stdOut = QString::fromUtf8(proc.readAllStandardOutput());
    res.stdErr = QString::fromUtf8(proc.readAllStandardError());
    res.ok = (proc.exitStatus() == QProcess::NormalExit && res.exitCode == 0);
    return res;
}

struct HttpFetchResult {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    QString error;
};

HttpFetchResult fetchUrlSync(const QUrl& url, const QMap<QString, QString>& headers = {}, int timeoutMs = 20000) {
    HttpFetchResult res;
    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "lerp-shell-ctl/1.0");
    for (auto it = headers.cbegin(); it != headers.cend(); ++it) {
        req.setRawHeader(it.key().toUtf8(), it.value().toUtf8());
    }
    QNetworkReply* reply = nam.get(req);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool timedOut = false;
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
        loop.quit();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    loop.exec();
    timer.stop();

    res.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    res.body = reply->readAll();
    if (timedOut) {
        res.error = u"download timed out: "_s + url.toString();
    } else if (reply->error() != QNetworkReply::NoError) {
        res.error = reply->errorString();
    } else {
        res.ok = (res.statusCode >= 200 && res.statusCode < 400);
        if (!res.ok) res.error = u"HTTP %1 from %2"_s.arg(res.statusCode).arg(url.toString());
    }
    reply->deleteLater();
    return res;
}

bool isArchiveName(const QString& s) {
    const QString low = s.toLower();
    return low.endsWith(u".tar.zst") || low.endsWith(u".tar.gz")
        || low.endsWith(u".tgz") || low.endsWith(u".tar.xz") || low.endsWith(u".zip");
}

bool extractArchiveTo(const QString& archivePath, const QString& destDir, QString* errorOut) {
    const QString low = archivePath.toLower();
    SyncProcessResult pr;
    if (low.endsWith(u".zip")) {
        pr = runProcessSync(u"unzip"_s, {u"-q"_s, archivePath, u"-d"_s, destDir});
    } else {
        pr = runProcessSync(u"tar"_s, {u"-xf"_s, archivePath, u"-C"_s, destDir});
    }
    if (!pr.ok) {
        if (errorOut) *errorOut = u"failed to extract %1: %2"_s.arg(archivePath, pr.stdErr.trimmed());
        return false;
    }
    return true;
}

QString findManifestDir(const QString& rootDir) {
    if (QFileInfo::exists(QDir(rootDir).filePath(u"manifest.json"_s))) return rootDir;
    const QDir dir(rootDir);
    const QStringList subdirs = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString& sub : subdirs) {
        const QString cand = dir.filePath(sub);
        if (QFileInfo::exists(QDir(cand).filePath(u"manifest.json"_s))) return cand;
    }
    return {};
}

bool buildPluginSourceDir(const QString& srcDir, const QString& buildDir, QString* errorOut) {
    if (!QFileInfo::exists(QDir(srcDir).filePath(u"CMakeLists.txt"_s))) {
        if (errorOut) *errorOut = u"no CMakeLists.txt found in "_s + srcDir;
        return false;
    }
    const QString prefix = detectLerpSdkPrefix();
    const SyncProcessResult cfg = runProcessSync(
        u"cmake"_s,
        {u"-S"_s, srcDir, u"-B"_s, buildDir,
         u"-DCMAKE_BUILD_TYPE=Release"_s,
         u"-DLERP_PREFIX="_s + prefix,
         u"-DLERP_OPT_PREFIX="_s + prefix,
         u"-DCMAKE_PREFIX_PATH="_s + prefix});
    if (!cfg.ok) {
        if (errorOut) *errorOut = u"cmake configure failed:\n"_s + cfg.stdErr.trimmed();
        return false;
    }
    const int jobs = std::max(1, QThread::idealThreadCount());
    const SyncProcessResult bld = runProcessSync(
        u"cmake"_s, {u"--build"_s, buildDir, u"-j"_s + QString::number(jobs)});
    if (!bld.ok) {
        if (errorOut) *errorOut = u"cmake build failed:\n"_s + bld.stdErr.trimmed();
        return false;
    }
    return true;
}

bool installPluginFromDir(const CliOptions& opts,
                          const QString& srcDirPath,
                          const QString& extraBuildDir,
                          const QJsonObject& sourceMeta,
                          bool noReload,
                          bool autoEnable,
                          QJsonObject* outObj,
                          QString* errorOut,
                          const QString& expectedPluginId = {}) {
    const QDir srcDir(srcDirPath);
    const QString manifestPath = srcDir.filePath(u"manifest.json"_s);
    if (!QFileInfo::exists(manifestPath)) {
        if (errorOut) *errorOut = u"manifest.json not found in "_s + srcDirPath;
        return false;
    }

    QFile mf(manifestPath);
    if (!mf.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = u"failed to read manifest.json: "_s + mf.errorString();
        return false;
    }
    QJsonParseError jerr{};
    const QJsonDocument mdoc = QJsonDocument::fromJson(mf.readAll(), &jerr);
    if (jerr.error != QJsonParseError::NoError || !mdoc.isObject()) {
        if (errorOut) *errorOut = u"invalid manifest.json: "_s + jerr.errorString();
        return false;
    }
    const QJsonObject mobj = mdoc.object();
    const QString pluginId = mobj.value(u"id"_s).toString().trimmed();
    const QString libRel = mobj.value(u"library"_s).toString().trimmed();
    if (!isValidScaffoldPluginId(pluginId)) {
        if (errorOut) *errorOut = u"invalid plugin id in manifest.json: "_s + pluginId;
        return false;
    }
    if (!expectedPluginId.isEmpty() && pluginId != expectedPluginId) {
        if (errorOut) {
            *errorOut = u"manifest id '%1' does not match expected plugin id '%2'"_s.arg(pluginId, expectedPluginId);
        }
        return false;
    }
    if (libRel.isEmpty() || libRel.contains(u"..") || libRel.startsWith(u'/')) {
        if (errorOut) *errorOut = u"invalid library path in manifest.json: "_s + libRel;
        return false;
    }

    QString libSrc;
    const QStringList candidates = {
        extraBuildDir.isEmpty() ? QString{} : QDir(extraBuildDir).filePath(libRel),
        srcDir.filePath(libRel),
        srcDir.filePath(u"build/"_s + libRel),
    };
    for (const QString& cand : candidates) {
        if (!cand.isEmpty() && QFileInfo::exists(cand)) {
            libSrc = cand;
            break;
        }
    }
    if (libSrc.isEmpty()) {
        if (errorOut) *errorOut = u"built plugin library '%1' not found in %2"_s.arg(libRel, srcDirPath);
        return false;
    }

    // Verify ELF64 .note.lerp.abi compatibility BEFORE touching ~/.config/lerp/plugins.
    const auto abiRes = lerp::shell::plugin::inspectPluginElfAbi(
        libSrc, lerp::shell::plugin::kPluginElfApiSignature);
    if (abiRes.status == ElfAbiStatus::InvalidElf || abiRes.status == ElfAbiStatus::Mismatch) {
        if (errorOut) *errorOut = u"refusing to install incompatible plugin: "_s + abiRes.error;
        return false;
    }

    const QString rootDirPath = userPluginsRootDir();
    if (!QDir().mkpath(rootDirPath)) {
        if (errorOut) *errorOut = u"failed to create plugins directory: "_s + rootDirPath;
        return false;
    }

    const QString destDirPath = QDir(rootDirPath).filePath(pluginId);
    const QString stamp = QString::number(QCoreApplication::applicationPid())
        + u'-' + QString::number(QDateTime::currentMSecsSinceEpoch());
    // Dot-prefixed transaction directories so PluginScanner ignores them mid-install.
    const QString stageDirPath = QDir(rootDirPath).filePath(u".staging-"_s + pluginId + u'-' + stamp);
    const QString backupDirPath = QDir(rootDirPath).filePath(u".backup-"_s + pluginId + u'-' + stamp);
    auto cleanupStage = [&]() {
        if (QFileInfo::exists(stageDirPath)) QDir(stageDirPath).removeRecursively();
    };

    if (!QDir().mkpath(stageDirPath)) {
        if (errorOut) *errorOut = u"failed to create staging directory: "_s + stageDirPath;
        return false;
    }

    const QDir stageDir(stageDirPath);
    const QString libDest = stageDir.filePath(libRel);
    const QString manifestDest = stageDir.filePath(u"manifest.json"_s);
    if (!QDir().mkpath(QFileInfo(libDest).absolutePath())) {
        cleanupStage();
        if (errorOut) *errorOut = u"failed to create library directory for "_s + libDest;
        return false;
    }

    QString copyErr;
    const auto execPerms = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
        | QFileDevice::ReadGroup | QFileDevice::ExeGroup
        | QFileDevice::ReadOther | QFileDevice::ExeOther;
    const auto filePerms = QFileDevice::ReadOwner | QFileDevice::WriteOwner
        | QFileDevice::ReadGroup | QFileDevice::ReadOther;

    if (!copyFileAtomic(libSrc, libDest, execPerms, &copyErr)
        || !copyFileAtomic(manifestPath, manifestDest, filePerms, &copyErr)) {
        cleanupStage();
        if (errorOut) *errorOut = copyErr;
        return false;
    }

    // Copy optional translations directory if present.
    const QString trSrc = srcDir.filePath(u"translations"_s);
    if (QFileInfo(trSrc).isDir()) {
        const QString trDest = stageDir.filePath(u"translations"_s);
        if (!QDir().mkpath(trDest)) {
            cleanupStage();
            if (errorOut) *errorOut = u"failed to create translations directory: "_s + trDest;
            return false;
        }
        const QStringList trFiles = QDir(trSrc).entryList({u"*.json"_s}, QDir::Files);
        for (const QString& f : trFiles) {
            if (!copyFileAtomic(QDir(trSrc).filePath(f), QDir(trDest).filePath(f), filePerms, &copyErr)) {
                cleanupStage();
                if (errorOut) *errorOut = copyErr;
                return false;
            }
        }
    }

    if (!sourceMeta.isEmpty()) {
        QJsonObject meta = sourceMeta;
        meta.insert(u"id"_s, pluginId);
        meta.insert(u"version"_s, mobj.value(u"version"_s).toString());
        meta.insert(u"installedAt"_s, QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
        if (!writeJsonAtomic(stageDir.filePath(u".source.json"_s), meta, &copyErr)) {
            cleanupStage();
            if (errorOut) *errorOut = copyErr;
            return false;
        }
    }

    // Preserve persisted user plugin configuration (PluginSettingsStore uses config.json).
    const QString existingConfig = QDir(destDirPath).filePath(u"config.json"_s);
    if (QFileInfo(existingConfig).isFile()) {
        const auto cfgPerms = QFileInfo(existingConfig).permissions();
        if (!copyFileAtomic(existingConfig, stageDir.filePath(u"config.json"_s), cfgPerms, &copyErr)) {
            cleanupStage();
            if (errorOut) *errorOut = u"failed to preserve plugin config.json: "_s + copyErr;
            return false;
        }
    }

    QDir rootDir(rootDirPath);
    const bool hadExisting = QFileInfo::exists(destDirPath);
    if (hadExisting && !rootDir.rename(destDirPath, backupDirPath)) {
        cleanupStage();
        if (errorOut) *errorOut = u"failed to back up existing plugin directory: "_s + destDirPath;
        return false;
    }
    if (!rootDir.rename(stageDirPath, destDirPath)) {
        if (hadExisting) (void)rootDir.rename(backupDirPath, destDirPath);
        cleanupStage();
        if (errorOut) *errorOut = u"failed to activate staged plugin directory: "_s + destDirPath;
        return false;
    }
    bool reloaded = false;
    bool enabled = false;
    bool loadedOk = false;
    QString reloadNote;
    auto rollbackBackup = [&]() {
        QDir(destDirPath).removeRecursively();
        if (hadExisting && QFileInfo::exists(backupDirPath)) {
            (void)rootDir.rename(backupDirPath, destDirPath);
        }
        (void)sendIpcCommand(opts.socketPath, {u"plugins"_s, u"reload"_s}, opts.timeoutMs);
    };
    if (!noReload) {
        const IpcCallResult r1 = sendIpcCommand(opts.socketPath, {u"plugins"_s, u"reloadPlugin"_s, pluginId}, opts.timeoutMs);
        if (r1.ok && r1.payload.trimmed() == u"true"_s) {
            reloaded = true;
        } else if (r1.transportOk) {
            const IpcCallResult r2 = sendIpcCommand(opts.socketPath, {u"plugins"_s, u"reload"_s}, opts.timeoutMs);
            reloaded = r2.ok;
            if (!r2.ok) reloadNote = r2.error;
        } else {
            reloadNote = u"lerp-shell not running; skipped live reload"_s;
        }
        if (reloaded && autoEnable) {
            const IpcCallResult en = sendIpcCommand(opts.socketPath, {u"plugins"_s, u"enable"_s, pluginId}, opts.timeoutMs);
            enabled = en.ok;
        }
        if (reloaded) {
            const IpcCallResult st = sendIpcCommand(opts.socketPath, {u"plugins"_s, u"status"_s, pluginId}, opts.timeoutMs);
            if (st.ok) {
                const QJsonObject stObj = QJsonDocument::fromJson(st.payload.toUtf8()).object();
                const QString loadErr = stObj.value(u"error"_s).toString().trimmed();
                const bool unhealthy = stObj.value(u"unhealthy"_s).toBool(false);
                if (!loadErr.isEmpty() || unhealthy) {
                    rollbackBackup();
                    if (errorOut) {
                        *errorOut = u"updated plugin failed to load in lerp-shell (rolled back): "_s
                            + (loadErr.isEmpty() ? u"unhealthy"_s : loadErr);
                    }
                    return false;
                }
                loadedOk = stObj.value(u"loaded"_s).toBool(false);
            }
        }
    }
    if (hadExisting && QFileInfo::exists(backupDirPath)) {
        QDir(backupDirPath).removeRecursively();
    }

    if (outObj) {
        *outObj = QJsonObject{
            {u"ok"_s, true},
            {u"id"_s, pluginId},
            {u"destination"_s, destDirPath},
            {u"library"_s, QDir(destDirPath).filePath(libRel)},
            {u"abiStatus"_s, elfAbiStatusString(abiRes.status)},
            {u"method"_s, sourceMeta.value(u"method"_s).toString(u"local"_s)},
            {u"reloaded"_s, reloaded},
            {u"enabled"_s, enabled},
            {u"loaded"_s, loadedOk},
            {u"note"_s, reloadNote},
        };
    }
    return true;
}

bool parseGitHubRepoSlug(const QString& source, QString* ownerOut, QString* repoOut) {
    static const QRegularExpression kShorthand(uR"(\A([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+)\z)"_s);
    if (const auto m = kShorthand.match(source); m.hasMatch() && !QFileInfo::exists(source)) {
        *ownerOut = m.captured(1);
        *repoOut = m.captured(2);
        return true;
    }
    static const QRegularExpression kUrl(uR"(\Ahttps?://github\.com/([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+?)(?:\.git)?/?\z)"_s);
    if (const auto m = kUrl.match(source); m.hasMatch()) {
        *ownerOut = m.captured(1);
        *repoOut = m.captured(2);
        return true;
    }
    return false;
}

bool downloadAndInstallArchive(const CliOptions& opts,
                               const QUrl& url,
                               const QString& fallbackName,
                               const QJsonObject& sourceMeta,
                               bool noReload,
                               bool autoEnable,
                               QJsonObject* outObj,
                               QString* errorOut,
                               const QString& expectedPluginId = {}) {
    QTemporaryDir stage;
    if (!stage.isValid()) {
        if (errorOut) *errorOut = u"failed to create temporary directory"_s;
        return false;
    }
    const HttpFetchResult dl = fetchUrlSync(url, {}, 60000);
    if (!dl.ok) {
        if (errorOut) *errorOut = dl.error;
        return false;
    }
    const QString fname = QFileInfo(url.path()).fileName();
    const QString archiveFile = stage.filePath(fname.isEmpty() ? fallbackName : fname);
    if (!writeBytesAtomic(archiveFile, dl.body, std::nullopt, errorOut)) return false;

    const QString extractDir = stage.filePath(u"extract"_s);
    QDir().mkpath(extractDir);
    if (!extractArchiveTo(archiveFile, extractDir, errorOut)) return false;
    const QString manifestDir = findManifestDir(extractDir);
    if (manifestDir.isEmpty()) {
        if (errorOut) *errorOut = u"downloaded archive does not contain manifest.json"_s;
        return false;
    }
    return installPluginFromDir(opts, manifestDir, {}, sourceMeta, noReload, autoEnable, outObj, errorOut, expectedPluginId);
}

bool addPluginFromSource(const CliOptions& opts,
                         const QString& rawSource,
                         const QString& gitRef,
                         bool fromSource,
                         bool noReload,
                         bool autoEnable,
                         QJsonObject* outObj,
                         QString* errorOut,
                         const QString& expectedPluginId = {}) {
    const QString source = rawSource.trimmed();
    if (source.isEmpty()) {
        if (errorOut) *errorOut = u"plugin source is required"_s;
        return false;
    }

    // 1. Local directory
    if (QFileInfo(source).isDir()) {
        const QString manifestDir = findManifestDir(source);
        if (manifestDir.isEmpty()) {
            if (errorOut) *errorOut = u"manifest.json not found in "_s + source;
            return false;
        }
        const QString absSrc = QFileInfo(manifestDir).absoluteFilePath();
        QTemporaryDir buildTmp;
        QString extraBuild;
        QString method = u"local"_s;
        QJsonObject probeOut;
        QString probeErr;
        if (fromSource || !installPluginFromDir(opts, absSrc, {},
                {{u"source"_s, absSrc}, {u"ref"_s, gitRef}, {u"method"_s, u"local"_s}},
                noReload, autoEnable, &probeOut, &probeErr, expectedPluginId)) {
            if (!QFileInfo::exists(QDir(absSrc).filePath(u"CMakeLists.txt"_s))) {
                if (errorOut) *errorOut = probeErr.isEmpty() ? u"no built library or CMakeLists.txt found"_s : probeErr;
                return false;
            }
            if (!buildTmp.isValid()) {
                if (errorOut) *errorOut = u"failed to create temporary build directory"_s;
                return false;
            }
            if (!buildPluginSourceDir(absSrc, buildTmp.path(), errorOut)) return false;
            extraBuild = buildTmp.path();
            method = u"source"_s;
            return installPluginFromDir(opts, absSrc, extraBuild,
                                        {{u"source"_s, absSrc}, {u"ref"_s, gitRef}, {u"method"_s, method}},
                                        noReload, autoEnable, outObj, errorOut, expectedPluginId);
        }
        if (outObj) *outObj = probeOut;
        return true;
    }

    // 2. Local archive (.tar.zst / .tar.gz / .zip)
    if (QFileInfo(source).isFile() && isArchiveName(source)) {
        QTemporaryDir stage;
        if (!stage.isValid()) {
            if (errorOut) *errorOut = u"failed to create temporary staging directory"_s;
            return false;
        }
        if (!extractArchiveTo(source, stage.path(), errorOut)) return false;
        const QString manifestDir = findManifestDir(stage.path());
        if (manifestDir.isEmpty()) {
            if (errorOut) *errorOut = u"archive does not contain manifest.json: "_s + source;
            return false;
        }
        const QString absSrc = QFileInfo(source).absoluteFilePath();
        return installPluginFromDir(opts, manifestDir, {},
                                    {{u"source"_s, absSrc}, {u"method"_s, u"prebuilt"_s}},
                                    noReload, autoEnable, outObj, errorOut, expectedPluginId);
    }

    // Reject cleartext HTTP plugin sources (both archives and git remotes).
    if (source.startsWith(u"http://", Qt::CaseInsensitive)) {
        if (errorOut) *errorOut = u"insecure http:// plugin sources are not allowed; use https://"_s;
        return false;
    }

    // 3. Direct archive URL (HTTPS only for native binaries)
    if (source.startsWith(u"https://") && isArchiveName(source)) {
        return downloadAndInstallArchive(opts, QUrl(source), u"plugin.tar.zst"_s,
                                         {{u"source"_s, source}, {u"method"_s, u"prebuilt"_s}},
                                         noReload, autoEnable, outObj, errorOut, expectedPluginId);
    }

    // 4. GitHub repo (prebuilt release asset first, then CMake source fallback) or arbitrary Git URL
    QString ghOwner, ghRepo;
    const bool isGitHub = parseGitHubRepoSlug(source, &ghOwner, &ghRepo);
    const QString gitUrl = isGitHub
        ? u"https://github.com/%1/%2.git"_s.arg(ghOwner, ghRepo)
        : source;

    if (isGitHub && !fromSource && gitRef.isEmpty()) {
        const QUrl apiUrl(u"https://api.github.com/repos/%1/%2/releases/latest"_s.arg(ghOwner, ghRepo));
        const HttpFetchResult rel = fetchUrlSync(apiUrl, {{u"Accept"_s, u"application/vnd.github+json"_s}}, 15000);
        if (rel.ok) {
            const QJsonObject relObj = QJsonDocument::fromJson(rel.body).object();
            const QString arch = hostArchName();
            const QString suffixZst = u"-linux-%1.tar.zst"_s.arg(arch);
            const QString suffixGz = u"-linux-%1.tar.gz"_s.arg(arch);
            QString assetUrl;
            QString assetName;
            for (const QJsonValue& v : relObj.value(u"assets"_s).toArray()) {
                const QJsonObject a = v.toObject();
                const QString name = a.value(u"name"_s).toString();
                if (name.endsWith(suffixZst) || (assetUrl.isEmpty() && name.endsWith(suffixGz))) {
                    assetName = name;
                    assetUrl = a.value(u"browser_download_url"_s).toString();
                    if (name.endsWith(suffixZst)) break;
                }
            }
            if (!assetUrl.isEmpty()) {
                QString preErr;
                if (downloadAndInstallArchive(opts, QUrl(assetUrl), assetName,
                                              {{u"source"_s, source},
                                               {u"asset"_s, assetName},
                                               {u"release"_s, relObj.value(u"tag_name"_s).toString()},
                                               {u"method"_s, u"prebuilt"_s}},
                                              noReload, autoEnable, outObj, &preErr, expectedPluginId)) {
                    return true;
                }
            }
        }
    }

    // Source fallback: shallow clone + local CMake release build against installed LerpPluginSDK
    QTemporaryDir work;
    if (!work.isValid()) {
        if (errorOut) *errorOut = u"failed to create temporary workspace"_s;
        return false;
    }
    const QString cloneDir = work.filePath(u"src"_s);
    const QString buildDir = work.filePath(u"build"_s);
    QStringList cloneArgs{u"clone"_s, u"--depth"_s, u"1"_s};
    if (!gitRef.isEmpty()) cloneArgs << u"--branch"_s << gitRef;
    cloneArgs << gitUrl << cloneDir;
    const SyncProcessResult cl = runProcessSync(u"git"_s, cloneArgs, {}, 120000);
    if (!cl.ok) {
        if (errorOut) *errorOut = u"git clone failed for %1: %2"_s.arg(gitUrl, cl.stdErr.trimmed());
        return false;
    }
    const QString manifestDir = findManifestDir(cloneDir);
    if (manifestDir.isEmpty()) {
        if (errorOut) *errorOut = u"cloned repository does not contain manifest.json"_s;
        return false;
    }
    if (!buildPluginSourceDir(manifestDir, buildDir, errorOut)) return false;
    return installPluginFromDir(opts, manifestDir, buildDir,
                                {{u"source"_s, source}, {u"ref"_s, gitRef}, {u"method"_s, u"source"_s}},
                                noReload, autoEnable, outObj, errorOut, expectedPluginId);
}

void emitInstallOutput(const CliOptions& opts, const QJsonObject& outObj, const QString& verb) {
    if (emitStructuredJson(opts, outObj)) return;
    const bool color = useAnsiColor();
    const QString id = outObj.value(u"id"_s).toString();
    const QString dest = outObj.value(u"destination"_s).toString();
    const QString method = outObj.value(u"method"_s).toString();
    const QString note = outObj.value(u"note"_s).toString();
    writeLine(stdout, styled(verb + u' ' + id, kAnsiGreen, color)
                          + u" (%1) -> "_s.arg(method) + dest);
    if (outObj.value(u"reloaded"_s).toBool()) {
        writeLine(stdout, styled(u"Reloaded live in lerp-shell."_s, kAnsiDim, color));
    } else if (!note.isEmpty()) {
        writeLine(stdout, styled(note, kAnsiDim, color));
    }
}

} // namespace

int handlePluginsInstall(const CliOptions& opts, const QStringList& args) {
    QString srcArg;
    bool noReload = false;
    for (int i = 2; i < args.size(); ++i) {
        if (args[i] == u"--no-reload") noReload = true;
        else if (srcArg.isEmpty()) srcArg = args[i];
        else {
            emitError(opts.outputMode, u"usage: lerp-shell-ctl plugins install <plugin-dir> [--no-reload]"_s, true);
            return 2;
        }
    }
    if (srcArg.isEmpty()) {
        emitError(opts.outputMode, u"usage: lerp-shell-ctl plugins install <plugin-dir> [--no-reload]"_s, true);
        return 2;
    }

    QJsonObject outObj;
    QString err;
    if (!installPluginFromDir(opts, srcArg, {}, {}, noReload, false, &outObj, &err)) {
        emitError(opts.outputMode, err, true);
        return 1;
    }
    emitInstallOutput(opts, outObj, u"Installed"_s);
    return 0;
}

int handlePluginsAdd(const CliOptions& opts, const QStringList& args) {
    QString srcArg;
    QString gitRef;
    bool fromSource = false;
    bool noReload = false;
    bool autoEnable = true;

    for (int i = 2; i < args.size(); ++i) {
        if (args[i] == u"--from-source") fromSource = true;
        else if (args[i] == u"--no-reload") noReload = true;
        else if (args[i] == u"--no-enable") autoEnable = false;
        else if (args[i] == u"--ref" && i + 1 < args.size()) gitRef = args[++i].trimmed();
        else if (args[i].startsWith(u"--ref=")) gitRef = args[i].sliced(6).trimmed();
        else if (srcArg.isEmpty()) srcArg = args[i];
        else {
            emitError(opts.outputMode,
                      u"usage: lerp-shell-ctl plugins add <owner/repo|url|archive|dir> [--ref <r>] [--from-source] [--no-enable] [--no-reload]"_s,
                      true);
            return 2;
        }
    }
    if (srcArg.isEmpty()) {
        emitError(opts.outputMode,
                  u"usage: lerp-shell-ctl plugins add <owner/repo|url|archive|dir> [--ref <r>] [--from-source] [--no-enable] [--no-reload]"_s,
                  true);
        return 2;
    }

    QJsonObject outObj;
    QString err;
    if (!addPluginFromSource(opts, srcArg, gitRef, fromSource, noReload, autoEnable, &outObj, &err)) {
        emitError(opts.outputMode, err, true);
        return 1;
    }
    emitInstallOutput(opts, outObj, u"Added"_s);
    return 0;
}

int handlePluginsUpdate(const CliOptions& opts, const QStringList& args) {
    QString targetId;
    bool fromSource = false;
    bool noReload = false;
    for (int i = 2; i < args.size(); ++i) {
        if (args[i] == u"--from-source") fromSource = true;
        else if (args[i] == u"--no-reload") noReload = true;
        else if (targetId.isEmpty()) targetId = args[i].trimmed();
        else {
            emitError(opts.outputMode, u"usage: lerp-shell-ctl plugins update [plugin-id] [--from-source] [--no-reload]"_s, true);
            return 2;
        }
    }

    const QDir root(userPluginsRootDir());
    QStringList ids;
    if (!targetId.isEmpty()) {
        ids << targetId;
    } else if (root.exists()) {
        ids = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    }

    QJsonArray updated;
    QJsonArray failures;
    for (const QString& id : ids) {
        const QString metaPath = root.filePath(id + u"/.source.json"_s);
        if (!QFileInfo::exists(metaPath)) {
            if (!targetId.isEmpty()) {
                failures.append(QJsonObject{{u"id"_s, id}, {u"error"_s, u"no recorded .source.json for plugin (installed manually)"_s}});
            }
            continue;
        }
        QFile f(metaPath);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QJsonObject meta = QJsonDocument::fromJson(f.readAll()).object();
        const QString src = meta.value(u"source"_s).toString().trimmed();
        const QString ref = meta.value(u"ref"_s).toString().trimmed();
        if (src.isEmpty()) continue;

        QJsonObject resObj;
        QString err;
        if (addPluginFromSource(opts, src, ref, fromSource, noReload, false, &resObj, &err, id)) {
            updated.append(resObj);
        } else {
            failures.append(QJsonObject{{u"id"_s, id}, {u"source"_s, src}, {u"error"_s, err}});
        }
    }

    const QJsonObject summary{
        {u"ok"_s, failures.isEmpty()},
        {u"updated"_s, updated},
        {u"failures"_s, failures},
    };

    if (emitStructuredJson(opts, summary)) {
        return failures.isEmpty() ? 0 : 1;
    }

    const bool color = useAnsiColor();
    for (const QJsonValue& v : updated) {
        emitInstallOutput(opts, v.toObject(), u"Updated"_s);
    }
    for (const QJsonValue& v : failures) {
        const QJsonObject f = v.toObject();
        writeLine(stderr, styled(u"Failed "_s + f.value(u"id"_s).toString() + u": "_s, kAnsiRed, color)
                              + f.value(u"error"_s).toString());
    }
    if (updated.isEmpty() && failures.isEmpty()) {
        writeLine(stdout, styled(u"No tracked plugins to update."_s, kAnsiDim, color));
    }
    return failures.isEmpty() ? 0 : 1;
}

int handlePluginsRemove(const CliOptions& opts, const QStringList& args) {
    QString pluginId;
    bool noReload = false;
    for (int i = 2; i < args.size(); ++i) {
        if (args[i] == u"--no-reload") noReload = true;
        else if (pluginId.isEmpty()) pluginId = args[i].trimmed();
        else {
            emitError(opts.outputMode, u"usage: lerp-shell-ctl plugins remove <plugin-id> [--no-reload]"_s, true);
            return 2;
        }
    }
    if (!isValidScaffoldPluginId(pluginId)) {
        emitError(opts.outputMode, u"invalid plugin id: "_s + pluginId, true);
        return 2;
    }

    const QString rootPath = QFileInfo(userPluginsRootDir()).absoluteFilePath();
    const QString targetPath = QDir(rootPath).filePath(pluginId);
    if (!QFileInfo(targetPath).isDir()) {
        emitError(opts.outputMode, u"installed user plugin not found: "_s + pluginId, true);
        return 1;
    }

    if (!noReload) {
        (void)sendIpcCommand(opts.socketPath, {u"plugins"_s, u"disable"_s, pluginId}, opts.timeoutMs);
    }
    if (!QDir(targetPath).removeRecursively()) {
        emitError(opts.outputMode, u"failed to remove plugin directory: "_s + targetPath, true);
        return 1;
    }
    bool reloaded = false;
    if (!noReload) {
        const IpcCallResult r = sendIpcCommand(opts.socketPath, {u"plugins"_s, u"reload"_s}, opts.timeoutMs);
        reloaded = r.ok;
    }

    const QJsonObject outObj{
        {u"ok"_s, true},
        {u"id"_s, pluginId},
        {u"removed"_s, targetPath},
        {u"reloaded"_s, reloaded},
    };
    if (emitStructuredJson(opts, outObj)) return 0;
    writeLine(stdout, styled(u"Removed "_s + pluginId, kAnsiGreen, useAnsiColor()));
    return 0;
}

} // namespace lerp::shell::cli

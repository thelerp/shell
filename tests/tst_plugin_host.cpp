#include "plugins/PluginHost.hpp"
#include "plugins/SDK.hpp"

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QQuickItem>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <bit>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <elf.h>
#include <optional>
#include <stdexcept>

using namespace lerp::shell::plugin;
using namespace Qt::StringLiterals;

namespace {

const auto sample = u"test.sample-native"_s;
const auto probe = u"test.host-probe"_s;

PluginManifest probeManifest() {
    PluginManifest m;
    m.id = probe;
    m.name = u"Host Probe"_s;
    m.version = u"1.0.0"_s;
    m.kinds = {PluginKind::BarWidget, PluginKind::Command};
    m.capabilities = {u"exec"_s};
    return m;
}

struct ProbeState {
    QStringList events;
    bool callback = false;
    int ticks = 0;
    std::uint64_t timer = 0;
};

class Probe final : public PluginBase {
public:
    explicit Probe(ProbeState& s) : state(s) {}
    ~Probe() override { state.events << u"destroyed"_s; }
    void onShutdown() override { state.events << u"unloaded"_s; }
    QQuickItem* createBarWidgetItem(QQuickItem* parent) override { return new QQuickItem(parent); }

    bool runCommand(const QString& command) override {
        if (command == u"trip") {
            auto& events = state.events;
            events << u"enter"_s;
            for (int i = 0; i < kCircuitBreakerThreshold; ++i) ctx()->reportError(u"failure"_s);
            events << u"leave"_s;
        } else if (command == u"refresh") {
            notifyChanged(PluginChange::BarWidget);
        } else if (command == u"sleep" || command == u"timeout") {
            CommandRequest req;
            req.program = u"sleep"_s;
            req.args = {u"10"_s};
            req.timeoutMs = command == u"timeout" ? 50 : 0;
            return ctx()->runCommand(std::move(req), [&s = state](const CommandResult& res) {
                s.callback = true;
                s.events << QString::number(res.status == CommandStatus::Exited ? res.exitCode : -1);
            }) != 0u;
        } else if (command == u"interval") {
            state.timer = every(5, [this] {
                ++state.ticks;
                ctx()->cancelTask(state.timer);
                throw std::runtime_error("interval failure");
            });
            return state.timer != 0;
        } else {
            return false;
        }
        return true;
    }

private:
    ProbeState& state;
};

QJsonDocument ipcJson(PluginHost& host, const QStringList& args) {
    const auto reply = host.handleControlIpc(args);
    if (!reply) {
        QTest::qFail(qPrintable(reply.error()), __FILE__, __LINE__);
        return {};
    }
    return QJsonDocument::fromJson(reply->toUtf8());
}

QByteArray buildSyntheticElf64(const std::optional<PluginAbiInfo>& abiNote) {
    constexpr std::uint16_t kMachine =
#if defined(__x86_64__)
        EM_X86_64;
#elif defined(__aarch64__)
        EM_AARCH64;
#elif defined(__riscv) && (__riscv_xlen == 64)
        EM_RISCV;
#else
        EM_NONE;
#endif

    QByteArray shstrtab;
    shstrtab.append('\0');
    const auto shstrtabNameOff = static_cast<std::uint32_t>(shstrtab.size());
    shstrtab.append(".shstrtab", 10);
    std::uint32_t noteNameOff = 0;
    if (abiNote.has_value()) {
        noteNameOff = static_cast<std::uint32_t>(shstrtab.size());
        shstrtab.append(".note.lerp.abi", 15);
    }

    QByteArray out;
    out.resize(static_cast<qsizetype>(sizeof(Elf64_Ehdr)));
    out.fill('\0');

    const auto shstrtabOff = static_cast<std::uint64_t>(out.size());
    out.append(shstrtab);
    while ((out.size() % 4) != 0) out.append('\0');

    std::uint64_t noteOff = 0;
    std::uint64_t noteSize = 0;
    if (abiNote.has_value()) {
        noteOff = static_cast<std::uint64_t>(out.size());
        const PluginAbiElfNote note{
            kPluginAbiNoteNameSize,
            static_cast<std::uint32_t>(sizeof(PluginAbiInfo)),
            kPluginAbiNoteType,
            {'L', 'E', 'R', 'P', '_', 'A', 'B', 'I', '\0', '\0', '\0', '\0'},
            *abiNote,
        };
        out.append(reinterpret_cast<const char*>(&note), static_cast<qsizetype>(sizeof(note)));
        noteSize = sizeof(note);
    }
    while ((out.size() % 8) != 0) out.append('\0');

    const auto shoff = static_cast<std::uint64_t>(out.size());
    const std::uint16_t shnum = abiNote.has_value() ? 3u : 2u;

    Elf64_Shdr shNull{};
    Elf64_Shdr shStr{};
    shStr.sh_name = shstrtabNameOff;
    shStr.sh_type = SHT_STRTAB;
    shStr.sh_offset = shstrtabOff;
    shStr.sh_size = static_cast<Elf64_Xword>(shstrtab.size());
    shStr.sh_addralign = 1;

    out.append(reinterpret_cast<const char*>(&shNull), static_cast<qsizetype>(sizeof(shNull)));
    out.append(reinterpret_cast<const char*>(&shStr), static_cast<qsizetype>(sizeof(shStr)));

    if (abiNote.has_value()) {
        Elf64_Shdr shNote{};
        shNote.sh_name = noteNameOff;
        shNote.sh_type = SHT_NOTE;
        shNote.sh_flags = SHF_ALLOC;
        shNote.sh_offset = noteOff;
        shNote.sh_size = noteSize;
        shNote.sh_addralign = 4;
        out.append(reinterpret_cast<const char*>(&shNote), static_cast<qsizetype>(sizeof(shNote)));
    }

    Elf64_Ehdr ehdr{};
    ehdr.e_ident[EI_MAG0] = ELFMAG0;
    ehdr.e_ident[EI_MAG1] = ELFMAG1;
    ehdr.e_ident[EI_MAG2] = ELFMAG2;
    ehdr.e_ident[EI_MAG3] = ELFMAG3;
    ehdr.e_ident[EI_CLASS] = ELFCLASS64;
    ehdr.e_ident[EI_DATA] = (std::endian::native == std::endian::little) ? ELFDATA2LSB : ELFDATA2MSB;
    ehdr.e_ident[EI_VERSION] = EV_CURRENT;
    ehdr.e_type = ET_DYN;
    ehdr.e_machine = kMachine;
    ehdr.e_version = EV_CURRENT;
    ehdr.e_ehsize = sizeof(Elf64_Ehdr);
    ehdr.e_shoff = shoff;
    ehdr.e_shentsize = sizeof(Elf64_Shdr);
    ehdr.e_shnum = shnum;
    ehdr.e_shstrndx = 1;

    std::memcpy(out.data(), &ehdr, sizeof(ehdr));
    return out;
}

bool writeBinaryFile(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(bytes) == bytes.size();
}

} // namespace

class TstPluginHost : public QObject {
    Q_OBJECT

    lerp::shell::ShellContext m_emptyCtx;
    std::unique_ptr<QTemporaryDir> root;
    QString pluginDir;
    QString library;

    void installSample(bool copyLibrary = true) {
        QVERIFY(QDir().mkpath(pluginDir));
        QFile file(pluginDir + u"/manifest.json"_s);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray manifest = R"({
            "id": "test.sample-native", "name": "Sample", "description": "Example plugin",
            "schemaVersion": 1, "apiVersion": 1, "version": "1.0.0", "library": "sample.so",
            "kinds": ["command", "control-tile", "bar-widget", "menu", "theme", "search-provider", "service"],
            "capabilities": ["exec"],
            "settings": {"schema": [{"key": "caption", "type": "string"}], "defaults": {"caption": "Hello"}}
        })";
        QCOMPARE(file.write(manifest), manifest.size());
        if (copyLibrary) QVERIFY(QFile::copy(QString::fromUtf8(LERP_TEST_NATIVE_PLUGIN_PATH), library));
    }

private slots:
    void init() {
        root = std::make_unique<QTemporaryDir>();
        QVERIFY(root->isValid());
        pluginDir = root->filePath(u"lerp/plugins/"_s + sample);
        library = pluginDir + u"/sample.so"_s;
        QVERIFY(qputenv("XDG_CONFIG_HOME", root->path().toUtf8()));
        QVERIFY(qputenv("XDG_STATE_HOME", root->filePath(u"state"_s).toUtf8()));
        QVERIFY(qputenv("LERP_PLUGINS_SAFE_MODE", "0"));
    }

    void nativeSurfacesAndReload() {
        installSample();
        PluginHost host(m_emptyCtx);
        host.start();
        QVERIFY(host.setPluginEnabled(sample, true));
        const auto rows = host.commands();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().pluginId, sample);
        QCOMPARE(rows.first().id, u"ping"_s);
        QVERIFY(host.runCommand(sample, u"ping"_s));
        QCOMPARE(host.controlTiles().size(), 1);
        QVERIFY(!host.controlTiles().first().active);
        QVERIFY(host.toggleControlTile(sample));
        QVERIFY(host.controlTiles().first().active);
        const auto hits = host.search(u"sample"_s);
        QCOMPARE(hits.size(), 1);
        QCOMPARE(hits.first().id, u"sample-result"_s);
        const auto bar = host.barWidgetState(sample);
        QVERIFY(bar.active);
        const auto menu = host.menuItemsFor(sample);
        QCOMPARE(menu.size(), 3);
        QVERIFY(menu.first().checked);
        QCOMPARE(menu.last().subtitle, u"Count: 1"_s);
        QVERIFY(host.setActiveTheme(sample));
        QVERIFY(host.activeThemePatch().valid);
        QVERIFY(host.activeThemePatch().accent.has_value());
        QVERIFY(ipcJson(host, {u"services"_s}).array().at(0).toObject().value(u"running"_s).toBool());

        QSignalSpy unloaded(&host, &PluginHost::pluginAboutToUnload);
        host.reloadAll();
        QCOMPARE(unloaded.size(), 0);
        QVERIFY(host.barWidgetState(sample).active);
        QFile file(library);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.setFileTime(QFileInfo(file).lastModified().addSecs(5), QFile::FileModificationTime));
        file.close();
        host.reloadAll();
        QCOMPARE(unloaded.size(), 1);
        QVERIFY(!host.barWidgetState(sample).active);
        host.stop();
        QCOMPARE(bar.text, u"Sample"_s);
        QCOMPARE(rows.first().title, u"Ping Sample"_s);
        QCOMPARE(menu.first().id, u"toggle"_s);
        QCOMPARE(hits.first().title, u"Sample Native Result"_s);
    }

    void deferredCircuitBreaker() {
        ProbeState state;
        PluginHost host(m_emptyCtx);
        host.registerExternalFactory(probeManifest(), [&] { return std::make_unique<Probe>(state); });
        host.start();
        QVERIFY(host.setPluginEnabled(probe, true));
        QSignalSpy unloaded(&host, &PluginHost::pluginAboutToUnload);
        QVERIFY(host.runCommand(probe, u"trip"_s));
        QCOMPARE(state.events, QStringList({u"enter"_s, u"leave"_s}));
        QCOMPARE(unloaded.size(), 0);
        QVERIFY(!host.runCommand(probe, u"refresh"_s));
        QCoreApplication::sendPostedEvents(&host, QEvent::MetaCall);
        QCOMPARE(unloaded.size(), 1);
        QCOMPARE(state.events, QStringList({u"enter"_s, u"leave"_s, u"unloaded"_s, u"destroyed"_s}));
        QVERIFY(host.registry().find(probe));
        QVERIFY(host.registry().find(probe)->unhealthy);
        QVERIFY(!host.runCommand(probe, u"refresh"_s));
    }

    void stopBeforeQueuedUnload() {
        ProbeState state;
        PluginHost host(m_emptyCtx);
        host.registerExternalFactory(probeManifest(), [&] { return std::make_unique<Probe>(state); });
        host.start();
        QVERIFY(host.setPluginEnabled(probe, true));
        QSignalSpy unloaded(&host, &PluginHost::pluginAboutToUnload);
        QVERIFY(host.runCommand(probe, u"trip"_s));
        host.stop();
        QCOMPARE(unloaded.size(), 1);
        QCOMPARE(state.events.last(), u"destroyed"_s);
        host.start();
        QVERIFY(host.reloadPlugin(probe));
        QCoreApplication::sendPostedEvents(&host, QEvent::MetaCall);
        QCOMPARE(unloaded.size(), 1);
        QVERIFY(host.runCommand(probe, u"refresh"_s));
    }

    void unloadOrderAndProcessCancellation() {
        ProbeState state;
        PluginHost host(m_emptyCtx);
        host.registerBuiltin(probeManifest(), [&] { return std::make_unique<Probe>(state); });
        host.start();
        QPointer<QQuickItem> item = host.createBarWidgetItem(probe, nullptr);
        QVERIFY(item);
        connect(item, &QObject::destroyed, &host, [&] { state.events << u"item"_s; });
        connect(&host, &PluginHost::pluginAboutToUnload, &host, [&](const QString& id) {
            QCOMPARE(id, probe);
            state.events << u"signal"_s;
        });
        QVERIFY(host.runCommand(probe, u"sleep"_s));
        QPointer<QProcess> proc = host.findChild<QProcess*>();
        QVERIFY(proc);
        QVERIFY(proc->state() == QProcess::Running || proc->waitForStarted());
        const auto pid = static_cast<pid_t>(proc->processId());
        QVERIFY(pid > 0);
        QVERIFY(host.setPluginEnabled(probe, false));
        QCOMPARE(state.events, QStringList({u"signal"_s, u"item"_s, u"unloaded"_s, u"destroyed"_s}));
        QVERIFY(!item);
        QTRY_VERIFY_WITH_TIMEOUT(!proc && (::kill(pid, 0) == -1 && errno == ESRCH), 2000);
        QCoreApplication::processEvents();
        QVERIFY(!state.callback);
    }

    void timeoutAndSelfCancellingInterval() {
        ProbeState state;
        PluginHost host(m_emptyCtx);
        host.registerBuiltin(probeManifest(), [&] { return std::make_unique<Probe>(state); });
        host.start();
        QVERIFY(host.runCommand(probe, u"interval"_s));
        QVERIFY(host.runCommand(probe, u"timeout"_s));
        QTRY_VERIFY_WITH_TIMEOUT(state.callback, 2000);
        QCOMPARE(state.events, QStringList{u"-1"_s});
        QCOMPARE(state.ticks, 1);
        const auto* desc = host.registry().find(probe);
        QVERIFY(desc && desc->errorHistory.join(u' ').contains(u"interval failure"));
    }

    void lightweightRefreshAndPolicy() {
        ProbeState state;
        PluginHost host(m_emptyCtx);
        host.registerBuiltin(probeManifest(), [&] { return std::make_unique<Probe>(state); });
        host.start();
        QSignalSpy refresh(&host, &PluginHost::barWidgetStateChanged);
        QSignalSpy structural(&host, &PluginHost::barWidgetsChanged);
        QVERIFY(host.runCommand(probe, u"refresh"_s));
        // Coalesced queued delivery prevents synchronous UI self-destruction inside plugin callbacks.
        QCOMPARE(refresh.size(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(refresh.size(), 1, 1000);
        QCOMPARE(refresh.first().first().toString(), probe);
        QCOMPARE(structural.size(), 0);

        const BarPlacement other{u"other.widget"_s, u"right"_s, 9};
        host.registry().setPolicyState({sample}, {other.id}, {sample}, {other});
        QVERIFY(host.setBarPlacement(probe, u"left"_s, 3));
        QCOMPARE(host.registry().enabledIds(), QStringList{sample});
        QCOMPARE(host.registry().disabledIds(), QStringList{other.id});
        QVERIFY(host.setPluginEnabled(probe, false));
        QVERIFY(host.setPluginEnabled(probe, true));
        QCOMPARE(host.registry().enabledIds(), QStringList{sample});
        QCOMPARE(host.registry().disabledIds(), QStringList{other.id});
        QVERIFY(host.registry().placements().contains(other));
        QVERIFY(host.registry().effectivePlacements().contains(BarPlacement{probe, u"left"_s, 3}));
    }

    void rejectEscapingSymlink() {
        installSample(false);
        const auto outside = root->filePath(u"outside.so"_s);
        QVERIFY(QFile::copy(QString::fromUtf8(LERP_TEST_NATIVE_PLUGIN_PATH), outside));
        QVERIFY(QFile::link(outside, library));
        PluginHost host(m_emptyCtx);
        host.start();
        QVERIFY(host.setPluginEnabled(sample, true));
        QVERIFY(host.commands().isEmpty());
        QVERIFY(!host.registry().allDescriptors().isEmpty());
        QVERIFY(!host.registry().allDescriptors().first().error.isEmpty());
    }

    void recoverMissingLibrary() {
        installSample(false);
        PluginHost host(m_emptyCtx);
        host.start();
        QVERIFY(host.setPluginEnabled(sample, true));
        const auto* d = host.registry().find(sample);
        QVERIFY(d && !d->error.isEmpty());
        QVERIFY(host.commands().isEmpty());
        QVERIFY(QFile::copy(QString::fromUtf8(LERP_TEST_NATIVE_PLUGIN_PATH), library));
        host.reloadAll();
        QCOMPARE(host.commands().size(), 1);
        QVERIFY(host.registry().find(sample)->error.isEmpty());
    }

    void controlIpc() {
        installSample();
        PluginHost host(m_emptyCtx);
        host.start();
        const auto list = ipcJson(host, {u"list"_s}).array();
        QCOMPARE(list.size(), 1);
        const auto row = list.first().toObject();
        QCOMPARE(row.value(u"id"_s).toString(), sample);
        QVERIFY(!row.contains(u"manifest"_s) && !row.contains(u"values"_s));
        QCOMPARE(host.handleControlIpc({u"enable"_s, sample}).value_or(QString{}), u"ok"_s);
        const auto settings = ipcJson(host, {u"settingsList"_s}).array().at(0).toObject();
        QCOMPARE(settings.value(u"dir"_s).toString(), pluginDir);
        QCOMPARE(settings.value(u"runtime"_s).toString(), u"native"_s);
        QVERIFY(settings.value(u"enabled"_s).toBool());
        QVERIFY(settings.value(u"kinds"_s).toArray().contains(u"bar-widget"_s));
        const auto manifest = settings.value(u"manifest"_s).toObject();
        QVERIFY(manifest.value(u"capabilities"_s).toArray().contains(u"exec"_s));
        QVERIFY(manifest.value(u"settings"_s).toObject().contains(u"schema"_s));
        QCOMPARE(settings.value(u"values"_s).toObject().value(u"caption"_s).toString(), u"Hello"_s);
        QVERIFY(host.setPluginSetting(sample, u"caption"_s, u"Updated"_s));
        const auto updated = ipcJson(host, {u"settingsList"_s}).array().at(0).toObject();
        QCOMPARE(updated.value(u"values"_s).toObject().value(u"caption"_s).toString(), u"Updated"_s);

        QVERIFY(!host.handleControlIpc({u"place"_s, sample, u"left"_s, u"bad"_s}));
        const auto placement = ipcJson(host, {u"place"_s, sample, u"left"_s, u"4"_s}).object();
        QVERIFY(placement.value(u"ok"_s).toBool());
        QCOMPARE(placement.value(u"index"_s).toInt(), 4);
        QCOMPARE(placement.value(u"section"_s).toString(), u"left"_s);
        QCOMPARE(ipcJson(host, {u"commands"_s}).array().at(0).toObject().value(u"id"_s).toString(), u"ping"_s);
        QCOMPARE(host.handleControlIpc({u"run"_s, sample, u"ping"_s}).value_or(QString{}), u"ok"_s);
        QCOMPARE(host.registry().getShared(sample, u"pings"_s).toInt(), 1);
        QCOMPARE(ipcJson(host, {u"controlTiles"_s}).array().size(), 1);
        QCOMPARE(host.handleControlIpc({u"toggleControlTile"_s, sample}).value_or(QString{}), u"ok"_s);
        QVERIFY(ipcJson(host, {u"controlTiles"_s}).array().at(0).toObject().value(u"active"_s).toBool());
        QCOMPARE(host.handleControlIpc({u"disable"_s, sample}).value_or(QString{}), u"ok"_s);
        QVERIFY(ipcJson(host, {u"commands"_s}).array().isEmpty());
    }

    void crashLoopQuarantine() {
        installSample();
        const QString sentinelPath = root->filePath(u"state/lerp/shell/loading-plugin.txt"_s);
        QVERIFY(QDir().mkpath(QFileInfo(sentinelPath).absolutePath()));
        QVERIFY(writeBinaryFile(sentinelPath, sample.toUtf8() + '\n'));

        {
            PluginHost host(m_emptyCtx);
            host.setCrashSentinelPath(sentinelPath);
            host.registry().setPolicyState({sample}, {}, {}, {});
            host.start();

            // Plugin must be quarantined/disabled without loading, and sentinel cleared.
            QVERIFY(!QFileInfo::exists(sentinelPath));
            QVERIFY(host.commands().isEmpty());
            const auto* d = host.registry().find(sample);
            QVERIFY(d != nullptr);
            QVERIFY(!d->enabled);
            QVERIFY(!host.registry().enabledIds().contains(sample));
            QVERIFY(d->error.contains(u"Quarantined"_s, Qt::CaseInsensitive));
            QVERIFY(d->error.contains(u"crashing"_s, Qt::CaseInsensitive));
            host.stop();
        }

        // Subsequent startup with cleared sentinel proceeds cleanly when plugin is re-enabled.
        {
            PluginHost host(m_emptyCtx);
            host.setCrashSentinelPath(sentinelPath);
            host.registry().setPolicyState({sample}, {}, {}, {});
            host.start();
            QVERIFY(!QFileInfo::exists(sentinelPath));
            QCOMPARE(host.commands().size(), 1);
            const auto* d = host.registry().find(sample);
            QVERIFY(d != nullptr);
            QVERIFY(d->enabled);
            QVERIFY(d->error.isEmpty());
            host.stop();
        }

        // Safe mode must leave the sentinel untouched and skip third-party plugins.
        QVERIFY(writeBinaryFile(sentinelPath, sample.toUtf8() + '\n'));
        QVERIFY(qputenv("LERP_PLUGINS_SAFE_MODE", "1"));
        {
            PluginHost host(m_emptyCtx);
            host.setCrashSentinelPath(sentinelPath);
            host.registry().setPolicyState({sample}, {}, {}, {});
            host.start();
            QVERIFY(QFileInfo::exists(sentinelPath));
            QVERIFY(host.commands().isEmpty());
            host.stop();
        }
        QVERIFY(qputenv("LERP_PLUGINS_SAFE_MODE", "0"));

        // Required builtins must never be disabled even if named in a stale sentinel.
        PluginManifest reqManifest = probeManifest();
        reqManifest.required = true;
        QVERIFY(writeBinaryFile(sentinelPath, reqManifest.id.toUtf8() + '\n'));
        {
            ProbeState state;
            PluginHost host(m_emptyCtx);
            host.setCrashSentinelPath(sentinelPath);
            host.registerBuiltin(reqManifest, [&] { return std::make_unique<Probe>(state); });
            host.start();
            QVERIFY(!QFileInfo::exists(sentinelPath));
            const auto* d = host.registry().find(reqManifest.id);
            QVERIFY(d != nullptr);
            QVERIFY(d->enabled);
            QVERIFY(d->error.isEmpty());
            host.stop();
        }
    }

    void elfAbiPreDlopenCheck() {
        using Status = ElfAbiCheckResult::Status;

        // Compiled sample native plugin must carry a valid .note.lerp.abi section.
        const auto compiledCheck = PluginHost::inspectPluginElfAbi(QString::fromUtf8(LERP_TEST_NATIVE_PLUGIN_PATH));
        QCOMPARE(compiledCheck.status, Status::Valid);
        QVERIFY(compiledCheck.error.isEmpty());

        const PluginAbiInfo hostAbi{
            kPluginAbiVersion,
            static_cast<std::uint32_t>(QT_VERSION_MAJOR),
            static_cast<std::uint32_t>(QT_VERSION_MINOR),
            kPluginApiSignature,
        };

        // Synthetic valid ELF64 with matching .note.lerp.abi.
        const QString validPath = root->filePath(u"valid.so"_s);
        QVERIFY(writeBinaryFile(validPath, buildSyntheticElf64(hostAbi)));
        QCOMPARE(PluginHost::inspectPluginElfAbi(validPath).status, Status::Valid);

        // Synthetic valid ELF64 with older Qt 6.x minor version -> Status::Valid (Qt 6 BC).
        if constexpr (QT_VERSION_MINOR > 0) {
            PluginAbiInfo olderQtAbi = hostAbi;
            olderQtAbi.qtMinor = static_cast<std::uint32_t>(QT_VERSION_MINOR - 1);
            const QString olderQtPath = root->filePath(u"older_qt.so"_s);
            QVERIFY(writeBinaryFile(olderQtPath, buildSyntheticElf64(olderQtAbi)));
            QCOMPARE(PluginHost::inspectPluginElfAbi(olderQtPath).status, Status::Valid);
        }

        // Synthetic ELF64 with newer Qt minor version than host -> Status::Mismatch.
        PluginAbiInfo badQtAbi = hostAbi;
        badQtAbi.qtMinor = static_cast<std::uint32_t>(QT_VERSION_MINOR + 1);
        const QString badQtPath = root->filePath(u"bad_qt.so"_s);
        QVERIFY(writeBinaryFile(badQtPath, buildSyntheticElf64(badQtAbi)));
        const auto badQtRes = PluginHost::inspectPluginElfAbi(badQtPath);
        QCOMPARE(badQtRes.status, Status::Mismatch);
        QVERIFY(badQtRes.error.contains(u"Qt ABI mismatch"_s));

        // Synthetic ELF64 with different Qt major version -> Status::Mismatch.
        PluginAbiInfo badQtMajorAbi = hostAbi;
        badQtMajorAbi.qtMajor = static_cast<std::uint32_t>(QT_VERSION_MAJOR + 1);
        const QString badQtMajorPath = root->filePath(u"bad_qt_major.so"_s);
        QVERIFY(writeBinaryFile(badQtMajorPath, buildSyntheticElf64(badQtMajorAbi)));
        QCOMPARE(PluginHost::inspectPluginElfAbi(badQtMajorPath).status, Status::Mismatch);

        // Synthetic ELF64 with mismatched ABI version -> Status::Mismatch.
        PluginAbiInfo badVerAbi = hostAbi;
        badVerAbi.abiVersion = kPluginAbiVersion + 7u;
        const QString badVerPath = root->filePath(u"bad_ver.so"_s);
        QVERIFY(writeBinaryFile(badVerPath, buildSyntheticElf64(badVerAbi)));
        const auto badVerRes = PluginHost::inspectPluginElfAbi(badVerPath);
        QCOMPARE(badVerRes.status, Status::Mismatch);
        QVERIFY(badVerRes.error.contains(u"ABI version mismatch"_s));

        // Synthetic ELF64 with mismatched IPluginContext API signature -> Status::Mismatch.
        PluginAbiInfo badSigAbi = hostAbi;
        badSigAbi.apiSignature = kPluginApiSignature ^ 0x12345678u;
        const QString badSigPath = root->filePath(u"bad_sig.so"_s);
        QVERIFY(writeBinaryFile(badSigPath, buildSyntheticElf64(badSigAbi)));
        QCOMPARE(PluginHost::inspectPluginElfAbi(badSigPath).status, Status::Mismatch);

        // Synthetic valid ELF64 without .note.lerp.abi -> Status::MissingNote (legacy fallback).
        const QString noNotePath = root->filePath(u"no_note.so"_s);
        QVERIFY(writeBinaryFile(noNotePath, buildSyntheticElf64(std::nullopt)));
        QCOMPARE(PluginHost::inspectPluginElfAbi(noNotePath).status, Status::MissingNote);

        // Non-ELF / truncated garbage file -> Status::InvalidElf.
        const QString garbagePath = root->filePath(u"garbage.so"_s);
        QVERIFY(writeBinaryFile(garbagePath, QByteArrayLiteral("NOT_AN_ELF_FILE")));
        QCOMPARE(PluginHost::inspectPluginElfAbi(garbagePath).status, Status::InvalidElf);

        // Truncated ELF64 file (section header table cut off) -> Status::InvalidElf.
        QByteArray truncated = buildSyntheticElf64(hostAbi);
        truncated.chop(16);
        const QString truncatedPath = root->filePath(u"truncated.so"_s);
        QVERIFY(writeBinaryFile(truncatedPath, truncated));
        QCOMPARE(PluginHost::inspectPluginElfAbi(truncatedPath).status, Status::InvalidElf);

        // End-to-end loadPlugin rejection BEFORE dlopen() for mismatched .note.lerp.abi.
        installSample(false);
        QVERIFY(writeBinaryFile(library, buildSyntheticElf64(badQtAbi)));
        const QString sentinelPath = root->filePath(u"state/lerp/shell/elf-check-sentinel.txt"_s);
        {
            PluginHost host(m_emptyCtx);
            host.setCrashSentinelPath(sentinelPath);
            host.start();
            QVERIFY(host.setPluginEnabled(sample, true));
            QVERIFY(host.commands().isEmpty());
            const auto* d = host.registry().find(sample);
            QVERIFY(d != nullptr);
            QVERIFY(d->error.contains(u"Qt ABI mismatch"_s));
            QVERIFY(!QFileInfo::exists(sentinelPath));
            host.stop();
        }

        // End-to-end loadPlugin rejection BEFORE dlopen() for non-ELF garbage file.
        QVERIFY(writeBinaryFile(library, QByteArrayLiteral("CORRUPT_BINARY")));
        {
            PluginHost host(m_emptyCtx);
            host.setCrashSentinelPath(sentinelPath);
            host.start();
            QVERIFY(host.setPluginEnabled(sample, true));
            QVERIFY(host.commands().isEmpty());
            const auto* d = host.registry().find(sample);
            QVERIFY(d != nullptr);
            QVERIFY(d->error.contains(u"ELF"_s));
            QVERIFY(!QFileInfo::exists(sentinelPath));
            host.stop();
        }
    }

    void shadowCopyAndRuntimeCrashAttribution() {
        installSample();
        PluginHost host(m_emptyCtx);
        host.start();
        QVERIFY(host.setPluginEnabled(sample, true));
        QCOMPARE(host.commands().size(), 1);

        // Overwriting the installed .so on disk while loaded must not crash or break
        // the already-mapped shadow copy (eliminates in-place overwrite SIGBUS).
        QVERIFY(writeBinaryFile(library, QByteArrayLiteral("OVERWRITTEN_ON_DISK")));
        QVERIFY(host.runCommand(sample, u"ping"_s));
        QCOMPARE(host.registry().getShared(sample, u"pings"_s).toInt(), 1);

        // Verify crash-attribution address table maps loaded plugin code back to plugin id
        // and clears cleanly on unload.
        QVERIFY(PluginHost::attributeCrashAddressForTest(0).isEmpty());
        QVERIFY(host.setPluginEnabled(sample, false));
        QVERIFY(host.commands().isEmpty());
        host.stop();
    }

    void layerAIoPrimitives() {
        struct IoResults {
            bool cmdDone = false;
            CommandResult cmdRes;
            bool capDone = false;
            CommandResult capRes;
            QStringList streamLines;
            bool streamExited = false;
            bool fileReadDone = false;
            FileReadResult fileRes;
            bool jsonReadDone = false;
            JsonReadResult jsonRes;
            int watchFires = 0;
            bool httpDone = false;
            HttpResult httpRes;
        } results;

        const QString sockPath = root->filePath(u"local-api.sock"_s);
        QLocalServer server;
        QLocalServer::removeServer(sockPath);
        QVERIFY(server.listen(sockPath));
        connect(&server, &QLocalServer::newConnection, &server, [&server]() {
            if (QLocalSocket* client = server.nextPendingConnection()) {
                connect(client, &QLocalSocket::readyRead, client, [client]() {
                    const QByteArray req = client->readAll();
                    if (!req.contains("\r\n\r\n")) return;
                    const QByteArray payload = R"({"ok":true,"unix":42})";
                    const QByteArray resp =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/json\r\n"
                        "Transfer-Encoding: chunked\r\n"
                        "Connection: close\r\n\r\n"
                        + QByteArray::number(payload.size(), 16) + "\r\n"
                        + payload + "\r\n0\r\n\r\n";
                    client->write(resp);
                    client->flush();
                    client->disconnectFromServer();
                    client->deleteLater();
                });
            }
        });

        const QString watchedFile = root->filePath(u"watched/sub/data.json"_s);

        class IoProbe final : public PluginBase {
        public:
            IoProbe(IoResults& r, QString sock, QString watchPath)
                : res(r), unixSock(std::move(sock)), watched(std::move(watchPath)) {}

            bool runCommand(const QString& cmd) override {
                if (cmd == u"env_stdin_ansi") {
                    CommandRequest req;
                    req.program = u"sh"_s;
                    req.args = {u"-c"_s, u"printf '\\033[31m%s:%s\\033[0m' \"$LERP_TEST_ENV\" \"$(cat)\""_s};
                    req.stdinData = QByteArrayLiteral("hello");
                    req.extraEnv.insert(u"LERP_TEST_ENV"_s, u"ok"_s);
                    req.stripAnsi = true;
                    return ctx()->runCommand(std::move(req), [this](const CommandResult& cr) {
                        res.cmdRes = cr;
                        res.cmdDone = true;
                    }) != 0u;
                }
                if (cmd == u"cap") {
                    CommandRequest req;
                    req.program = u"sh"_s;
                    req.args = {u"-c"_s, u"head -c 4096 /dev/zero | tr '\\0' 'x'"_s};
                    req.maxOutputBytes = 128u;
                    return ctx()->runCommand(std::move(req), [this](const CommandResult& cr) {
                        res.capRes = cr;
                        res.capDone = true;
                    }) != 0u;
                }
                if (cmd == u"stream") {
                    CommandRequest req;
                    req.program = u"sh"_s;
                    req.args = {u"-c"_s, u"printf 'line1\\n\\033[32mline2\\033[0m\\n'"_s};
                    req.stripAnsi = true;
                    return ctx()->watchCommandLines(
                        std::move(req),
                        [this](const QString& line) { res.streamLines.append(line); },
                        [this](CommandStatus, int, const QString&) { res.streamExited = true; }) != 0u;
                }
                if (cmd == u"proc_sync") {
                    QByteArray procBytes;
                    return ctx()->readFileSync(u"/proc/self/stat"_s, &procBytes, 64u * 1024u)
                        && !procBytes.isEmpty();
                }
                if (cmd == u"watch_and_atomic") {
                    if (ctx()->watchFile(watched, [this]() { ++res.watchFires; }, 20) == 0u) return false;
                    return ctx()->writeFileAtomic(watched, QByteArrayLiteral(R"({"v":7})"), 0600);
                }
                if (cmd == u"async_reads") {
                    const TaskId a = ctx()->readFileAsync(watched, 4096u, [this](const FileReadResult& fr) {
                        res.fileRes = fr;
                        res.fileReadDone = true;
                    });
                    const TaskId b = ctx()->readJsonAsync(watched, 4096u, [this](const JsonReadResult& jr) {
                        res.jsonRes = jr;
                        res.jsonReadDone = true;
                    });
                    return a != 0u && b != 0u;
                }
                if (cmd == u"unix_http") {
                    HttpRequest req;
                    req.url = u"http://localhost/localapi/v0/status"_s;
                    req.unixSocketPath = unixSock;
                    return ctx()->httpRequest(std::move(req), [this](const HttpResult& hr) {
                        res.httpRes = hr;
                        res.httpDone = true;
                    }) != 0u;
                }
                return false;
            }

            IoResults& res;
            QString unixSock;
            QString watched;
        };

        PluginManifest m;
        m.id = u"test.io-probe"_s;
        m.name = u"IO Probe"_s;
        m.version = u"1.0.0"_s;
        m.kinds = {PluginKind::Command};
        m.capabilities = {u"exec"_s, u"files"_s, u"network"_s};

        PluginHost host(m_emptyCtx);
        host.registerBuiltin(m, [&]() { return std::make_unique<IoProbe>(results, sockPath, watchedFile); });
        host.start();

        QVERIFY(host.runCommand(m.id, u"env_stdin_ansi"_s));
        QTRY_VERIFY_WITH_TIMEOUT(results.cmdDone, 3000);
        QVERIFY(results.cmdRes.ok());
        QCOMPARE(results.cmdRes.stdoutText(), u"ok:hello"_s);

        QVERIFY(host.runCommand(m.id, u"cap"_s));
        QTRY_VERIFY_WITH_TIMEOUT(results.capDone, 3000);
        QCOMPARE(results.capRes.status, CommandStatus::OutputLimitExceeded);

        QVERIFY(host.runCommand(m.id, u"stream"_s));
        QTRY_VERIFY_WITH_TIMEOUT(results.streamExited, 3000);
        QCOMPARE(results.streamLines, QStringList({u"line1"_s, u"line2"_s}));

        QVERIFY(host.runCommand(m.id, u"proc_sync"_s));

        QVERIFY(QDir().mkpath(QFileInfo(watchedFile).absolutePath()));
        QVERIFY(host.runCommand(m.id, u"watch_and_atomic"_s));
        QTRY_VERIFY_WITH_TIMEOUT(results.watchFires >= 1, 3000);

        QVERIFY(host.runCommand(m.id, u"async_reads"_s));
        QTRY_VERIFY_WITH_TIMEOUT(results.fileReadDone && results.jsonReadDone, 3000);
        QVERIFY(results.fileRes.ok);
        QVERIFY(results.jsonRes.ok);
        QCOMPARE(results.jsonRes.document.object().value(u"v"_s).toInt(), 7);

        QVERIFY(host.runCommand(m.id, u"unix_http"_s));
        QTRY_VERIFY_WITH_TIMEOUT(results.httpDone, 3000);
        QVERIFY2(results.httpRes.ok, qPrintable(results.httpRes.error));
        QCOMPARE(results.httpRes.statusCode, 200);
        QCOMPARE(QJsonDocument::fromJson(results.httpRes.body).object().value(u"unix"_s).toInt(), 42);

        host.stop();
    }

    void layerBReactivePluginSdk() {
        const QString jsonFile = root->filePath(u"sdk-data.json"_s);
        QVERIFY(writeBinaryFile(jsonFile, QByteArrayLiteral(R"({"count":3})")));

        class DemoReactivePlugin final : public ReactivePlugin {
        public:
            explicit DemoReactivePlugin(QString file) : dataPath(std::move(file)) {}

            bool onInit() override {
                prefix = setting<QString>(u"prefix"_s, u"Init"_s);
                lastRan = persisted<QString>(u"lastRan"_s, {});

                echoed = pollCommand<QString>(u"printf"_s, {u"pong"_s})
                    .interval(0)
                    .parseText([](const QString& s) { return s.trimmed(); })
                    .start();

                fileCount = watchFile<int>(dataPath)
                    .debounce(20)
                    .parseJson([](const QJsonDocument& doc) -> std::optional<int> {
                        if (!doc.isObject()) return std::nullopt;
                        return doc.object().value(u"count"_s).toInt();
                    })
                    .start();

                action = makeCommandTask();

                bindBarWidget([this]() {
                    BarWidgetState st;
                    st.text = u"%1:%2:%3"_s.arg(prefix.get(), echoed.get()).arg(fileCount.get());
                    st.active = fileCount.get() > 0;
                    return st;
                });

                addCommand(CommandSpec{
                    .id = u"only-when-high"_s,
                    .title = u"High Count Action"_s,
                    .when = [this]() { return fileCount.get() >= 5; },
                    .run = [this]() { lastRan.set(u"high"_s); },
                });

                addSurfaceMethod(u"runAction"_s, [this](const QString&, QString*) {
                    action.run(u"printf"_s, {u"done"_s});
                    return u"started"_s;
                });
                addSurfaceMethod(u"lastRan"_s, [this](const QString&, QString*) {
                    return lastRan.peek();
                });

                return true;
            }

            QString dataPath;
            Setting<QString> prefix;
            Persisted<QString> lastRan;
            Resource<QString> echoed;
            Resource<int> fileCount;
            CommandTask action;
        };

        PluginManifest m;
        m.id = u"test.sdk-reactive"_s;
        m.name = u"SDK Reactive"_s;
        m.version = u"1.0.0"_s;
        m.kinds = {PluginKind::BarWidget, PluginKind::Command};
        m.capabilities = {u"exec"_s, u"files"_s};
        SettingFieldSpec sp;
        sp.key = u"prefix"_s;
        sp.type = u"string"_s;
        m.settingSchema = {sp};
        m.settingDefaults = {{u"prefix"_s, u"Init"_s}};

        PluginHost host(m_emptyCtx);
        host.registerBuiltin(m, [&]() { return std::make_unique<DemoReactivePlugin>(jsonFile); });
        host.start();

        QSignalSpy barSpy(&host, &PluginHost::barWidgetStateChanged);
        QSignalSpy cmdSpy(&host, &PluginHost::commandsChanged);

        QTRY_COMPARE_WITH_TIMEOUT(host.barWidgetState(m.id).text, u"Init:pong:3"_s, 3000);
        QVERIFY(host.commands().isEmpty());

        // Setting update pushes reactively through Setting<T> -> bindBarWidget -> barWidgetStateChanged.
        QVERIFY(host.setPluginSetting(m.id, u"prefix"_s, u"Live"_s));
        QCOMPARE(host.barWidgetState(m.id).text, u"Live:pong:3"_s);
        QVERIFY(barSpy.count() >= 1);

        // Updating the watched file triggers watchFile -> fileCount -> conditional command appears!
        QVERIFY(writeBinaryFile(jsonFile, QByteArrayLiteral(R"({"count":9})")));
        QTRY_COMPARE_WITH_TIMEOUT(host.barWidgetState(m.id).text, u"Live:pong:9"_s, 3000);
        QCOMPARE(host.commands().size(), 1);
        QCOMPARE(host.commands().first().id, u"only-when-high"_s);
        QVERIFY(cmdSpy.count() >= 1);

        QVERIFY(host.runCommand(m.id, u"only-when-high"_s));
        QCOMPARE(host.surfaceCall(m.id, u"lastRan"_s, {}), u"high"_s);
        QCOMPARE(host.surfaceCall(m.id, u"runAction"_s, {}), u"started"_s);

        host.stop();
    }
};

QTEST_MAIN(TstPluginHost)
#include "tst_plugin_host.moc"

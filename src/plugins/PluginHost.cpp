#include "plugins/PluginHost.hpp"
#include "plugins/PluginElfAbi.hpp"
#include "plugins/PluginHostIo.hpp"

#include "platform/MprisClient.hpp"
#include "platform/NotifDaemon.hpp"
#include "platform/PrivacyMonitor.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "plugins/PluginWindows.hpp"
#include "ui/ShellGlass.hpp"

#include <lerp/core/AudioBridge.h>
#include <lerp/core/BluetoothBridge.h>
#include <lerp/core/NetworkBridge.h>
#include <lerp/core/PluginScanner.h>
#include <lerp/core/RecorderBridge.h>
#include <lerp/core/SystemTypes.hpp>
#include <lerp/core/TypedSettings.h>
#include <lerp/kit/LerpKit.hpp>

#include <QClipboard>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QQuickItem>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStandardPaths>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <link.h>
#include <memory>
#include <mutex>
#include <type_traits>
#include <ucontext.h>
#include <unistd.h>
#include <utility>

namespace lerp::shell::plugin {

using namespace Qt::StringLiterals;

namespace {

// QLibrary's destructor alone does not request dlclose.
class NativeLibrary final : public QLibrary {
public:
    using QLibrary::QLibrary;
    ~NativeLibrary() override { if (isLoaded()) unload(); }
};

QString pluginRoot(const char* variable, const QString& fallback) {
    const QString root = qEnvironmentVariable(variable);
    return (root.isEmpty() ? QDir::homePath() + fallback : root) + u"/lerp/plugins"_s;
}

QString defaultCrashSentinelPath() {
    const QString stateDir = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation);
    const QString base = stateDir.isEmpty() ? (QDir::homePath() + u"/.local/state"_s) : stateDir;
    return base + u"/lerp/shell/loading-plugin.txt"_s;
}

QString pluginShadowDir() {
    const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    const QString base = runtimeDir.isEmpty()
        ? QStringLiteral("/tmp/lerp-shell-%1").arg(static_cast<qulonglong>(::getuid()))
        : (runtimeDir + u"/lerp-shell"_s);
    const QString dir = base + u"/plugins"_s;
    QDir().mkpath(dir);
    QFile::setPermissions(dir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return dir;
}

void cleanupStaleShadowLibraries() {
    QDir dir(pluginShadowDir());
    if (!dir.exists()) return;
    const QStringList entries = dir.entryList({u"*.so"_s, u"*.so.tmp"_s}, QDir::Files);
    for (const QString& name : entries) {
        dir.remove(name);
    }
}

QString stagePluginLibrary(const QString& pluginId, const QString& sourcePath, int revision) {
    static std::atomic<std::uint64_t> s_stageSeq{0};
    QString safeId = pluginId;
    for (QChar& ch : safeId) {
        if (!ch.isLetterOrNumber() && ch != u'-' && ch != u'_' && ch != u'.') ch = u'_';
    }
    const QString dir = pluginShadowDir();
    const QString dest = QStringLiteral("%1/%2-r%3-%4.so")
                             .arg(dir, safeId)
                             .arg(revision)
                             .arg(++s_stageSeq);
    QFile::remove(dest);
    if (!QFile::copy(sourcePath, dest)) {
        return {};
    }
    QFile::setPermissions(dest, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return dest;
}

// Async-signal-safe runtime plugin crash attribution table.
// Populated on the main thread at dlopen()/unload and read in the signal handler without locks.
constexpr std::size_t kMaxCrashTrackedPlugins = 64u;
constexpr std::size_t kMaxPluginRangesPerLib = 8u;

struct PluginCodeRange {
    std::uintptr_t start = 0;
    std::uintptr_t end = 0;
};

struct CrashPluginSlot {
    std::atomic<bool> valid{false};
    char pluginId[128]{};
    std::size_t rangeCount = 0;
    PluginCodeRange ranges[kMaxPluginRangesPerLib]{};
};

std::array<CrashPluginSlot, kMaxCrashTrackedPlugins> g_crashSlots{};
char g_crashSentinelBuf[512]{};
std::atomic<bool> g_crashSentinelReady{false};
thread_local char g_activePluginIdBuf[128]{};

void copyCStr(char* dst, std::size_t dstSize, const QByteArray& src) noexcept {
    if (dstSize == 0) return;
    const std::size_t n = std::min(static_cast<std::size_t>(src.size()), dstSize - 1u);
    if (n > 0) std::memcpy(dst, src.constData(), n);
    dst[n] = '\0';
}

void updateCrashSentinelBuffer(const QString& path) noexcept {
    const QByteArray encoded = QFile::encodeName(path);
    g_crashSentinelReady.store(false, std::memory_order_release);
    copyCStr(g_crashSentinelBuf, sizeof(g_crashSentinelBuf), encoded);
    g_crashSentinelReady.store(g_crashSentinelBuf[0] != '\0', std::memory_order_release);
}

struct ActivePluginScope final {
    char prev[128]{};
    bool active = false;

    explicit ActivePluginScope(const QString& pluginId, bool track) noexcept : active(track) {
        if (!track) return;
        std::memcpy(prev, g_activePluginIdBuf, sizeof(prev));
        copyCStr(g_activePluginIdBuf, sizeof(g_activePluginIdBuf), pluginId.toUtf8());
    }

    ~ActivePluginScope() {
        if (active) std::memcpy(g_activePluginIdBuf, prev, sizeof(prev));
    }
};

struct PhdrScanCtx {
    QByteArray needle;
    PluginCodeRange* outRanges = nullptr;
    std::size_t maxRanges = 0;
    std::size_t count = 0;
};

int collectPluginExecRanges(struct dl_phdr_info* info, std::size_t, void* data) {
    auto* ctx = static_cast<PhdrScanCtx*>(data);
    if (!info || !info->dlpi_name || info->dlpi_name[0] == '\0') return 0;
    if (std::strcmp(info->dlpi_name, ctx->needle.constData()) != 0) return 0;
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_LOAD || (ph.p_flags & PF_X) == 0) continue;
        if (ctx->count >= ctx->maxRanges) break;
        const std::uintptr_t start = static_cast<std::uintptr_t>(info->dlpi_addr + ph.p_vaddr);
        const std::uintptr_t end = start + static_cast<std::uintptr_t>(ph.p_memsz);
        ctx->outRanges[ctx->count++] = PluginCodeRange{start, end};
    }
    return 1;
}

void registerCrashPluginRanges(const QString& pluginId, const QString& loadedPath) {
    const QByteArray utf8Id = pluginId.toUtf8();
    const QByteArray encodedPath = QFile::encodeName(loadedPath);
    if (utf8Id.isEmpty() || encodedPath.isEmpty()) return;

    PluginCodeRange found[kMaxPluginRangesPerLib]{};
    PhdrScanCtx scan{encodedPath, found, kMaxPluginRangesPerLib, 0};
    ::dl_iterate_phdr(collectPluginExecRanges, &scan);
    if (scan.count == 0) return;

    for (auto& slot : g_crashSlots) {
        if (slot.valid.load(std::memory_order_relaxed)
            && std::strncmp(slot.pluginId, utf8Id.constData(), sizeof(slot.pluginId)) == 0) {
            slot.valid.store(false, std::memory_order_release);
            slot.rangeCount = scan.count;
            std::memcpy(slot.ranges, found, scan.count * sizeof(PluginCodeRange));
            slot.valid.store(true, std::memory_order_release);
            return;
        }
    }
    for (auto& slot : g_crashSlots) {
        if (!slot.valid.load(std::memory_order_relaxed)) {
            copyCStr(slot.pluginId, sizeof(slot.pluginId), utf8Id);
            slot.rangeCount = scan.count;
            std::memcpy(slot.ranges, found, scan.count * sizeof(PluginCodeRange));
            slot.valid.store(true, std::memory_order_release);
            return;
        }
    }
}

void unregisterCrashPluginRanges(const QString& pluginId) {
    const QByteArray utf8Id = pluginId.toUtf8();
    for (auto& slot : g_crashSlots) {
        if (slot.valid.load(std::memory_order_relaxed)
            && std::strncmp(slot.pluginId, utf8Id.constData(), sizeof(slot.pluginId)) == 0) {
            slot.valid.store(false, std::memory_order_release);
            slot.rangeCount = 0;
            slot.pluginId[0] = '\0';
        }
    }
}

const char* lookupCrashPluginForPc(std::uintptr_t pc) noexcept {
    if (pc == 0) return nullptr;
    for (const auto& slot : g_crashSlots) {
        if (!slot.valid.load(std::memory_order_acquire)) continue;
        for (std::size_t i = 0; i < slot.rangeCount; ++i) {
            if (pc >= slot.ranges[i].start && pc < slot.ranges[i].end) {
                return slot.pluginId;
            }
        }
    }
    return nullptr;
}

std::uintptr_t extractFaultPc(void* uctx) noexcept {
    if (!uctx) return 0;
    const auto* uc = static_cast<const ucontext_t*>(uctx);
#if defined(__x86_64__)
    return static_cast<std::uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]);
#elif defined(__aarch64__)
    return static_cast<std::uintptr_t>(uc->uc_mcontext.pc);
#else
    (void)uc;
    return 0;
#endif
}

void pluginCrashSignalHandler(int sig, siginfo_t*, void* uctx) noexcept {
    if (g_crashSentinelReady.load(std::memory_order_acquire)) {
        const char* offender = nullptr;
        if (g_activePluginIdBuf[0] != '\0') {
            offender = g_activePluginIdBuf;
        } else {
            offender = lookupCrashPluginForPc(extractFaultPc(uctx));
        }
        if (offender && offender[0] != '\0') {
            const int fd = ::open(g_crashSentinelBuf, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
            if (fd >= 0) {
                std::size_t len = 0;
                while (len < 127 && offender[len] != '\0') ++len;
                const ssize_t r1 = ::write(fd, offender, len);
                const char nl = '\n';
                const ssize_t r2 = ::write(fd, &nl, 1);
                (void)r1;
                (void)r2;
                ::close(fd);
            }
        }
    }
    std::raise(sig);
}

void installPluginCrashHandlerOnce() {
    static std::once_flag s_once;
    std::call_once(s_once, []() {
        struct sigaction sa{};
        sa.sa_sigaction = pluginCrashSignalHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
        for (const int sig : {SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL}) {
            ::sigaction(sig, &sa, nullptr);
        }
    });
}

bool writeCrashSentinelAtomic(const QString& path, const QString& pluginId) {
    if (path.isEmpty() || pluginId.isEmpty()) return false;
    const QString dir = QFileInfo(path).absolutePath();
    if (!dir.isEmpty() && !QDir().mkpath(dir)) return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray payload = pluginId.toUtf8() + '\n';
    if (file.write(payload) != payload.size()) {
        file.cancelWriting();
        return false;
    }
    file.flush();
    if (const int fd = file.handle(); fd >= 0) {
        (void)::fsync(fd);
    }
    return file.commit();
}

static_assert(kPluginElfAbiVersion == kPluginAbiVersion);
static_assert(kPluginElfAbiNoteType == kPluginAbiNoteType);
static_assert(kPluginElfAbiNoteNameSize == kPluginAbiNoteNameSize);
static_assert(kPluginElfApiSignature == kPluginApiSignature);
static_assert(sizeof(ElfAbiInfo) == sizeof(PluginAbiInfo));

QString libraryPath(const PluginDescriptor& desc) {
    const QString root = QFileInfo(desc.dir).canonicalFilePath();
    const QFileInfo file(QDir(desc.dir), desc.manifest.libraryPath);
    const QString path = file.canonicalFilePath();
    return !root.isEmpty() && file.isFile() && path.startsWith(root + u'/') ? path : QString{};
}

QVariantList scanRows(const PluginRegistry& registry) {
    QVariantList rows;
    for (const auto& d : registry.allDescriptors()) {
        if (d.dir.startsWith(u"factory://"))
            rows.append(QVariantMap{{u"dir"_s, d.dir}, {u"manifest"_s, d.manifest.rawJson}});
    }
    if (!registry.userPluginRoot().isEmpty()) rows += PluginScanner::scanRoot(registry.userPluginRoot(), false);
    return rows;
}

QStringList enabledIds(const PluginRegistry& registry, PluginKind kind) {
    QStringList ids;
    for (const auto* desc : registry.enabledForKind(kind)) ids.append(desc->id);
    return ids;
}

QStringList loadedIds(const auto& map) {
    QStringList ids;
    for (const auto& [id, _] : map) ids.append(id);
    return ids;
}

QStringList uniqueStringList(const QStringList& list) {
    QStringList ids;
    ids.reserve(list.size());
    for (const QString& raw : list) {
        const QString id = raw.trimmed();
        if (!id.isEmpty()) ids.append(id);
    }
    ids.removeDuplicates();
    return ids;
}

bool available(const PluginDescriptor* d, PluginKind kind) {
    return d && d->enabled && !d->unhealthy && d->error.isEmpty() && d->manifest.hasKind(kind);
}

bool fail(QString* out, const QString& error) {
    if (out) *out = error;
    return false;
}

// QStringLiteral can point directly into a plugin's read-only mapping.
QString owned(QString s) {
    s.detach();
    return s;
}

QVariant ownedValue(const QVariant& value) {
    switch (value.typeId()) {
    case QMetaType::QString: return owned(value.toString());
    case QMetaType::QByteArray: {
        auto bytes = value.toByteArray();
        bytes.detach();
        return bytes;
    }
    case QMetaType::QStringList: {
        auto list = value.toStringList();
        for (auto& s : list) s.detach();
        return list;
    }
    case QMetaType::QVariantList: {
        auto list = value.toList();
        for (auto& v : list) v = ownedValue(v);
        return list;
    }
    case QMetaType::QVariantMap: {
        QVariantMap result;
        for (const auto& [key, v] : value.toMap().asKeyValueRange())
            result.insert(owned(key), ownedValue(v));
        return result;
    }
    default: return value;
    }
}

} // namespace

template <typename R, typename Fn>
R PluginHost::callPlugin(const QString& pluginId, QLatin1StringView op, Fn&& fn, R fallback) const {
    auto* host = const_cast<PluginHost*>(this);
    auto* lp = host->findLoaded(pluginId);
    if (!lp || lp->unavailable || !lp->instance) return fallback;

    ++lp->activeCallDepth;
    const ActivePluginScope activePluginScope(lp->id, !lp->isBuiltin);
    const auto guard = qScopeGuard([host, lp] {
        if (--lp->activeCallDepth || !lp->pendingUnload) return;
        QMetaObject::invokeMethod(host, [host, id = lp->id, alive = std::weak_ptr(lp->alive)] {
            const auto generation = alive.lock();
            if (!generation || !*generation) return;
            host->unloadPluginNow(id);
            if (host->m_started) {
                host->reconcileLoadedPlugins();
                host->refreshActiveTheme();
                host->emitDomainRefreshSignals();
            }
        }, Qt::QueuedConnection);
    });

    QString detail;
    try {
        if constexpr (std::is_void_v<std::invoke_result_t<Fn, IPlugin&>>) {
            std::invoke(std::forward<Fn>(fn), *lp->instance);
            return true;
        } else {
            return std::invoke(std::forward<Fn>(fn), *lp->instance);
        }
    } catch (const std::exception& e) {
        detail = QString::fromUtf8(e.what());
    } catch (...) {
        detail = u"unknown C++ exception"_s;
    }
    host->reportPluginFailure(lp->id, op, detail);
    return fallback;
}

class PluginHost::ContextImpl final : public IPluginContext {
public:
    ContextImpl(PluginHost* host, const PluginDescriptor& desc)
        : m_host(host), m_pluginId(desc.id), m_pluginDir(desc.dir),
          m_manifest(desc.manifest), m_trusted(desc.trusted) {}

    QString pluginId() const override { return m_pluginId; }
    QString pluginDir() const override { return m_pluginDir; }
    const PluginManifest& manifest() const override { return m_manifest; }
    bool isFirstParty() const override { return m_trusted; }
    bool can(QStringView cap) const override { return m_manifest.hasCapability(cap); }
    QString localeCode() const override { return detectSystemLocaleCode(); }

    void notifyChanged(std::uint32_t mask) override { m_host->handlePluginChange(m_pluginId, mask); }

    QVariant getSetting(const QString& key) const override {
        auto* store = m_host->m_registry.settingsStore(m_pluginId);
        return store ? store->value(key) : QVariant{};
    }
    bool setSetting(const QString& key, const QVariant& value) override {
        auto* store = m_host->m_registry.settingsStore(m_pluginId);
        return store && store->setValue(owned(key), ownedValue(value));
    }
    void resetSettings() override {
        if (auto* store = m_host->m_registry.settingsStore(m_pluginId)) store->reset();
    }
    QVariant getState(const QString& key, const QVariant& fallback) const override {
        auto* store = m_host->m_registry.stateStore(m_pluginId);
        return store ? store->value(key, fallback) : fallback;
    }
    void setState(const QString& key, const QVariant& value) override {
        if (auto* store = m_host->m_registry.stateStore(m_pluginId)) store->setValue(owned(key), ownedValue(value));
    }
    void clearState() override {
        if (auto* store = m_host->m_registry.stateStore(m_pluginId)) store->clear();
    }
    QVariant getShared(const QString& key, const QVariant& fallback) const override {
        return m_host->m_registry.getShared(m_pluginId, key, fallback);
    }
    void setShared(const QString& key, const QVariant& value) override {
        m_host->m_registry.setShared(m_pluginId, owned(key), ownedValue(value));
    }
    void clearShared() override { m_host->m_registry.clearShared(m_pluginId); }
    QString tr(const QString& key, const QVariantMap& vars) const override {
        auto* translations = m_host->m_registry.translations(m_pluginId);
        return translations ? translations->translate(key, vars) : key;
    }

    void log(const QString& message) const override { qInfo().noquote() << "[plugin]" << m_pluginId << message; }
    void notify(const QString& title, const QString& body) override {
        if (can(u"notifications") && m_host->m_ctx.notif)
            m_host->m_ctx.notif->pushNotification(u"Lerp"_s, 0, {}, owned(title), owned(body));
    }
    void showOsd(const QString& icon, const QString& label, double value) override {
        emit m_host->pluginOsdRequested(owned(icon), owned(label), value);
    }
    void reportError(const QString& detail) override {
        // A plugin-owned item may report errors outside a host dispatcher.
        m_host->callPlugin<bool>(m_pluginId, "reportError"_L1, [&](IPlugin&) {
            m_host->reportPluginFailure(m_pluginId, {}, owned(detail));
        });
    }

    void openPanel(const QString& payload, const SurfaceAnchor& anchor) override {
        m_host->openPanel(m_pluginId, payload, anchor);
    }

    void togglePanel(const QString& payload, const SurfaceAnchor& anchor) override {
        m_host->togglePanel(m_pluginId, payload, anchor);
    }

    void closePanel() override { m_host->closePanel(m_pluginId); }

    void openOverlay(const QString& payload) override {
        m_host->openOverlay(m_pluginId, payload);
    }

    void closeOverlay() override { m_host->closeOverlay(m_pluginId); }

    void openMenu(const QString& payload, const SurfaceAnchor& anchor) override {
        m_host->openMenu(m_pluginId, payload, anchor);
    }

    void closeMenu() override { m_host->closeMenu(m_pluginId); }

    TaskId scheduleInterval(int ms, std::function<void()> callback) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io) return 0u;
        return lp->io->scheduleInterval(ms, std::move(callback));
    }

    TaskId scheduleOnce(int delayMs, std::function<void()> callback) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io) return 0u;
        return lp->io->scheduleOnce(delayMs, std::move(callback));
    }

    void cancelTask(TaskId id) override {
        if (auto* lp = m_host->findLoaded(m_pluginId); lp && lp->io) {
            lp->io->cancelTask(id);
        }
    }

    TaskId runCommand(CommandRequest req, std::function<void(const CommandResult&)> callback) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io || !can(u"exec")) return 0u;
        return lp->io->runCommand(std::move(req), std::move(callback));
    }

    TaskId watchCommandLines(
        CommandRequest req,
        std::function<void(const QString& line)> onLine,
        std::function<void(CommandStatus status, int exitCode, const QString& error)> onExit) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io || !can(u"exec")) return 0u;
        return lp->io->watchCommandLines(std::move(req), std::move(onLine), std::move(onExit));
    }

    TaskId httpRequest(HttpRequest req, std::function<void(const HttpResult&)> callback) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io || !can(u"network")) return 0u;
        return lp->io->httpRequest(std::move(req), std::move(callback));
    }

    TaskId readFileAsync(const QString& path, std::size_t maxBytes,
                         std::function<void(const FileReadResult&)> callback) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io || !can(u"files")) return 0u;
        return lp->io->readFileAsync(path, maxBytes, std::move(callback));
    }

    TaskId readJsonAsync(const QString& path, std::size_t maxBytes,
                         std::function<void(const JsonReadResult&)> callback) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io || !can(u"files")) return 0u;
        return lp->io->readJsonAsync(path, maxBytes, std::move(callback));
    }

    bool readFileSync(const QString& path, QByteArray* out, std::size_t maxBytes) const override {
        if (!can(u"files")) return false;
        return PluginIoSession::readFileSync(path, out, maxBytes);
    }

    bool writeFileAtomic(const QString& path, QByteArrayView bytes, int mode) override {
        if (!can(u"files")) return false;
        return PluginIoSession::writeFileAtomic(path, bytes, mode);
    }

    TaskId watchFile(const QString& path, std::function<void()> onChanged, int debounceMs) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io || !can(u"files")) return 0u;
        return lp->io->watchFile(path, std::move(onChanged), debounceMs);
    }

    TaskId getSecret(const QString& key, std::function<void(const SecretResult&)> callback) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io || !can(u"secrets")) return 0u;
        return lp->io->getSecret(key, std::move(callback));
    }

    TaskId setSecret(const QString& key, const QString& value,
                     std::function<void(bool ok, const QString& error)> callback) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io || !can(u"secrets")) return 0u;
        return lp->io->setSecret(key, value, std::move(callback));
    }

    TaskId deleteSecret(const QString& key,
                        std::function<void(bool ok, const QString& error)> callback) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io || !can(u"secrets")) return 0u;
        return lp->io->deleteSecret(key, std::move(callback));
    }

    QString clipboardText() const override {
        if (!can(u"clipboard-read")) return {};
        if (QClipboard* cb = QGuiApplication::clipboard()) {
            return cb->text();
        }
        return {};
    }

    bool setClipboardText(const QString& text) override {
        if (!can(u"clipboard")) return false;
        if (QClipboard* cb = QGuiApplication::clipboard()) {
            cb->setText(text);
            return true;
        }
        return false;
    }

    TaskId watchClipboard(std::function<void(const QString& text)> onChanged) override {
        auto* lp = m_host->findLoaded(m_pluginId);
        if (!lp || lp->unavailable || !lp->io || !can(u"clipboard-read")) return 0u;
        return lp->io->watchClipboard(std::move(onChanged));
    }

    [[nodiscard]] ThemeSnapshot theme() const override {
        ThemeSnapshot snap;
        snap.dark = policy::isDark(m_host->m_ctx);
        snap.accent = policy::accentColor(m_host->m_ctx);
        snap.reduceMotion = policy::isReduceMotion(m_host->m_ctx);
        snap.reduceTransparency = policy::isReduceTransparency(m_host->m_ctx);
        if (m_host->m_ctx.settings) {
            const auto& bar = m_host->m_ctx.settings->bar();
            snap.fontFamily = bar.fontFamily.get();
            snap.highContrast = bar.highContrast.get();
        } else {
            snap.fontFamily = lerp::kit::Theme::instance().fontFamily();
            snap.highContrast = lerp::kit::Theme::instance().highContrast();
        }
        return snap;
    }

    [[nodiscard]] SystemAudioSnapshot audio() const override {
        SystemAudioSnapshot snap;
        if (!can(u"audio") || !m_host->m_ctx.audio) return snap;
        const lerp::core::AudioStateInfo info = m_host->m_ctx.audio->soundState();
        snap.available = info.available;
        snap.volume = info.volume;
        snap.muted = info.muted;
        return snap;
    }

    [[nodiscard]] SystemNetworkSnapshot network() const override {
        SystemNetworkSnapshot snap;
        if (!can(u"network") || !m_host->m_ctx.network) return snap;
        const lerp::core::WifiStateInfo st = m_host->m_ctx.network->wifiStateTyped();
        snap.available = m_host->m_ctx.network->available() || st.available;
        snap.wifiOn = st.enabled;
        const bool wifiActive = snap.wifiOn && st.active;
        snap.ssid = wifiActive ? st.ssid.trimmed() : QString();
        snap.connected = wifiActive || !snap.ssid.isEmpty() || sys::detectSysfsEthernetUp();
        return snap;
    }

    [[nodiscard]] SystemBluetoothSnapshot bluetooth() const override {
        SystemBluetoothSnapshot snap;
        if (!can(u"bluetooth") || !m_host->m_ctx.bluetooth) return snap;
        const bool adapter = sys::detectBluetoothAdapter();
        snap.available = adapter && m_host->m_ctx.bluetooth->available();
        snap.powered = snap.available;
        return snap;
    }

    [[nodiscard]] SystemCaptureSnapshot capture() const override {
        SystemCaptureSnapshot snap;
        if (!can(u"capture")) return snap;
        snap.available = (m_host->m_ctx.privacy != nullptr || m_host->m_ctx.recorder != nullptr);
        snap.recording = (m_host->m_ctx.privacy && m_host->m_ctx.privacy->recording())
            || (m_host->m_ctx.recorder && m_host->m_ctx.recorder->running());
        snap.recordingSeconds = m_host->m_ctx.privacy ? m_host->m_ctx.privacy->recordingSeconds() : 0;
        return snap;
    }

    bool registerIpcTarget(const QString& target, PluginIpcCallback handler) override {
        auto* ipc = m_host->m_ctx.ipc;
        auto* lp = m_host->findLoaded(m_pluginId);
        const QString key = owned(target.trimmed());
        if (!lp || lp->unavailable || !can(u"ipc") || !handler || !ipc || key.isEmpty()
            || key.contains(u' ') || isReservedIpcTarget(key) || ipc->hasHandler(key)) return false;

        ipc->registerHandler(key, [this, fn = std::move(handler)](const QStringList& args) {
            return m_host->callPlugin<IpcResult>(m_pluginId, "ipc"_L1, [&](IPlugin&) -> IpcResult {
                QString error;
                auto result = fn(args, &error);
                if (!error.isEmpty()) return std::unexpected(owned(error));
                return owned(result);
            }, std::unexpected(u"plugin unavailable or threw an exception"_s));
        });
        lp->registeredIpcTargets.append(key);
        return true;
    }

    void triggerShellAction(const QString& action) override {
        if (m_trusted && m_host->m_ctx.triggerAction) m_host->m_ctx.triggerAction(owned(action));
    }
    void openCalendar() override { triggerShellAction(u"popover:calendar"_s); }
    void openNotifications() override { triggerShellAction(u"notifications"_s); }

    QJsonObject queryShellStatus(const QString& subsystem) const override {
        if (!m_trusted) return {};
        const auto& ctx = m_host->m_ctx;
        if (subsystem == u"notifications") {
            const auto* n = ctx.notif;
            const int count = n ? int(n->history().size()) : 0;
            return {{u"available"_s, n != nullptr}, {u"running"_s, n && n->isRunning()},
                    {u"dnd"_s, n && n->dnd()}, {u"count"_s, count}, {u"unread"_s, count},
                    {u"activeCount"_s, n ? int(n->activeToasts().size()) : 0}};
        }
        if (subsystem == u"media") {
            const auto* m = ctx.mpris;
            const auto p = m && m->hasPlayer() ? m->activePlayer() : PlayerState{};
            return {{u"running"_s, m && m->isRunning()}, {u"available"_s, m != nullptr},
                    {u"hasPlayer"_s, m && m->hasPlayer()}, {u"playing"_s, m && m->isPlaying()},
                    {u"playerCount"_s, m ? int(m->players().size()) : 0}, {u"title"_s, p.title},
                    {u"artist"_s, p.artist}, {u"album"_s, p.album}, {u"artUrl"_s, p.artUrl},
                    {u"service"_s, p.service}, {u"playbackStatus"_s, p.playbackStatus}};
        }
        if (subsystem == u"clock") {
            const auto* bar = ctx.settings ? &ctx.settings->bar() : nullptr;
            return {{u"use24h"_s, !bar || bar->use24h.get()}, {u"showDate"_s, !bar || bar->showDate.get()},
                    {u"showSeconds"_s, bar && bar->showSeconds.get()}};
        }
        return {};
    }

private:
    PluginHost* m_host;
    QString m_pluginId;
    QString m_pluginDir;
    PluginManifest m_manifest;
    bool m_trusted;
};

class PluginHost::CrashSentinelGuard final {
public:
    CrashSentinelGuard(PluginHost* host, const QString& pluginId)
        : m_host(host) {
        if (!m_host || pluginId.isEmpty()) return;
        m_path = m_host->crashSentinelPath();
        if (m_path.isEmpty()) {
            m_host = nullptr;
            return;
        }
        m_host->m_activeSentinelStack.append(pluginId);
        if (!writeCrashSentinelAtomic(m_path, pluginId)) {
            qWarning() << "[plugins] failed to write crash sentinel for" << pluginId << "at" << m_path;
        }
    }

    CrashSentinelGuard(const CrashSentinelGuard&) = delete;
    CrashSentinelGuard& operator=(const CrashSentinelGuard&) = delete;

    ~CrashSentinelGuard() {
        if (!m_host) return;
        if (!m_host->m_activeSentinelStack.isEmpty()) {
            m_host->m_activeSentinelStack.removeLast();
        }
        if (m_host->m_activeSentinelStack.isEmpty()) {
            QFile::remove(m_path);
        } else {
            // Restore the outer plugin's sentinel when a nested load finishes cleanly.
            writeCrashSentinelAtomic(m_path, m_host->m_activeSentinelStack.constLast());
        }
    }

private:
    PluginHost* m_host = nullptr;
    QString m_path;
};

PluginHost::PluginHost(const ShellContext& ctx, QObject* parent)
    : QObject(parent)
    , m_ctx(ctx)
    , m_registry(this)
    , m_scanner(std::make_unique<PluginScanner>(this))
    , m_sharedNam(std::make_unique<QNetworkAccessManager>(this)) {
    connect(&m_registry, &PluginRegistry::pluginSettingChanged, this, [this](const QString& id, const QString& key) {
        callPlugin<bool>(id, "onSettingsChanged"_L1, [&](IPlugin& p) { p.onSettingsChanged(key); });
    });
    connect(m_scanner.get(), &PluginScanner::changed, this, &PluginHost::reloadAll);
}

PluginHost::~PluginHost() {
    stop();
    const auto stray = m_processReaper.findChildren<QProcess*>();
    for (QProcess* proc : stray) {
        proc->disconnect();
        if (proc->state() != QProcess::NotRunning) {
            const qint64 pid = proc->processId();
            if (pid > 0) ::kill(-static_cast<pid_t>(pid), SIGKILL);
            proc->kill();
            proc->waitForFinished(500);
        }
    }
}

void PluginHost::connectSettingsSignals() {
    if (auto* prev = static_cast<SettingsCore::TypedSettings*>(m_observedSettings.data())) {
        auto& plugins = prev->plugins();
        plugins.enabled.unobserve(m_pluginObsIds[0]);
        plugins.disabled.unobserve(m_pluginObsIds[1]);
        plugins.placements.unobserve(m_pluginObsIds[2]);
        plugins.theme.unobserve(m_pluginObsIds[3]);
        plugins.trustedClones.unobserve(m_pluginObsIds[4]);
    }
    m_observedSettings.clear();
    m_pluginObsIds = {};
    if (!m_started || !m_ctx.settings) return;
    auto& section = m_ctx.settings->plugins();
    m_observedSettings = m_ctx.settings;
    m_pluginObsIds[0] = section.enabled.observe(this, [this]() { schedulePolicySync(); });
    m_pluginObsIds[1] = section.disabled.observe(this, [this]() { schedulePolicySync(); });
    m_pluginObsIds[2] = section.placements.observe(this, [this]() { schedulePolicySync(); });
    m_pluginObsIds[3] = section.theme.observe(this, [this]() { refreshActiveTheme(); });
    m_pluginObsIds[4] = section.trustedClones.observe(this, [this]() { schedulePolicySync(); });
}

void PluginHost::schedulePolicySync() {
    if (m_policySyncQueued) return;
    m_policySyncQueued = true;
    QTimer::singleShot(0, this, [this] {
        if (m_policySyncQueued && m_started) applyPolicySync();
    });
}

void PluginHost::applyPolicySync() {
    syncPolicyFromSettings();
    reconcileLoadedPlugins();
    refreshActiveTheme();
    emitDomainRefreshSignals();
}

void PluginHost::syncPolicyFromSettings() {
    m_policySyncQueued = false;
    if (!m_ctx.settings) return;
    const auto& section = m_ctx.settings->plugins();
    QVector<BarPlacement> placements;
    for (const auto& v : section.placements.get()) {
        const auto row = v.toMap();
        const auto id = row.value(u"id"_s).toString().trimmed();
        const auto bar = normalizeBarSection(row.value(u"section"_s).toString());
        if (!id.isEmpty() && !bar.isEmpty()) placements.append({id, bar, row.value(u"index"_s).toInt()});
    }
    m_registry.setPolicyState(uniqueStringList(section.enabled.get()),
                              uniqueStringList(section.disabled.get()),
                              uniqueStringList(section.trustedClones.get()),
                              placements);
}

void PluginHost::registerBuiltin(const PluginManifest& manifest, BuiltinFactory factory) {
    if (manifest.id.isEmpty() || !factory) return;
    m_builtinFactories[manifest.id] = std::move(factory);
    m_registry.registerBuiltinManifest(manifest);
    if (m_started) {
        reconcileLoadedPlugins();
        refreshActiveTheme();
    }
}

void PluginHost::registerExternalFactory(const PluginManifest& manifest, BuiltinFactory factory) {
    if (!factory || !isValidPluginId(manifest.id) || m_builtinFactories.contains(manifest.id)) return;
    QJsonArray kinds;
    for (const auto kind : manifest.kinds) kinds.append(kindToString(kind));
    auto json = manifest.rawJson;
    json.insert(u"schemaVersion"_s, manifest.schemaVersion);
    json.insert(u"apiVersion"_s, manifest.apiVersion);
    json.insert(u"id"_s, manifest.id);
    json.insert(u"name"_s, manifest.name);
    json.insert(u"version"_s, manifest.version);
    json.insert(u"kinds"_s, kinds);
    json.insert(u"capabilities"_s, QJsonArray::fromStringList(manifest.capabilities));
    json.insert(u"library"_s, u"in-process.so"_s);
    auto rows = scanRows(m_registry);
    rows.prepend(QVariantMap{{u"dir"_s, QString(u"factory://"_s + manifest.id)}, {u"manifest"_s, json}});
    m_builtinFactories.emplace(manifest.id, std::move(factory));
    m_registry.ingestScannedRows(rows);
    if (m_started) reconcileLoadedPlugins();
}

void PluginHost::setCrashSentinelPath(const QString& path) {
    m_crashSentinelPath = path.trimmed();
    updateCrashSentinelBuffer(crashSentinelPath());
}

QString PluginHost::crashSentinelPath() const {
    return m_crashSentinelPath.isEmpty() ? defaultCrashSentinelPath() : m_crashSentinelPath;
}

QString PluginHost::attributeCrashAddressForTest(std::uintptr_t pc) {
    const char* hit = lookupCrashPluginForPc(pc);
    return hit ? QString::fromUtf8(hit) : QString{};
}

ElfAbiCheckResult PluginHost::inspectPluginElfAbi(const QString& path) {
    return plugin::inspectPluginElfAbi(path, kPluginApiSignature);
}

void PluginHost::checkCrashSentinelOnStart() {
    if (m_registry.safeMode()) return;
    const QString path = crashSentinelPath();
    if (path.isEmpty() || !QFileInfo::exists(path)) return;

    QString crashedId;
    {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly)) {
            crashedId = QString::fromUtf8(file.read(256)).trimmed();
        }
    }
    QFile::remove(path);

    if (crashedId.isEmpty()) return;
    if (const auto* d = m_registry.find(crashedId); d && d->builtin && d->manifest.required) {
        qWarning() << "[plugins] ignoring crash sentinel for required builtin:" << crashedId;
        return;
    }

    qWarning() << "[plugins]" << crashedId
               << "crashed lerp-shell on previous run; quarantining and disabling plugin";
    QString policyErr;
    if (!updatePluginEnabledPolicy(crashedId, false, &policyErr)) {
        qWarning() << "[plugins] failed to persist quarantine disable for" << crashedId << ":" << policyErr;
    }
    m_registry.recordError(crashedId, u"Quarantined after crashing lerp-shell on previous run"_s, true);
    if (m_ctx.notif) {
        m_ctx.notif->pushNotification(
            u"Lerp"_s, 0, {}, u"Plugin disabled"_s,
            crashedId + u" crashed lerp-shell and was disabled to prevent a crash loop."_s);
    }
}

void PluginHost::start() {
    if (m_started) return;
    m_started = true;
    cleanupStaleShadowLibraries();
    updateCrashSentinelBuffer(crashSentinelPath());
    installPluginCrashHandlerOnce();
    connectSettingsSignals();
    m_registry.setSafeMode(qEnvironmentVariable("LERP_PLUGINS_SAFE_MODE") == u"1");
    m_registry.setPaths(pluginRoot("XDG_CONFIG_HOME", u"/.config"_s), pluginRoot("XDG_STATE_HOME", u"/.local/state"_s));
    m_scanner->watch(m_registry.userPluginRoot(), {});

    m_registry.beginUpdate();
    syncPolicyFromSettings();
    m_registry.clearLoadErrors();
    m_registry.ingestScannedRows(scanRows(m_registry));
    m_registry.endUpdate();

    checkCrashSentinelOnStart();

    reconcileLoadedPlugins();
    refreshActiveTheme();
    emitDomainRefreshSignals();
}

void PluginHost::stop() {
    if (!m_started && m_loaded.empty()) return;
    m_started = false;
    m_policySyncQueued = false;
    m_changesFlushQueued = false;
    m_pendingChanges.clear();
    m_scanner->unwatch();
    connectSettingsSignals();
    for (const auto& id : loadedIds(m_loaded)) requestUnloadPlugin(id);
    m_registry.flushAllStores();
    if (!m_activeThemeId.isEmpty() || m_activeThemePatch.valid) {
        m_activeThemeId.clear();
        m_activeThemePatch = {};
        emit activeThemeChanged();
    }
}

void PluginHost::reloadAll() {
    m_registry.beginUpdate();
    syncPolicyFromSettings();
    m_registry.clearLoadErrors();
    m_registry.ingestScannedRows(scanRows(m_registry));
    m_registry.endUpdate();
    for (const auto& id : loadedIds(m_loaded)) {
        auto* lp = findLoaded(id);
        const auto* d = m_registry.find(id);
        if (!lp || !lp->isNativeSo || !d) continue;
        const QString path = libraryPath(*d);
        const QFileInfo fi(path);
        if (path.isEmpty() || path != lp->sourceLibraryPath
            || fi.lastModified().toMSecsSinceEpoch() != lp->libraryMtimeMs
            || fi.size() != lp->librarySize)
            requestUnloadPlugin(id);
    }
    reconcileLoadedPlugins();
    refreshActiveTheme();
    emitDomainRefreshSignals();
}

bool PluginHost::reloadPlugin(const QString& pluginId) {
    const auto id = pluginId.trimmed();
    const auto* d = m_registry.find(id);
    if (!d) return false;
    const bool builtin = d->builtin;
    m_registry.clearErrorsAndBumpRevision(id);
    requestUnloadPlugin(id);
    if (!builtin) m_registry.ingestScannedRows(scanRows(m_registry));
    applyPolicySync();
    return true;
}

bool PluginHost::updatePluginEnabledPolicy(const QString& id, bool enabled, QString* errorOut) {
    if (id.isEmpty()) return fail(errorOut, u"plugin id is required"_s);
    const auto* d = m_registry.find(id);
    if (d && d->builtin && d->manifest.required && !enabled)
        return fail(errorOut, u"required builtin plugin cannot be disabled"_s);

    auto defaultOn = [](const PluginDescriptor& item) {
        return item.builtin && (!item.manifest.hasDefaultEnabled || item.manifest.defaultEnabled);
    };
    const auto* section = m_ctx.settings ? &m_ctx.settings->plugins() : nullptr;
    auto on = section ? uniqueStringList(section->enabled.get()) : m_registry.enabledIds();
    auto off = section ? uniqueStringList(section->disabled.get()) : m_registry.disabledIds();
    on.removeAll(id);
    off.removeAll(id);
    if (enabled != (d && defaultOn(*d))) (enabled ? on : off).append(id);
    if (m_ctx.settings) {
        const QVariantMap patch{{u"enabled"_s, on}, {u"disabled"_s, off}};
        if (!m_ctx.settings->patch(u"plugins"_s, patch, errorOut)) return false;
        syncPolicyFromSettings();
    } else {
        m_registry.setEnabledLists(on, off);
    }
    return true;
}

bool PluginHost::setPluginEnabled(const QString& pluginId, bool enabled, QString* errorOut) {
    const QString id = pluginId.trimmed();
    if (!updatePluginEnabledPolicy(id, enabled, errorOut)) return false;
    applyPolicySync();
    return true;
}

bool PluginHost::setBarPlacement(const QString& pluginId, const QString& section, int index, QString* errorOut) {
    const auto id = pluginId.trimmed();
    const auto bar = normalizeBarSection(section);
    if (id.isEmpty() || bar.isEmpty()) return fail(errorOut, u"invalid plugin id or bar section"_s);
    if (m_ctx.settings) {
        auto rows = m_ctx.settings->plugins().placements.get();
        rows.removeIf([&](const QVariant& v) { return v.toMap().value(u"id"_s).toString() == id; });
        rows.append(QVariantMap{{u"id"_s, id}, {u"section"_s, bar}, {u"index"_s, index}});
        if (!m_ctx.settings->patch(u"plugins"_s, {{u"placements"_s, rows}}, errorOut)) return false;
        applyPolicySync();
        return true;
    }
    auto rows = m_registry.placements();
    rows.removeIf([&](const BarPlacement& p) { return p.id == id; });
    rows.append({id, bar, index});
    m_registry.setPlacements(rows);
    emit barWidgetsChanged();
    emit pluginsReloaded();
    return true;
}

bool PluginHost::setActiveTheme(const QString& pluginId, QString* errorOut) {
    const auto id = pluginId.trimmed();
    if (!id.isEmpty() && !available(m_registry.find(id), PluginKind::Theme))
        return fail(errorOut, u"not an enabled theme plugin: "_s + id);
    if (m_ctx.settings) {
        if (!m_ctx.settings->patch(u"plugins"_s, {{u"theme"_s, id}}, errorOut)) return false;
    } else if (id != m_activeThemeId) {
        m_activeThemeId = id;
        const auto previous = m_activeThemePatch;
        refreshActiveTheme();
        if (previous == m_activeThemePatch) emit activeThemeChanged();
        return true;
    }
    refreshActiveTheme();
    return true;
}

void PluginHost::clearActiveTheme() { setActiveTheme({}); }

bool PluginHost::setPluginSetting(const QString& pluginId, const QString& key, const QVariant& value, QString* errorOut) {
    const auto id = pluginId.trimmed();
    const auto* d = m_registry.find(id);
    if (!d) return fail(errorOut, u"unknown plugin: "_s + id);
    if (!d->error.isEmpty()) return fail(errorOut, d->error);
    auto* store = m_registry.settingsStore(id);
    if (!store) return fail(errorOut, u"settings store unavailable"_s);
    return store->setValue(key, value, errorOut);
}

QVector<const PluginDescriptor*> PluginHost::barWidgetsFor(QStringView section, bool includeErrored) const {
    return m_registry.barWidgetsFor(section, includeErrored);
}

QVector<const PluginDescriptor*> PluginHost::dockItems() const {
    return m_registry.enabledForKind(PluginKind::DockItem);
}

QVector<const PluginDescriptor*> PluginHost::desktopWidgets() const {
    return m_registry.enabledForKind(PluginKind::DesktopWidget);
}

QVector<ControlTileState> PluginHost::controlTiles() const {
    QVector<ControlTileState> result;
    for (const auto& id : enabledIds(m_registry, PluginKind::ControlTile))
        if (auto tile = controlTileFor(id)) result.append(std::move(*tile));
    return result;
}

std::optional<ControlTileState> PluginHost::controlTileFor(const QString& id) const {
    const auto* d = m_registry.find(id);
    if (!available(d, PluginKind::ControlTile)) return {};
    const auto meta = d->manifest.controlTile;
    const auto name = d->manifest.name.isEmpty() ? d->id : d->manifest.name;
    const auto pid = d->id;
    return callPlugin<std::optional<ControlTileState>>(pid, "controlTileState"_L1, [&](IPlugin& p) {
        auto t = p.controlTileState();
        t.pluginId = pid;
        if (t.title.isEmpty()) t.title = meta.title.isEmpty() ? name : meta.title;
        if (t.size.isEmpty()) t.size = meta.size.isEmpty() ? u"2x1"_s : meta.size;
        if (t.kind.isEmpty()) t.kind = u"toggle"_s;
        if (t.category.isEmpty()) t.category = meta.category.isEmpty() ? u"plugins"_s : meta.category;
        if (!std::isfinite(t.value)) t.value = 0;
        t.title.detach();
        t.subtitle.detach();
        t.icon.detach();
        t.size.detach();
        t.kind.detach();
        t.category.detach();
        return t;
    });
}

QVector<PluginCommandItem> PluginHost::commands() const {
    QVector<PluginCommandItem> result;
    for (const auto& id : enabledIds(m_registry, PluginKind::Command)) {
        auto rows = callPlugin<QVector<PluginCommandItem>>(id, "commands"_L1, &IPlugin::commands);
        for (auto& row : rows) {
            if (row.id.isEmpty()) continue;
            row.pluginId = id;
            row.id.detach();
            row.title = row.title.isEmpty() ? row.id : owned(row.title);
            row.subtitle.detach();
            row.icon.detach();
            result.append(std::move(row));
        }
    }
    return result;
}

QVector<PluginSearchResult> PluginHost::search(const QString& query) const {
    struct Match { double rank; PluginSearchResult item; };
    QVector<Match> matches;
    for (const auto& id : enabledIds(m_registry, PluginKind::SearchProvider)) {
        const auto* d = m_registry.find(id);
        if (!available(d, PluginKind::SearchProvider)) continue;
        const auto meta = d->manifest.searchProvider;
        if (!query.startsWith(meta.prefix)) continue;
        const auto text = query.mid(meta.prefix.size()).trimmed();
        if (text.size() < meta.minChars) continue;
        auto rows = callPlugin<QVector<PluginSearchResult>>(id, "searchQuery"_L1,
            [&](IPlugin& p) { return p.searchQuery(text); });
        for (auto& row : rows) {
            if (row.id.isEmpty()) continue;
            row.pluginId = id;
            row.id.detach();
            row.title = row.title.isEmpty() ? row.id : owned(row.title);
            row.kind = row.kind.isEmpty() ? u"plugin"_s : owned(row.kind);
            row.subtitle.detach();
            row.icon.detach();
            if (!std::isfinite(row.score)) row.score = 0;
            matches.append({row.score + meta.priority, std::move(row)});
        }
    }
    std::ranges::stable_sort(matches, std::greater{}, &Match::rank);
    QVector<PluginSearchResult> result;
    for (auto& match : matches) result.append(std::move(match.item));
    return result;
}

QVector<PluginMenuItem> PluginHost::menuItemsFor(const QString& id) const {
    auto rows = callPlugin<QVector<PluginMenuItem>>(id, "menuItems"_L1, &IPlugin::menuItems);
    for (auto& row : rows) {
        row.id.detach();
        row.label.detach();
        row.subtitle.detach();
        row.icon.detach();
    }
    return rows;
}

BarWidgetState PluginHost::barWidgetState(const QString& id) const {
    auto state = callPlugin<BarWidgetState>(id, "barWidgetState"_L1, &IPlugin::barWidgetState);
    state.text.detach();
    state.icon.detach();
    state.tooltip.detach();
    return state;
}

DockItemState PluginHost::dockItemState(const QString& id) const {
    auto state = callPlugin<DockItemState>(id, "dockItemState"_L1, &IPlugin::dockItemState);
    state.label.detach();
    state.icon.detach();
    state.badgeText.detach();
    return state;
}

ThemeTokenPatch PluginHost::activeThemePatch() const { return m_activeThemePatch; }

bool PluginHost::isServiceRunning(const QString& id) const {
    return callPlugin<bool>(id, "isServiceRunning"_L1, &IPlugin::isServiceRunning);
}

QJsonObject PluginHost::serviceStatus(const QString& id) const {
    return callPlugin<QJsonObject>(id, "serviceStatus"_L1, &IPlugin::serviceStatus);
}

QQuickItem* PluginHost::createBarWidgetItem(const QString& id, QQuickItem* parent) {
    return callPlugin<QQuickItem*>(id, "createBarWidgetItem"_L1, [&](IPlugin& p) {
        auto* item = p.createBarWidgetItem(parent);
        if (item) {
            if (auto* lp = findLoaded(id)) {
                lp->trackedItems.removeIf([](const QPointer<QQuickItem>& ptr) { return ptr.isNull(); });
                lp->trackedItems.append(item);
            }
        }
        return item;
    });
}

QQuickItem* PluginHost::createDockItem(const QString& id, QQuickItem* parent) {
    return callPlugin<QQuickItem*>(id, "createDockItem"_L1, [&](IPlugin& p) {
        auto* item = p.createDockItem(parent);
        if (item) {
            if (auto* lp = findLoaded(id)) {
                lp->trackedItems.removeIf([](const QPointer<QQuickItem>& ptr) { return ptr.isNull(); });
                lp->trackedItems.append(item);
            }
        }
        return item;
    });
}

QQuickItem* PluginHost::createDesktopWidget(const QString& id, QQuickItem* parent) {
    return callPlugin<QQuickItem*>(id, "createDesktopWidget"_L1, [&](IPlugin& p) {
        auto* item = p.createDesktopWidget(parent);
        if (item) {
            if (auto* lp = findLoaded(id)) {
                lp->trackedItems.removeIf([](const QPointer<QQuickItem>& ptr) { return ptr.isNull(); });
                lp->trackedItems.append(item);
            }
        }
        return item;
    });
}

void PluginHost::clickBarWidget(const QString& id, int button, const SurfaceAnchor& anchor) {
    callPlugin<bool>(id, "onBarWidgetClicked"_L1, [&](IPlugin& p) { p.onBarWidgetClicked(button, anchor); });
}

void PluginHost::clickDockItem(const QString& id) {
    callPlugin<bool>(id, "onDockItemClicked"_L1, &IPlugin::onDockItemClicked);
}

bool PluginHost::toggleControlTile(const QString& id) {
    const bool ok = callPlugin<bool>(id, "toggleControlTile"_L1, &IPlugin::toggleControlTile);
    if (ok) emit controlTilesChanged();
    return ok;
}

bool PluginHost::setControlTileValue(const QString& id, double value) {
    const bool ok = callPlugin<bool>(id, "setControlTileValue"_L1, [&](IPlugin& p) { p.setControlTileValue(value); });
    if (ok) emit controlTilesChanged();
    return ok;
}

bool PluginHost::runCommand(const QString& id, const QString& command) {
    return callPlugin<bool>(id, "runCommand"_L1, [&](IPlugin& p) { return p.runCommand(command); });
}

bool PluginHost::activateSearchResult(const QString& id, const QString& item, const QString& action) {
    return callPlugin<bool>(id, "activateSearchResult"_L1, [&](IPlugin& p) { return p.activateSearchResult(item, action); });
}

bool PluginHost::runMenuItem(const QString& id, const QString& item) {
    return callPlugin<bool>(id, "runMenuItem"_L1, [&](IPlugin& p) { return p.runMenuItem(item); });
}

bool PluginHost::openPanel(const QString& pluginId, const QString& payload, const SurfaceAnchor& anchor) {
    const auto* d = m_registry.find(pluginId);
    const auto* lp = findLoaded(pluginId);
    if (!available(d, PluginKind::Panel) || !lp || lp->unavailable) return false;
    auto& window = m_panels[pluginId];
    if (!window) {
        PluginPanelWindow::Callbacks callbacks;
        callbacks.createContent = [this, pluginId](QQuickItem* parent) {
            return callPlugin<QQuickItem*>(pluginId, "createPanelContent"_L1,
                [&](IPlugin& p) { return p.createPanelContent(parent); });
        };
        callbacks.onOpen = [this, pluginId](const QString& data) {
            callPlugin<bool>(pluginId, "onPanelOpen"_L1, [&](IPlugin& p) { p.onPanelOpen(data); });
        };
        callbacks.onClose = [this, pluginId] { callPlugin<bool>(pluginId, "onPanelClose"_L1, &IPlugin::onPanelClose); };
        window = std::make_unique<PluginPanelWindow>(m_ctx, pluginId, d->manifest, std::move(callbacks));
    } else {
        window->updateManifest(d->manifest);
    }
    QPointer<PluginPanelWindow> target = window.get();
    closeAllPluginSurfaces(target);
    if (auto* t = target.data()) {
        t->openPanel(payload, anchor);
        return true;
    }
    return false;
}

void PluginHost::closePanel(const QString& id) {
    if (auto it = m_panels.find(id); it != m_panels.end()) it->second->closePanel();
}

bool PluginHost::openOverlay(const QString& pluginId, const QString& payload) {
    const auto* d = m_registry.find(pluginId);
    const auto* lp = findLoaded(pluginId);
    if (!available(d, PluginKind::Overlay) || !lp || lp->unavailable) return false;
    auto& window = m_overlays[pluginId];
    if (!window) {
        PluginOverlayWindow::Callbacks callbacks;
        callbacks.createContent = [this, pluginId](QQuickItem* parent) {
            return callPlugin<QQuickItem*>(pluginId, "createOverlayContent"_L1,
                [&](IPlugin& p) { return p.createOverlayContent(parent); });
        };
        callbacks.onOpen = [this, pluginId](const QString& data) {
            callPlugin<bool>(pluginId, "onOverlayOpen"_L1, [&](IPlugin& p) { p.onOverlayOpen(data); });
        };
        callbacks.onClose = [this, pluginId] { callPlugin<bool>(pluginId, "onOverlayClose"_L1, &IPlugin::onOverlayClose); };
        window = std::make_unique<PluginOverlayWindow>(m_ctx, pluginId, d->manifest, std::move(callbacks));
    } else {
        window->updateManifest(d->manifest);
    }
    QPointer<PluginOverlayWindow> target = window.get();
    closeAllPluginSurfaces(target);
    if (auto* t = target.data()) {
        t->openOverlay(payload);
        return true;
    }
    return false;
}

void PluginHost::closeOverlay(const QString& id) {
    if (auto it = m_overlays.find(id); it != m_overlays.end()) it->second->closeOverlay();
}

bool PluginHost::togglePanel(const QString& id, const QString& payload, const SurfaceAnchor& anchor) {
    if (auto it = m_panels.find(id); it != m_panels.end() && it->second->isOpen()) {
        it->second->closePanel();
        return true;
    }
    return openPanel(id, payload, anchor);
}

bool PluginHost::openMenu(const QString& pluginId, const QString& payload, const SurfaceAnchor& anchor) {
    // Snapshot before onMenuOpen() can mutate registry/loaded maps.
    const QString id = owned(pluginId);
    if (!available(m_registry.find(id), PluginKind::Menu)) return false;
    if (!callPlugin<bool>(id, "onMenuOpen"_L1, [&](IPlugin& p) { p.onMenuOpen(payload); })) return false;
    const auto rows = menuItemsFor(id);
    const auto* lp = findLoaded(id);
    if (!lp || lp->unavailable) return false;
    auto& window = m_menus[id];
    if (!window) {
        PluginMenuWindow::Callbacks callbacks;
        callbacks.onClose = [this, id] { callPlugin<bool>(id, "onMenuClose"_L1, &IPlugin::onMenuClose); };
        callbacks.onSelect = [this, id](const QString& item) { runMenuItem(id, item); };
        window = std::make_unique<PluginMenuWindow>(m_ctx, id, std::move(callbacks));
    }
    QPointer<PluginMenuWindow> target = window.get();
    closeAllPluginSurfaces(target);
    if (auto* t = target.data()) {
        t->openMenu(rows, payload, anchor);
        return true;
    }
    return false;
}

void PluginHost::closeMenu(const QString& id) {
    if (auto it = m_menus.find(id); it != m_menus.end()) it->second->closeMenu();
}

void PluginHost::closeAllPluginSurfaces(const QObject* except) {
    auto close = [except](auto& windows, auto method) {
        for (const auto& id : loadedIds(windows)) {
            const auto it = windows.find(id);
            if (it != windows.end() && it->second.get() != except && it->second->isOpen())
                std::invoke(method, it->second.get());
        }
    };
    close(m_panels, &PluginPanelWindow::closePanel);
    close(m_menus, &PluginMenuWindow::closeMenu);
    close(m_overlays, &PluginOverlayWindow::closeOverlay);
}

QString PluginHost::surfaceCall(const QString& id, const QString& method, const QString& arg, QString* errorOut) {
    QString result, error;
    if (!findLoaded(id)) error = u"plugin not loaded: "_s + id;
    else if (!callPlugin<bool>(id, "surfaceCall"_L1, [&](IPlugin& p) {
        result = owned(p.surfaceCall(method, arg, &error));
    })) error = u"plugin exception"_s;
    if (errorOut) *errorOut = owned(error);
    return result;
}

void PluginHost::notifyShellThemeChanged() {
    for (const auto& id : loadedIds(m_loaded)) callPlugin<bool>(id, "onThemeChanged"_L1, &IPlugin::onThemeChanged);
}

void PluginHost::reconcileLoadedPlugins() {
    auto wanted = [](const PluginDescriptor* d) {
        return d && d->enabled && !d->unhealthy && d->error.isEmpty()
            && (d->runtime == PluginRuntime::Builtin || d->runtime == PluginRuntime::NativeSo);
    };
    for (const auto& id : loadedIds(m_loaded)) {
        const auto* d = m_registry.find(id);
        const auto* lp = findLoaded(id);
        const bool policyChanged = lp && d
            && (lp->trusted != d->trusted
                || lp->capabilities != d->manifest.capabilities
                || lp->manifestVersion != d->manifest.version);
        if (lp && (!wanted(d) || lp->revision != d->revision || policyChanged)) {
            requestUnloadPlugin(id);
        }
    }
    const auto snapshot = m_registry.allDescriptors();
    for (const auto& entry : snapshot) {
        if (!m_started) break;
        const auto* d = m_registry.find(entry.id);
        if (wanted(d) && !m_loaded.contains(entry.id)) {
            const auto desc = *d;
            loadPlugin(desc);
        }
    }
}

void PluginHost::loadPlugin(const PluginDescriptor& desc) {
    const auto& id = desc.id;
    auto failed = [&](const QString& reason) {
        qWarning() << "[plugins]" << id << "load failed:" << reason;
        m_registry.recordError(id, reason, true);
        if (!desc.builtin && m_ctx.notif)
            m_ctx.notif->pushNotification(u"Lerp"_s, 0, {}, u"Plugin failed to load"_s, id + u": "_s + reason);
    };

    const bool isFactory = desc.runtime == PluginRuntime::Builtin || desc.dir.startsWith(u"factory://");
    QString nativePath;
    if (!isFactory) {
        nativePath = libraryPath(desc);
        if (nativePath.isEmpty()) return failed(u"library missing or outside plugin directory"_s);
        const auto elfCheck = inspectPluginElfAbi(nativePath);
        if (elfCheck.status != ElfAbiCheckResult::Status::Valid) {
            return failed(elfCheck.error.isEmpty() ? u"missing or incompatible .note.lerp.abi section"_s : elfCheck.error);
        }
    }

    // Write crash-loop sentinel for non-builtin plugins across dlopen(), create(), onLoad(), and startService().
    CrashSentinelGuard sentinelGuard(!desc.builtin ? this : nullptr, id);

    auto lp = std::make_unique<LoadedPlugin>(LoadedPlugin{
        .id = id, .revision = desc.revision,
        .trusted = desc.trusted, .capabilities = desc.manifest.capabilities,
        .manifestVersion = desc.manifest.version,
        .libraryMtimeMs = 0, .librarySize = 0,
        .sourceLibraryPath = {}, .stagedLibraryPath = {}, .isNativeSo = false,
        .isBuiltin = desc.builtin, .library = {}, .io = {},
        .lifetimeScope = std::make_unique<QObject>(this), .trackedItems = {},
        .instance = {nullptr, PluginDeleter{}},
        .ctx = std::make_unique<ContextImpl>(this, desc), .registeredIpcTargets = {},
    });
    lp->io = std::make_unique<PluginIoSession>(
        id,
        m_sharedNam.get(),
        &m_processReaper,
        [this, id, weakAlive = std::weak_ptr(lp->alive)](QLatin1StringView op, std::function<void()> fn) {
            const auto alive = weakAlive.lock();
            if (!alive || !*alive || !fn) return;
            callPlugin<bool>(id, op, [&](IPlugin&) { fn(); });
        },
        this);
    bool committed = false;
    const auto cleanupOnAbort = qScopeGuard([&]() {
        if (committed) return;
        unregisterCrashPluginRanges(id);
        const QString staged = lp ? lp->stagedLibraryPath : QString{};
        lp.reset();
        if (!staged.isEmpty()) QFile::remove(staged);
    });
    QString error;
    try {
        if (isFactory) {
            auto it = m_builtinFactories.find(id);
            if (it == m_builtinFactories.end()) return failed(u"factory not registered"_s);
            lp->instance.reset(it->second().release());
        } else {
            lp->isNativeSo = true;
            const QFileInfo srcInfo(nativePath);
            lp->sourceLibraryPath = nativePath;
            lp->libraryMtimeMs = srcInfo.lastModified().toMSecsSinceEpoch();
            lp->librarySize = srcInfo.size();
            const QString stagedPath = stagePluginLibrary(id, nativePath, desc.revision);
            const QString loadPath = stagedPath.isEmpty() ? nativePath : stagedPath;
            lp->stagedLibraryPath = stagedPath;
            lp->library = std::make_unique<NativeLibrary>(loadPath);
            auto& lib = *lp->library;
            if (!lib.load()) return failed(lib.errorString());
            if (!desc.builtin) {
                registerCrashPluginRanges(id, loadPath);
            }
            auto info = reinterpret_cast<AbiInfoFn>(lib.resolve("lerp_plugin_abi_info"));
            if (!info) return failed(u"missing lerp_plugin_abi_info symbol"_s);
            const auto abi = info();
            if (abi.abiVersion != kPluginAbiVersion || abi.qtMajor != QT_VERSION_MAJOR
                || abi.qtMinor > QT_VERSION_MINOR || abi.apiSignature != kPluginApiSignature) {
                return failed(u"plugin ABI or Qt version mismatch"_s);
            }
            auto create = reinterpret_cast<CreatePluginFn>(lib.resolve("lerp_plugin_create"));
            auto destroy = reinterpret_cast<DestroyPluginFn>(lib.resolve("lerp_plugin_destroy"));
            if (!create || !destroy) return failed(u"missing plugin factory symbols"_s);
            lp->instance.get_deleter().destroyFn = destroy;
            lp->instance.reset(create());
        }
    } catch (const std::exception& e) {
        error = u"plugin construction failed: "_s + QString::fromUtf8(e.what());
    } catch (...) {
        error = u"plugin construction threw an unknown exception"_s;
    }
    if (!error.isEmpty()) return failed(error);
    if (!lp->instance) return failed(u"plugin factory returned null"_s);

    auto* current = lp.get();
    if (!m_loaded.try_emplace(id, std::move(lp)).second) return;
    committed = true;
    const auto loaded = callPlugin<std::optional<bool>>(id, "onLoad"_L1,
        [&](IPlugin& p) { return p.onLoad(current->ctx.get()); });
    if (!loaded.value_or(false)) {
        requestUnloadPlugin(id);
        if (loaded) failed(u"onLoad returned false"_s);
        return;
    }
    if (desc.manifest.hasKind(PluginKind::Service))
        current->serviceStarted = callPlugin<bool>(id, "startService"_L1, &IPlugin::startService);
}

void PluginHost::requestUnloadPlugin(const QString& id) {
    auto* lp = findLoaded(id);
    if (!lp || !*lp->alive || (lp->pendingUnload && m_started)) return;
    if (lp->activeCallDepth) {
        lp->unavailable = true;
        lp->pendingUnload = true;
        return;
    }
    unloadPluginNow(id);
}

void PluginHost::unloadPluginNow(const QString& pluginId) {
    auto* lp = findLoaded(pluginId);
    if (!lp || !*lp->alive || lp->activeCallDepth) return;
    const QString id = lp->id;
    lp->unavailable = true;
    *lp->alive = false;
    emit pluginAboutToUnload(id);
    cleanupManagedWindows(id);
    for (const auto& item : std::as_const(lp->trackedItems)) delete item.data();
    lp->trackedItems.clear();
    if (lp->io) lp->io->purgeAll();
    lp->lifetimeScope.reset();
    if (m_ctx.ipc)
        for (const auto& key : std::as_const(lp->registeredIpcTargets)) m_ctx.ipc->unregisterHandler(key);

    // Teardown runs with normal dispatch disabled, even during reentrant signals.
    auto shutdown = [&](auto method, const char* name) {
        try {
            std::invoke(method, *lp->instance);
        } catch (const std::exception& e) {
            qWarning() << "[plugins]" << id << name << QString::fromUtf8(e.what());
        } catch (...) {
            qWarning() << "[plugins]" << id << name << "threw an unknown exception";
        }
    };
    if (lp->serviceStarted) shutdown(&IPlugin::stopService, "stopService");
    shutdown(&IPlugin::onUnload, "onUnload");
    const QString stagedPath = lp->stagedLibraryPath;
    unregisterCrashPluginRanges(id);
    m_loaded.erase(id);
    if (!stagedPath.isEmpty()) QFile::remove(stagedPath);
}

void PluginHost::cleanupManagedWindows(const QString& id) {
    if (auto panel = m_panels.extract(id)) {
        panel.mapped()->closePanel();
        panel.mapped()->destroyContent();
    }
    if (auto menu = m_menus.extract(id)) menu.mapped()->closeMenu();
    if (auto overlay = m_overlays.extract(id)) {
        overlay.mapped()->closeOverlay();
        overlay.mapped()->destroyContent();
    }
}

void PluginHost::reportPluginFailure(const QString& pluginId, const QString& op, const QString& detail) {
    // Snapshot before recordError/unload invalidates lp->id or m_pluginId.
    const QString id = owned(pluginId);
    const auto* lp = findLoaded(id);
    if (!lp || lp->unavailable) return;
    const auto message = op.isEmpty() ? detail : op + u": "_s + detail;
    qWarning() << "[plugins]" << id << message;
    if (!m_registry.recordError(id, message, op == u"onLoad")) return;
    requestUnloadPlugin(id);
    if (m_ctx.notif)
        m_ctx.notif->pushNotification(u"Lerp"_s, 0, {}, u"Plugin paused"_s, id + u" had repeated errors and was paused."_s);
}

void PluginHost::refreshActiveTheme() {
    const auto configured = m_ctx.settings
        ? m_ctx.settings->plugins().theme.get().trimmed() : m_activeThemeId;
    const auto id = m_registry.activeThemePluginId(configured);
    auto patch = callPlugin<ThemeTokenPatch>(id, "themeTokens"_L1, &IPlugin::themeTokens);
    if (patch.fontFamily) patch.fontFamily->detach();
    for (auto* tokens : {&patch.space, &patch.radius, &patch.motion, &patch.type})
        if (!tokens->isEmpty()) *tokens = ownedValue(*tokens).toMap();
    if (id == m_activeThemeId && patch == m_activeThemePatch) return;
    m_activeThemeId = id;
    m_activeThemePatch = std::move(patch);
    emit activeThemeChanged();
}

void PluginHost::emitDomainRefreshSignals() {
    emit pluginsReloaded();
    emit barWidgetsChanged();
    emit dockItemsChanged();
    emit desktopWidgetsChanged();
    emit controlTilesChanged();
    emit commandsChanged();
    emit searchProvidersChanged();
    emit servicesChanged();
}

void PluginHost::handlePluginChange(const QString& pluginId, std::uint32_t changeMask) {
    const auto* lp = findLoaded(pluginId);
    if (!lp || lp->unavailable || lp->pendingUnload || !changeMask) return;

    m_pendingChanges[pluginId] |= changeMask;
    if (m_changesFlushQueued) return;
    m_changesFlushQueued = true;
    QTimer::singleShot(0, this, &PluginHost::flushPendingChanges);
}

void PluginHost::flushPendingChanges() {
    m_changesFlushQueued = false;
    if (!m_started || m_pendingChanges.empty()) {
        m_pendingChanges.clear();
        return;
    }

    auto pending = std::move(m_pendingChanges);
    m_pendingChanges.clear();

    std::uint32_t combinedMask = 0;
    QStringList barChangedIds;
    QStringList menuChangedIds;
    bool themeChanged = false;

    for (const auto& [pluginId, mask] : pending) {
        const auto* lp = findLoaded(pluginId);
        if (!lp || lp->unavailable || lp->pendingUnload || !mask) continue;
        combinedMask |= mask;
        if (hasChange(mask, PluginChange::BarWidget)) barChangedIds.push_back(pluginId);
        if (hasChange(mask, PluginChange::Menu)) menuChangedIds.push_back(pluginId);
        if (hasChange(mask, PluginChange::Theme) && pluginId == m_activeThemeId) themeChanged = true;
    }

    for (const QString& pluginId : barChangedIds) emit barWidgetStateChanged(pluginId);
    if (hasChange(combinedMask, PluginChange::DockItem)) emit dockItemsChanged();
    if (hasChange(combinedMask, PluginChange::DesktopWidget)) emit desktopWidgetsChanged();
    if (hasChange(combinedMask, PluginChange::ControlTile)) emit controlTilesChanged();
    if (hasChange(combinedMask, PluginChange::Commands)) emit commandsChanged();
    if (hasChange(combinedMask, PluginChange::Search)) emit searchProvidersChanged();
    if (hasChange(combinedMask, PluginChange::Service)) emit servicesChanged();

    for (const QString& pluginId : menuChangedIds) {
        if (const auto it = m_menus.find(pluginId); it != m_menus.end() && it->second && it->second->isOpen()) {
            it->second->refreshItems(menuItemsFor(pluginId));
        }
    }
    if (themeChanged) refreshActiveTheme();
}

PluginHost::LoadedPlugin* PluginHost::findLoaded(const QString& pluginId) {
    const auto it = m_loaded.find(pluginId);
    return it != m_loaded.end() ? it->second.get() : nullptr;
}

const PluginHost::LoadedPlugin* PluginHost::findLoaded(const QString& pluginId) const {
    const auto it = m_loaded.find(pluginId);
    return it != m_loaded.end() ? it->second.get() : nullptr;
}

} // namespace lerp::shell::plugin

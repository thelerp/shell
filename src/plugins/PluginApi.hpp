#pragma once

#include "plugins/PluginElfAbi.hpp"
#include "plugins/PluginTypes.hpp"

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>
#include <QVector>
#include <QtGlobal>

#include <cstdint>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

class QQuickItem;

namespace lerp::shell::plugin {

inline constexpr std::uint32_t kPluginAbiVersion = kPluginElfAbiVersion;
inline constexpr std::uint32_t kPluginAbiNoteType = kPluginElfAbiNoteType;
inline constexpr std::uint32_t kPluginAbiNoteNameSize = kPluginElfAbiNoteNameSize;
inline constexpr std::uint32_t kPluginApiSignature = kPluginElfApiSignature;

// Standard Elf32_Nhdr/Elf64_Nhdr-compatible ABI note embedded in ".note.lerp.abi"
// so PluginHost can verify ABI & vtable compatibility before calling dlopen().
struct alignas(4) PluginAbiElfNote {
    std::uint32_t namesz;
    std::uint32_t descsz;
    std::uint32_t type;
    char name[12]; // "LERP_ABI\0" padded to a 4-byte boundary
    PluginAbiInfo desc;
};
static_assert(std::is_standard_layout_v<PluginAbiElfNote> && std::is_trivially_copyable_v<PluginAbiElfNote>,
              "PluginAbiElfNote must remain a C-compatible ELF note struct");
static_assert(sizeof(PluginAbiElfNote) == 12u + 12u + sizeof(PluginAbiInfo),
              "PluginAbiElfNote must not contain unexpected padding");

// Capability-gated runtime context passed to every loaded IPlugin instance.
// All async tasks return an opaque TaskId cancelled via cancelTask() and are
// automatically cancelled and purged synchronously before dlclose().
class IPluginContext {
public:
    virtual ~IPluginContext() = default;

    // Identity & manifest
    [[nodiscard]] virtual QString pluginId() const = 0;
    [[nodiscard]] virtual QString pluginDir() const = 0;
    [[nodiscard]] virtual const PluginManifest& manifest() const = 0;
    [[nodiscard]] virtual bool isFirstParty() const = 0;
    [[nodiscard]] virtual bool can(QStringView capability) const = 0;
    [[nodiscard]] virtual QString localeCode() const = 0;

    // Reactive notification back to PluginHost (bitmask of PluginChange)
    virtual void notifyChanged(std::uint32_t changeMask) = 0;
    void notifyChanged(PluginChange flag) { notifyChanged(static_cast<std::uint32_t>(flag)); }

    // Per-plugin user settings (~/.config/lerp/plugins/<id>/config.json)
    [[nodiscard]] virtual QVariant getSetting(const QString& key) const = 0;
    virtual bool setSetting(const QString& key, const QVariant& value) = 0;
    virtual void resetSettings() = 0;

    template <typename T>
    [[nodiscard]] T setting(const QString& key, T fallback = {}) const {
        const QVariant v = getSetting(key);
        return (v.isValid() && v.canConvert<T>()) ? v.value<T>() : std::move(fallback);
    }

    // Per-plugin ephemeral runtime state ($XDG_STATE_HOME/lerp/plugins/<id>/state.json)
    [[nodiscard]] virtual QVariant getState(const QString& key, const QVariant& fallback = {}) const = 0;
    virtual void setState(const QString& key, const QVariant& value) = 0;
    virtual void clearState() = 0;

    template <typename T>
    [[nodiscard]] T state(const QString& key, T fallback = {}) const {
        const QVariant v = getState(key);
        return (v.isValid() && v.canConvert<T>()) ? v.value<T>() : std::move(fallback);
    }

    // Cross-surface in-memory shared store for this plugin
    [[nodiscard]] virtual QVariant getShared(const QString& key, const QVariant& fallback = {}) const = 0;
    virtual void setShared(const QString& key, const QVariant& value) = 0;
    virtual void clearShared() = 0;

    // Localization (translations/en.json + translations/<locale>.json)
    [[nodiscard]] virtual QString tr(const QString& key, const QVariantMap& vars = {}) const = 0;

    // Logging, notifications, OSD, and error reporting (feeds circuit breaker)
    virtual void log(const QString& message) const = 0;
    virtual void notify(const QString& title, const QString& body) = 0;
    virtual void showOsd(const QString& icon, const QString& label, double value = -1.0) = 0;
    virtual void reportError(const QString& detail) = 0;

    // Managed plugin surface controls
    virtual void openPanel(const QString& payload = {}, const SurfaceAnchor& anchor = {}) = 0;
    virtual void togglePanel(const QString& payload = {}, const SurfaceAnchor& anchor = {}) = 0;
    virtual void closePanel() = 0;
    virtual void openOverlay(const QString& payload = {}) = 0;
    virtual void closeOverlay() = 0;
    virtual void openMenu(const QString& payload = {}, const SurfaceAnchor& anchor = {}) = 0;
    virtual void closeMenu() = 0;

    // Unified unload-safe async task cancellation (timers, commands, HTTP, watches, secrets)
    virtual TaskId scheduleInterval(int intervalMs, std::function<void()> callback) = 0;
    virtual TaskId scheduleOnce(int delayMs, std::function<void()> callback) = 0;
    virtual void cancelTask(TaskId id) = 0;

    // Capability-gated direct-execve subprocesses ("exec"), process-group killed on cancel/unload
    virtual TaskId runCommand(CommandRequest req, std::function<void(const CommandResult&)> callback) = 0;
    virtual TaskId watchCommandLines(
        CommandRequest req,
        std::function<void(const QString& line)> onLine,
        std::function<void(CommandStatus status, int exitCode, const QString& error)> onExit = {}) = 0;

    // Capability-gated host-shared HTTP & Unix-socket HTTP/1.1 ("network")
    virtual TaskId httpRequest(HttpRequest req, std::function<void(const HttpResult&)> callback) = 0;

    // Capability-gated safe file / JSON / 0-byte procfs & sysfs I/O ("files")
    virtual TaskId readFileAsync(
        const QString& path,
        std::size_t maxBytes,
        std::function<void(const FileReadResult&)> callback) = 0;
    virtual TaskId readJsonAsync(
        const QString& path,
        std::size_t maxBytes,
        std::function<void(const JsonReadResult&)> callback) = 0;
    virtual bool readFileSync(const QString& path, QByteArray* out, std::size_t maxBytes = 1024u * 1024u) const = 0;
    virtual bool writeFileAtomic(const QString& path, QByteArrayView bytes, int mode = 0600) = 0;
    virtual TaskId watchFile(const QString& path, std::function<void()> onChanged, int debounceMs = 50) = 0;

    // Capability-gated FreeDesktop Secret Service ("secrets")
    virtual TaskId getSecret(const QString& key, std::function<void(const SecretResult&)> callback) = 0;
    virtual TaskId setSecret(
        const QString& key,
        const QString& value,
        std::function<void(bool ok, const QString& error)> callback = {}) = 0;
    virtual TaskId deleteSecret(
        const QString& key,
        std::function<void(bool ok, const QString& error)> callback = {}) = 0;

    // Capability-gated clipboard ("clipboard" for write, "clipboard-read" for read/watch)
    [[nodiscard]] virtual QString clipboardText() const = 0;
    virtual bool setClipboardText(const QString& text) = 0;
    virtual TaskId watchClipboard(std::function<void(const QString& text)> onChanged) = 0;

    // Capability-gated system snapshots (returns available=false if capability not declared)
    [[nodiscard]] virtual ThemeSnapshot theme() const = 0;
    [[nodiscard]] virtual SystemAudioSnapshot audio() const = 0;
    [[nodiscard]] virtual SystemNetworkSnapshot network() const = 0;
    [[nodiscard]] virtual SystemBluetoothSnapshot bluetooth() const = 0;
    [[nodiscard]] virtual SystemCaptureSnapshot capture() const = 0;

    // Capability-gated custom IPC registration ("ipc"); auto-unregistered on unload
    using PluginIpcCallback = std::function<QString(const QStringList& args, QString* errorOut)>;
    virtual bool registerIpcTarget(const QString& target, PluginIpcCallback handler) = 0;

    // First-party host conveniences (no-ops for untrusted third-party plugins)
    virtual void triggerShellAction(const QString& action) = 0;
    virtual void openCalendar() = 0;
    virtual void openNotifications() = 0;
    [[nodiscard]] virtual QJsonObject queryShellStatus(const QString& subsystem) const = 0;
};

// Base interface implemented by both built-in and external native (.so) Lerp shell plugins.
// Every method has a safe default so plugins only override the kinds they declare.
class IPlugin {
public:
    virtual ~IPlugin() = default;

    // Lifecycle
    virtual bool onLoad(IPluginContext*) { return true; }
    virtual void onUnload() {}
    virtual void onSettingsChanged(const QString&) {}
    virtual void onThemeChanged() {}

    // Service kind
    virtual void startService() {}
    virtual void stopService() {}
    [[nodiscard]] virtual bool isServiceRunning() const { return false; }
    [[nodiscard]] virtual QJsonObject serviceStatus() const { return {}; }

    // Bar widget kind (either declarative BarWidgetState or custom QQuickItem*)
    [[nodiscard]] virtual BarWidgetState barWidgetState() const { return {}; }
    virtual void onBarWidgetClicked(int, const SurfaceAnchor&) {}
    virtual QQuickItem* createBarWidgetItem(QQuickItem*) { return nullptr; }

    // Dock item kind
    [[nodiscard]] virtual DockItemState dockItemState() const { return {}; }
    virtual void onDockItemClicked() {}
    virtual QQuickItem* createDockItem(QQuickItem*) { return nullptr; }

    // Desktop widget kind
    virtual QQuickItem* createDesktopWidget(QQuickItem*) { return nullptr; }

    // Control Center tile kind
    [[nodiscard]] virtual ControlTileState controlTileState() const { return {}; }
    virtual void toggleControlTile() {}
    virtual void setControlTileValue(double) {}

    // Command kind (Spotlight / Command Palette)
    [[nodiscard]] virtual QVector<PluginCommandItem> commands() const { return {}; }
    virtual bool runCommand(const QString&) { return false; }

    // Search provider kind (Spotlight)
    [[nodiscard]] virtual QVector<PluginSearchResult> searchQuery(const QString&) const { return {}; }
    virtual bool activateSearchResult(const QString&, const QString&) { return false; }

    // Panel kind
    virtual QQuickItem* createPanelContent(QQuickItem*) { return nullptr; }
    virtual void onPanelOpen(const QString&) {}
    virtual void onPanelClose() {}

    // Menu kind
    [[nodiscard]] virtual QVector<PluginMenuItem> menuItems() const { return {}; }
    virtual bool runMenuItem(const QString&) { return false; }
    virtual void onMenuOpen(const QString&) {}
    virtual void onMenuClose() {}

    // Overlay kind
    virtual QQuickItem* createOverlayContent(QQuickItem*) { return nullptr; }
    virtual void onOverlayOpen(const QString&) {}
    virtual void onOverlayClose() {}

    // Arbitrary surface call (used by `plugins call <id> <method> [arg]`)
    virtual QString surfaceCall(const QString&, const QString&, QString* errorOut) {
        if (errorOut) *errorOut = QStringLiteral("surfaceCall not supported by plugin");
        return {};
    }

    // Theme kind
    [[nodiscard]] virtual ThemeTokenPatch themeTokens() const { return {}; }
};

// Convenience base class storing IPluginContext* and owning a synchronous QObject
// reactive scope torn down before onShutdown() and before dlclose().
class PluginBase : public IPlugin {
public:
    bool onLoad(IPluginContext* ctx) override {
        m_ctx = ctx;
        m_scope = std::make_unique<QObject>();
        return onInit();
    }
    void onUnload() override {
        m_scope.reset();
        onShutdown();
        m_ctx = nullptr;
    }

protected:
    virtual bool onInit() { return true; }
    virtual void onShutdown() {}

    [[nodiscard]] IPluginContext* ctx() const noexcept { return m_ctx; }
    [[nodiscard]] bool hasCtx() const noexcept { return m_ctx != nullptr; }
    [[nodiscard]] QObject* scope() const noexcept { return m_scope.get(); }

    void notifyChanged(std::uint32_t mask) const {
        if (m_ctx) m_ctx->notifyChanged(mask);
    }
    void notifyChanged(PluginChange flag) const {
        if (m_ctx) m_ctx->notifyChanged(flag);
    }
    template <typename T>
    [[nodiscard]] T setting(const QString& key, T fallback = {}) const {
        return m_ctx ? m_ctx->setting<T>(key, std::move(fallback)) : std::move(fallback);
    }
    TaskId every(int intervalMs, std::function<void()> fn) const {
        return m_ctx ? m_ctx->scheduleInterval(intervalMs, std::move(fn)) : 0u;
    }
    TaskId after(int delayMs, std::function<void()> fn) const {
        return m_ctx ? m_ctx->scheduleOnce(delayMs, std::move(fn)) : 0u;
    }
    bool copyText(const QString& text) const {
        return m_ctx && m_ctx->setClipboardText(text);
    }

private:
    IPluginContext* m_ctx = nullptr;
    std::unique_ptr<QObject> m_scope;
};

// Default no-op context base for concise plugin unit tests.
class StubPluginContext : public IPluginContext {
public:
    [[nodiscard]] QString pluginId() const override { return m_id; }
    [[nodiscard]] QString pluginDir() const override { return {}; }
    [[nodiscard]] const PluginManifest& manifest() const override { return m_manifest; }
    [[nodiscard]] bool isFirstParty() const override { return false; }
    [[nodiscard]] bool can(QStringView) const override { return true; }
    [[nodiscard]] QString localeCode() const override { return QStringLiteral("en"); }
    void notifyChanged(std::uint32_t) override {}
    [[nodiscard]] QVariant getSetting(const QString& key) const override { return m_settings.value(key); }
    bool setSetting(const QString& key, const QVariant& value) override { m_settings.insert(key, value); return true; }
    void resetSettings() override { m_settings.clear(); }
    [[nodiscard]] QVariant getState(const QString& key, const QVariant& fb = {}) const override { return m_state.value(key, fb); }
    void setState(const QString& key, const QVariant& value) override { m_state.insert(key, value); }
    void clearState() override { m_state.clear(); }
    [[nodiscard]] QVariant getShared(const QString& key, const QVariant& fb = {}) const override { return m_shared.value(key, fb); }
    void setShared(const QString& key, const QVariant& value) override { m_shared.insert(key, value); }
    void clearShared() override { m_shared.clear(); }
    [[nodiscard]] QString tr(const QString& key, const QVariantMap& = {}) const override { return key; }
    void log(const QString&) const override {}
    void notify(const QString&, const QString&) override {}
    void showOsd(const QString&, const QString&, double = -1.0) override {}
    void reportError(const QString&) override {}
    void openPanel(const QString& = {}, const SurfaceAnchor& = {}) override {}
    void togglePanel(const QString& = {}, const SurfaceAnchor& = {}) override {}
    void closePanel() override {}
    void openOverlay(const QString& = {}) override {}
    void closeOverlay() override {}
    void openMenu(const QString& = {}, const SurfaceAnchor& = {}) override {}
    void closeMenu() override {}
    TaskId scheduleInterval(int, std::function<void()>) override { return 0u; }
    TaskId scheduleOnce(int, std::function<void()>) override { return 0u; }
    void cancelTask(TaskId) override {}
    TaskId runCommand(CommandRequest, std::function<void(const CommandResult&)>) override { return 0u; }
    TaskId watchCommandLines(CommandRequest, std::function<void(const QString&)>,
                             std::function<void(CommandStatus, int, const QString&)>) override { return 0u; }
    TaskId httpRequest(HttpRequest, std::function<void(const HttpResult&)>) override { return 0u; }
    TaskId readFileAsync(const QString&, std::size_t, std::function<void(const FileReadResult&)>) override { return 0u; }
    TaskId readJsonAsync(const QString&, std::size_t, std::function<void(const JsonReadResult&)>) override { return 0u; }
    bool readFileSync(const QString&, QByteArray*, std::size_t = 1024u * 1024u) const override { return false; }
    bool writeFileAtomic(const QString&, QByteArrayView, int = 0600) override { return false; }
    TaskId watchFile(const QString&, std::function<void()>, int = 50) override { return 0u; }
    TaskId getSecret(const QString&, std::function<void(const SecretResult&)>) override { return 0u; }
    TaskId setSecret(const QString&, const QString&, std::function<void(bool, const QString&)>) override { return 0u; }
    TaskId deleteSecret(const QString&, std::function<void(bool, const QString&)>) override { return 0u; }
    [[nodiscard]] QString clipboardText() const override { return {}; }
    bool setClipboardText(const QString&) override { return false; }
    TaskId watchClipboard(std::function<void(const QString&)>) override { return 0u; }
    [[nodiscard]] ThemeSnapshot theme() const override { return {}; }
    [[nodiscard]] SystemAudioSnapshot audio() const override { return {}; }
    [[nodiscard]] SystemNetworkSnapshot network() const override { return {}; }
    [[nodiscard]] SystemBluetoothSnapshot bluetooth() const override { return {}; }
    [[nodiscard]] SystemCaptureSnapshot capture() const override { return {}; }
    bool registerIpcTarget(const QString&, PluginIpcCallback) override { return false; }
    void triggerShellAction(const QString&) override {}
    void openCalendar() override {}
    void openNotifications() override {}
    [[nodiscard]] QJsonObject queryShellStatus(const QString&) const override { return {}; }

protected:
    QString m_id;
    PluginManifest m_manifest;
    QVariantMap m_settings;
    QVariantMap m_state;
    QVariantMap m_shared;
};

using AbiInfoFn = PluginAbiInfo (*)();
using CreatePluginFn = IPlugin* (*)();
using DestroyPluginFn = void (*)(IPlugin*);

} // namespace lerp::shell::plugin

// Convenience macro for external native C++23 shared-library plugins.
#define LERP_DECLARE_PLUGIN(PluginClass)                                                \
    extern "C" {                                                                        \
    __attribute__((used, section(".note.lerp.abi")))                                    \
    alignas(4) static const ::lerp::shell::plugin::PluginAbiElfNote                     \
        lerp_plugin_abi_note = {                                                        \
            ::lerp::shell::plugin::kPluginAbiNoteNameSize,                              \
            static_cast<std::uint32_t>(sizeof(::lerp::shell::plugin::PluginAbiInfo)),   \
            ::lerp::shell::plugin::kPluginAbiNoteType,                                  \
            {'L', 'E', 'R', 'P', '_', 'A', 'B', 'I', '\0', '\0', '\0', '\0'},           \
            {::lerp::shell::plugin::kPluginAbiVersion,                                  \
             static_cast<std::uint32_t>(QT_VERSION_MAJOR),                              \
             static_cast<std::uint32_t>(QT_VERSION_MINOR),                              \
             ::lerp::shell::plugin::kPluginApiSignature},                               \
        };                                                                              \
    __attribute__((visibility("default"))) ::lerp::shell::plugin::PluginAbiInfo         \
    lerp_plugin_abi_info() {                                                            \
        return {::lerp::shell::plugin::kPluginAbiVersion,                               \
                static_cast<std::uint32_t>(QT_VERSION_MAJOR),                           \
                static_cast<std::uint32_t>(QT_VERSION_MINOR),                           \
                ::lerp::shell::plugin::kPluginApiSignature};                            \
    }                                                                                   \
    __attribute__((visibility("default"))) ::lerp::shell::plugin::IPlugin*              \
    lerp_plugin_create() {                                                              \
        return new PluginClass();                                                       \
    }                                                                                   \
    __attribute__((visibility("default"))) void lerp_plugin_destroy(                    \
        ::lerp::shell::plugin::IPlugin* plugin) {                                       \
        delete plugin;                                                                  \
    }                                                                                   \
    }

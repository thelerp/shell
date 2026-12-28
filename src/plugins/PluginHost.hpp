#pragma once

#include "ShellContext.hpp"
#include "platform/IpcServer.hpp"
#include "plugins/PluginApi.hpp"
#include "plugins/PluginElfAbi.hpp"
#include "plugins/PluginRegistry.hpp"
#include "plugins/PluginTypes.hpp"

#include <QLibrary>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>

class PluginScanner;
class QNetworkAccessManager;
class QQuickItem;
class QScreen;

namespace lerp::shell::plugin {

class PluginIoSession;
class PluginMenuWindow;
class PluginOverlayWindow;
class PluginPanelWindow;

// Runtime host owning PluginRegistry, PluginScanner, built-in & native .so IPlugin instances,
// managed Panel/Menu/Overlay windows, Theme override controller, and `plugins` IPC handler.
class PluginHost final : public QObject {
    Q_OBJECT

public:
    using BuiltinFactory = std::function<std::unique_ptr<IPlugin>()>;

    explicit PluginHost(const ShellContext& ctx, QObject* parent = nullptr);
    explicit PluginHost(ShellContext&&, QObject* = nullptr) = delete;
    ~PluginHost() override;
    void registerBuiltin(const PluginManifest& manifest, BuiltinFactory factory);
    // Registers a non-builtin in-process factory (e.g. for host circuit-breaker tests).
    void registerExternalFactory(const PluginManifest& manifest, BuiltinFactory factory);

    // Starts scanner, loads built-in & native plugins, starts services, watches filesystem.
    void start();
    void stop();

    // Crash-loop sentinel path override (defaults to GenericStateLocation/lerp/shell/loading-plugin.txt).
    void setCrashSentinelPath(const QString& path);
    [[nodiscard]] QString crashSentinelPath() const;

    // Pure-C++ pre-dlopen ELF64 .note.lerp.abi verification.
    [[nodiscard]] static ElfAbiCheckResult inspectPluginElfAbi(const QString& path);

    // Looks up which loaded non-builtin plugin owns an executable instruction address.
    [[nodiscard]] static QString attributeCrashAddressForTest(std::uintptr_t pc);

    [[nodiscard]] PluginRegistry& registry() noexcept { return m_registry; }
    [[nodiscard]] const PluginRegistry& registry() const noexcept { return m_registry; }

    // Reloads all plugins or a single plugin (clears errors, reloads changed .so safely).
    void reloadAll();
    bool reloadPlugin(const QString& pluginId);

    // Enable / disable / place / theme mutations (persisted via TypedSettings single writer).
    bool setPluginEnabled(const QString& pluginId, bool enabled, QString* errorOut = nullptr);
    bool setBarPlacement(const QString& pluginId, const QString& section, int index, QString* errorOut = nullptr);
    bool setActiveTheme(const QString& pluginId, QString* errorOut = nullptr);
    void clearActiveTheme();
    bool setPluginSetting(const QString& pluginId, const QString& key, const QVariant& value, QString* errorOut = nullptr);

    // Query APIs for shell surfaces & overlays
    [[nodiscard]] QVector<const PluginDescriptor*> barWidgetsFor(QStringView section,
                                                                 bool includeErrored = false) const;
    [[nodiscard]] QVector<const PluginDescriptor*> dockItems() const;
    [[nodiscard]] QVector<const PluginDescriptor*> desktopWidgets() const;
    [[nodiscard]] QVector<ControlTileState> controlTiles() const;
    [[nodiscard]] std::optional<ControlTileState> controlTileFor(const QString& pluginId) const;
    [[nodiscard]] QVector<PluginCommandItem> commands() const;
    [[nodiscard]] QVector<PluginSearchResult> search(const QString& query) const;
    [[nodiscard]] QVector<PluginMenuItem> menuItemsFor(const QString& pluginId) const;
    [[nodiscard]] BarWidgetState barWidgetState(const QString& pluginId) const;
    [[nodiscard]] DockItemState dockItemState(const QString& pluginId) const;
    [[nodiscard]] ThemeTokenPatch activeThemePatch() const;
    [[nodiscard]] QString activeThemeId() const { return m_activeThemeId; }

    // Plugin UI creation helpers (items are tracked and torn down synchronously before .so unload)
    QQuickItem* createBarWidgetItem(const QString& pluginId, QQuickItem* parent);
    QQuickItem* createDockItem(const QString& pluginId, QQuickItem* parent);
    QQuickItem* createDesktopWidget(const QString& pluginId, QQuickItem* parent);

    // Interaction dispatchers
    void clickBarWidget(const QString& pluginId, int button, const SurfaceAnchor& anchor = {});
    void clickDockItem(const QString& pluginId);
    bool toggleControlTile(const QString& pluginId);
    bool setControlTileValue(const QString& pluginId, double value);
    bool runCommand(const QString& pluginId, const QString& commandId);
    bool activateSearchResult(const QString& pluginId, const QString& itemId, const QString& action = {});
    bool runMenuItem(const QString& pluginId, const QString& itemId);

    // Managed overlay surface controls (Panel / Menu / Overlay)
    bool openPanel(const QString& pluginId, const QString& payload = {}, const SurfaceAnchor& anchor = {});
    bool togglePanel(const QString& pluginId, const QString& payload = {}, const SurfaceAnchor& anchor = {});
    void closePanel(const QString& pluginId);
    bool openOverlay(const QString& pluginId, const QString& payload = {});
    void closeOverlay(const QString& pluginId);
    bool openMenu(const QString& pluginId, const QString& payload = {}, const SurfaceAnchor& anchor = {});
    void closeMenu(const QString& pluginId);
    void closeAllPluginSurfaces(const QObject* except = nullptr);
    QString surfaceCall(const QString& pluginId, const QString& method, const QString& arg, QString* errorOut = nullptr);

    // Full `plugins` IPC handler (implemented in PluginIpc.cpp)
    [[nodiscard]] IpcResult handleControlIpc(const QStringList& args);

    // Notify loaded plugins when shell theme changes
    void notifyShellThemeChanged();

signals:
    // Emitted synchronously BEFORE a plugin's items/processes/library are torn down.
    void pluginAboutToUnload(const QString& pluginId);
    // Lightweight in-place state refresh for a single bar widget (no structural rebuild).
    void barWidgetStateChanged(const QString& pluginId);

    void pluginsReloaded();
    void barWidgetsChanged();
    void dockItemsChanged();
    void desktopWidgetsChanged();
    void controlTilesChanged();
    void commandsChanged();
    void searchProvidersChanged();
    void servicesChanged();
    void activeThemeChanged();
    void pluginOsdRequested(const QString& icon, const QString& label, double value);

private:
    class ContextImpl;
    class CrashSentinelGuard;

    struct PluginDeleter {
        DestroyPluginFn destroyFn = nullptr;
        void operator()(IPlugin* p) const noexcept {
            if (!p) return;
            if (destroyFn) destroyFn(p);
            else delete p;
        }
    };

    struct LoadedPlugin {
        QString id;
        int revision = 0;
        bool trusted = false;
        QStringList capabilities;
        QString manifestVersion;
        qint64 libraryMtimeMs = 0;
        qint64 librarySize = 0;
        QString sourceLibraryPath;
        QString stagedLibraryPath;
        bool isNativeSo = false;
        bool isBuiltin = false;
        // Declaration order matters: library MUST outlive io, scope, trackedItems, instance, and ctx!
        std::unique_ptr<QLibrary> library;
        std::unique_ptr<PluginIoSession> io;
        std::unique_ptr<QObject> lifetimeScope;
        std::shared_ptr<bool> alive = std::make_shared<bool>(true);
        QVector<QPointer<QQuickItem>> trackedItems;
        std::unique_ptr<IPlugin, PluginDeleter> instance;
        std::unique_ptr<ContextImpl> ctx;
        QStringList registeredIpcTargets;
        bool serviceStarted = false;
        bool unavailable = false;
        bool pendingUnload = false;
        int activeCallDepth = 0;
    };

    void connectSettingsSignals();
    void schedulePolicySync();
    void applyPolicySync();
    void syncPolicyFromSettings();
    void checkCrashSentinelOnStart();
    bool updatePluginEnabledPolicy(const QString& id, bool enabled, QString* errorOut);
    void reconcileLoadedPlugins();
    void loadPlugin(const PluginDescriptor& desc);
    void requestUnloadPlugin(const QString& pluginId);
    void unloadPluginNow(const QString& pluginId);
    void refreshActiveTheme();
    void handlePluginChange(const QString& pluginId, std::uint32_t changeMask);
    void flushPendingChanges();
    void emitDomainRefreshSignals();
    void reportPluginFailure(const QString& pluginId, const QString& op, const QString& detail);
    [[nodiscard]] LoadedPlugin* findLoaded(const QString& pluginId);
    [[nodiscard]] const LoadedPlugin* findLoaded(const QString& pluginId) const;
    void cleanupManagedWindows(const QString& pluginId);
    [[nodiscard]] bool isServiceRunning(const QString& pluginId) const;
    [[nodiscard]] QJsonObject serviceStatus(const QString& pluginId) const;

    // Single guarded invocation primitive (tracks reentrant call depth & defers unload safely).
    template <typename R = void, typename Fn>
    R callPlugin(const QString& pluginId, QLatin1StringView op, Fn&& fn, R fallback = {}) const;

    const ShellContext& m_ctx;
    PluginRegistry m_registry;
    std::unique_ptr<PluginScanner> m_scanner;
    std::unique_ptr<QNetworkAccessManager> m_sharedNam;
    QObject m_processReaper;
    bool m_started = false;
    bool m_policySyncQueued = false;
    bool m_changesFlushQueued = false;
    std::unordered_map<QString, std::uint32_t> m_pendingChanges;
    QPointer<QObject> m_observedSettings;
    std::array<std::uint64_t, 5> m_pluginObsIds{};

    std::unordered_map<QString, BuiltinFactory> m_builtinFactories;
    std::unordered_map<QString, std::unique_ptr<LoadedPlugin>> m_loaded;
    std::unordered_map<QString, std::unique_ptr<PluginPanelWindow>> m_panels;
    std::unordered_map<QString, std::unique_ptr<PluginMenuWindow>> m_menus;
    std::unordered_map<QString, std::unique_ptr<PluginOverlayWindow>> m_overlays;

    QString m_activeThemeId;
    ThemeTokenPatch m_activeThemePatch;
    QString m_crashSentinelPath;
    QStringList m_activeSentinelStack;
};

} // namespace lerp::shell::plugin

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <unordered_map>

#include <QElapsedTimer>
#include <QObject>
#include <QScreen>
#include <QSet>

#include "ShellActionRegistry.hpp"
#include "ShellContext.hpp"

class AudioBridge;
class BluetoothBridge;
class Brightness;
class CapsLock;
class ClipboardBridge;
class DesktopFiles;
class IconCache;
class NetworkBridge;
class PowerBridge;
class RecorderBridge;
class SystemInhibitor;
class UDisks2Bridge;

namespace SettingsCore {
class TypedSettings;
}

namespace lerp::shell {

class AppCatalog;
class BarPopoverWindow;
class CoalescedProcess;
class ControlCenterWindow;
class DesktopPolicyService;
class ForeignToplevelClient;
class GlobalShortcuts;
class HyprClient;
class IdleController;
class IpcServer;
class MprisClient;
class NetworkSecretAgent;
class NotifDaemon;
class NotificationCenterWindow;
class NotificationToastWindow;
class OsdWindow;
class OverviewWindow;
class PanelManager;
enum class PanelEdge : std::uint8_t;
enum class PopoverKind : std::uint8_t;
class PolkitAgent;
class PortalBridge;
class PrivacyMonitor;
class SessionLockMonitor;
class ShellSystemState;
class SpotlightWindow;
class SwitcherWindow;
class SystemActions;
class SystemDialogWindow;
class TrayWatcher;
class WallpaperWindow;
class WellbeingService;

class ShellApp final : public QObject {
    Q_OBJECT

public:
    explicit ShellApp(QElapsedTimer startTimer, QObject* parent = nullptr);
    ~ShellApp() override;

    bool start();

private:
    void syncTheme();
    void syncIdlePolicy();
    void syncWellbeingPolicy();
    void syncDesktopPolicy();
    void triggerVisualAlert(QScreen* preferredScreen = nullptr);
    void registerActions();
    void registerIpcHandlers();
    void registerConfigIpc();
    void registerOverlayIpc();
    void registerAppearanceIpc();
    void registerPluginIpc();
    void registerLayoutIpc();
    void registerSystemIpc();
    void notifySystemdReady();
    void setGaming(bool active);
    void showOsd(const QString& kind, double value, bool muted = false);
    void showPluginOsd(const QString& icon, const QString& label, double value = -1.0);
    bool handleAction(const QString& action, QScreen* preferredScreen = nullptr);
    void handlePanelAction(const QString& action, QScreen* screen, const QPoint& anchorGlobal, PanelEdge edge);
    void handleGlobalShortcut(const QString& appId, const QString& id, bool pressed);
    void adjustHardwareVolume(double delta);
    void toggleHardwareMute();
    void toggleHardwareMicMute();
    void querySinkVolumeOsd(bool zeroWhenMuted);
    void enqueueAudioCmd(const QStringList& args, std::function<void()> onDone);
    void drainAudioCmdQueue();
    void clampSinkVolumeIfOveramplified();
    void adjustHardwareBrightness(double delta);
    void adjustKeyboardBacklight(double delta);
    std::expected<QString, QString> toggleRecording();
    void launchCapture(const QStringList& args);
    void closeAllOverlays(const QObject* except = nullptr);
    void promptWifiPassword(QScreen* preferredScreen, const QString& ssid);
    [[nodiscard]] QScreen* activeScreen(QScreen* preferred = nullptr) const;
    [[nodiscard]] QString formatMetrics() const;
    static qint64 readProcStatusKiB(const char* key);
    static PopoverKind popoverKindFromString(const QString& s);

    ControlCenterWindow* ensureControlCenter();
    NotificationCenterWindow* ensureNotifCenter();
    SpotlightWindow* ensureSpotlight();
    BarPopoverWindow* ensurePopover();
    SwitcherWindow* ensureSwitcher();
    OverviewWindow* ensureOverview();
    WallpaperWindow* ensureWallpaper();
    SystemDialogWindow* ensureDialogs();

    QElapsedTimer m_startTimer;
    bool m_loggedFirstFrame = false;
    bool m_notifiedReady = false;
    bool m_gaming = false;
    bool m_syncingTheme = false;

    std::unique_ptr<SettingsCore::TypedSettings> m_settings;
    std::unique_ptr<HyprClient> m_hypr;
    std::unique_ptr<IpcServer> m_ipc;
    std::unique_ptr<TrayWatcher> m_tray;
    std::unique_ptr<MprisClient> m_mpris;
    std::unique_ptr<NotifDaemon> m_notif;
    std::unique_ptr<IdleController> m_idle;
    std::unique_ptr<SessionLockMonitor> m_sessionLock;
    std::unique_ptr<WellbeingService> m_wellbeing;
    std::unique_ptr<DesktopPolicyService> m_desktopPolicy;
    std::unique_ptr<GlobalShortcuts> m_shortcuts;
    std::unique_ptr<ForeignToplevelClient> m_toplevels;
    std::unique_ptr<PortalBridge> m_portal;
    std::unique_ptr<PolkitAgent> m_polkit;
    std::unique_ptr<NetworkSecretAgent> m_nmSecretAgent;
    std::unique_ptr<PrivacyMonitor> m_privacy;
    std::unique_ptr<SystemActions> m_actions;
    std::unique_ptr<AppCatalog> m_apps;
    std::unique_ptr<DesktopFiles> m_desktopFiles;
    std::unique_ptr<IconCache> m_iconCache;
    std::unique_ptr<AudioBridge> m_audio;
    std::unique_ptr<Brightness> m_brightness;
    std::unique_ptr<CapsLock> m_capsLock;
    std::unique_ptr<ClipboardBridge> m_clipboard;
    std::unique_ptr<NetworkBridge> m_network;
    std::unique_ptr<BluetoothBridge> m_bluetooth;
    std::unique_ptr<PowerBridge> m_power;
    std::unique_ptr<RecorderBridge> m_recorder;
    std::unique_ptr<SystemInhibitor> m_inhibitor;
    std::unique_ptr<UDisks2Bridge> m_udisks;
    std::unique_ptr<CoalescedProcess> m_sinkProc;
    std::unique_ptr<CoalescedProcess> m_sourceProc;
    struct QueuedAudioCmd {
        QStringList args;
        std::function<void()> onDone;
    };
    QVector<QueuedAudioCmd> m_audioCmdQueue;
    bool m_audioCmdRunning = false;

    ShellContext m_ctx;
    ShellActionRegistry m_actionRegistry;
    std::unique_ptr<plugin::PluginHost> m_plugins;
    std::unique_ptr<PanelManager> m_panelManager;
    std::unique_ptr<ShellSystemState> m_systemState;
    std::unique_ptr<OsdWindow> m_osd;
    std::unique_ptr<NotificationToastWindow> m_notifToasts;

    // Lazy-allocated overlays (never instantiated until first requested).
    std::unique_ptr<ControlCenterWindow> m_controlCenter;
    std::unique_ptr<NotificationCenterWindow> m_notifCenter;
    std::unique_ptr<SpotlightWindow> m_spotlight;
    std::unique_ptr<BarPopoverWindow> m_popover;
    std::unique_ptr<SwitcherWindow> m_switcher;
    std::unique_ptr<OverviewWindow> m_overview;
    std::unique_ptr<WallpaperWindow> m_wallpaper;
    std::unique_ptr<SystemDialogWindow> m_dialogs;
    QString m_activePortalDialogId;
    bool m_polkitDialogActive = false;
    quint64 m_activeNmSecretId = 0;
    QString m_wifiPromptSsid;
    qint64 m_recordGuardUntilMs = 0;
    QSet<quint32> m_seenToastIds;
};

} // namespace lerp::shell

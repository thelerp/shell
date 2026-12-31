#pragma once

#include <functional>

#include <QString>

class QScreen;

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

namespace plugin {
class PluginHost;
} // namespace plugin

class AppCatalog;
class ForeignToplevelClient;
class HyprClient;
class IdleController;
class IpcServer;
class MprisClient;
class NotifDaemon;
class PanelManager;
class PortalBridge;
class PrivacyMonitor;
class SessionLockMonitor;
class ShellSystemState;
class SystemActions;
class TrayWatcher;

// Non-owning handle to core shell services owned by ShellApp.
struct ShellContext {
    SettingsCore::TypedSettings* settings = nullptr;
    HyprClient* hypr = nullptr;
    IpcServer* ipc = nullptr;
    ForeignToplevelClient* toplevels = nullptr;
    PanelManager* panels = nullptr;
    ShellSystemState* systemState = nullptr;
    plugin::PluginHost* plugins = nullptr;
    TrayWatcher* tray = nullptr;
    MprisClient* mpris = nullptr;
    NotifDaemon* notif = nullptr;
    IdleController* idle = nullptr;
    SessionLockMonitor* sessionLock = nullptr;
    PortalBridge* portal = nullptr;
    PrivacyMonitor* privacy = nullptr;
    SystemActions* actions = nullptr;
    AppCatalog* apps = nullptr;
    DesktopFiles* desktopFiles = nullptr;
    IconCache* iconCache = nullptr;
    AudioBridge* audio = nullptr;
    Brightness* brightness = nullptr;
    CapsLock* capsLock = nullptr;
    ClipboardBridge* clipboard = nullptr;
    NetworkBridge* network = nullptr;
    BluetoothBridge* bluetooth = nullptr;
    PowerBridge* power = nullptr;
    RecorderBridge* recorder = nullptr;
    SystemInhibitor* inhibitor = nullptr;
    UDisks2Bridge* udisks = nullptr;

    std::function<void(const QString& kind, double value, bool muted)> showOsd;
    std::function<void(const QString& icon, const QString& label, double value)> showPluginOsd;
    std::function<bool()> gamingActive;
    std::function<void(bool)> setGaming;
    std::function<void(const QString& action)> triggerAction;
    std::function<void(QScreen* screen, const QString& ssid)> promptWifiPassword;
    std::function<int(const QScreen* screen, int edge)> reservedEdgePx;
    std::function<int(const QScreen* screen, int edge)> visibleEdgePx;
};

} // namespace lerp::shell

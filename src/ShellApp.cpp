#include "ShellApp.hpp"
#include "ShellSystemState.hpp"

#include <QColor>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QIcon>
#include <QJsonObject>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QScreen>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include <lerp/core/AudioBridge.h>
#include <lerp/core/BluetoothBridge.h>
#include <lerp/core/Brightness.h>
#include <lerp/core/CapsLock.h>
#include <lerp/core/ClipboardBridge.h>
#include <lerp/core/DesktopFiles.h>
#include <lerp/core/IconCache.h>
#include <lerp/core/NetworkBridge.h>
#include <lerp/core/PowerBridge.h>
#include <lerp/core/RecorderBridge.h>
#include <lerp/core/SystemInhibitor.h>
#include <lerp/core/TypedSettings.h>
#include <lerp/core/UDisks2Bridge.h>
#include <lerp/kit/LerpKit.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include "overlays/ControlCenterWindow.hpp"
#include "overlays/NotificationWindow.hpp"
#include "overlays/PopoverWindows.hpp"
#include "overlays/SpotlightWindow.hpp"
#include "overlays/SwitcherWindow.hpp"
#include "overlays/SystemDialogs.hpp"
#include "overlays/WallpaperWindow.hpp"
#include "platform/AppCatalog.hpp"
#include "platform/DesktopPolicyService.hpp"
#include "platform/ForeignToplevelClient.hpp"
#include "platform/GlobalShortcuts.hpp"
#include "platform/HyprClient.hpp"
#include "platform/IdleController.hpp"
#include "platform/IpcServer.hpp"
#include "platform/MprisClient.hpp"
#include "platform/NetworkSecretAgent.hpp"
#include "platform/NotifDaemon.hpp"
#include "platform/PolkitAgent.hpp"
#include "platform/PortalBridge.hpp"
#include "platform/PrivacyMonitor.hpp"
#include "platform/SessionLockMonitor.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"
#include "platform/SystemdNotify.hpp"
#include "platform/TrayWatcher.hpp"
#include "platform/WellbeingService.hpp"
#include "panels/PanelManager.hpp"
#include "plugins/BuiltinPlugins.hpp"
#include "plugins/PluginHost.hpp"
#include "surfaces/OsdWindow.hpp"
#include "ui/ShellGlass.hpp"

namespace lerp::shell {

qint64 ShellApp::readProcStatusKiB(const char* key) {
    QFile f(QStringLiteral("/proc/self/status"));
    if (!f.open(QIODevice::ReadOnly)) return -1;
    const QByteArray prefix(key);
    for (const QByteArray& line : f.readAll().split('\n')) {
        if (!line.startsWith(prefix)) continue;
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() >= 2) return parts[1].toLongLong();
    }
    return -1;
}

PopoverKind ShellApp::popoverKindFromString(const QString& s) {
    if (s == QLatin1String("menu") || s == QLatin1String("system")) return PopoverKind::SystemMenu;
    if (s == QLatin1String("calendar") || s == QLatin1String("cal")) return PopoverKind::Calendar;
    if (s == QLatin1String("volume") || s == QLatin1String("sound")) return PopoverKind::Volume;
    if (s == QLatin1String("wifi") || s == QLatin1String("network")) return PopoverKind::Wifi;
    if (s == QLatin1String("bluetooth") || s == QLatin1String("bt")) return PopoverKind::Bluetooth;
    if (s == QLatin1String("accessibility") || s == QLatin1String("a11y")) return PopoverKind::Accessibility;
    return PopoverKind::None;
}

ShellApp::ShellApp(QElapsedTimer startTimer, QObject* parent)
    : QObject(parent)
    , m_startTimer(startTimer)
    , m_settings(std::make_unique<SettingsCore::TypedSettings>(this))
    , m_hypr(std::make_unique<HyprClient>(this))
    , m_ipc(std::make_unique<IpcServer>(this))
    , m_tray(std::make_unique<TrayWatcher>(this))
    , m_mpris(std::make_unique<MprisClient>(this))
    , m_notif(std::make_unique<NotifDaemon>(this))
    , m_idle(std::make_unique<IdleController>(m_hypr.get(), this))
    , m_sessionLock(std::make_unique<SessionLockMonitor>(m_idle.get(), this))
    , m_wellbeing(std::make_unique<WellbeingService>(
          m_idle.get(), m_sessionLock.get(), m_notif.get(), m_hypr.get(), this))
    , m_desktopPolicy(std::make_unique<DesktopPolicyService>(m_hypr.get(), this))
    , m_shortcuts(std::make_unique<GlobalShortcuts>(this))
    , m_toplevels(std::make_unique<ForeignToplevelClient>(this))
    , m_portal(std::make_unique<PortalBridge>(this))
    , m_polkit(std::make_unique<PolkitAgent>(this))
    , m_nmSecretAgent(std::make_unique<NetworkSecretAgent>(this))
    , m_privacy(std::make_unique<PrivacyMonitor>(this))
    , m_actions(std::make_unique<SystemActions>(this))
    , m_apps(std::make_unique<AppCatalog>(this))
    , m_desktopFiles(std::make_unique<DesktopFiles>(this))
    , m_iconCache(std::make_unique<IconCache>(this))
    , m_audio(std::make_unique<AudioBridge>(this))
    , m_brightness(std::make_unique<Brightness>(this))
    , m_capsLock(std::make_unique<CapsLock>(this))
    , m_clipboard(std::make_unique<ClipboardBridge>(this))
    , m_network(std::make_unique<NetworkBridge>(this))
    , m_bluetooth(std::make_unique<BluetoothBridge>(this))
    , m_power(std::make_unique<PowerBridge>(this))
    , m_recorder(std::make_unique<RecorderBridge>(this))
    , m_inhibitor(std::make_unique<SystemInhibitor>(this))
    , m_udisks(std::make_unique<UDisks2Bridge>(this))
    , m_sinkProc(std::make_unique<CoalescedProcess>(this))
    , m_sourceProc(std::make_unique<CoalescedProcess>(this)) {
    m_ctx.settings = m_settings.get();
    m_ctx.hypr = m_hypr.get();
    m_ctx.ipc = m_ipc.get();
    m_ctx.toplevels = m_toplevels.get();
    m_ctx.tray = m_tray.get();
    m_ctx.mpris = m_mpris.get();
    m_ctx.notif = m_notif.get();
    m_ctx.idle = m_idle.get();
    m_ctx.sessionLock = m_sessionLock.get();
    m_ctx.portal = m_portal.get();
    m_ctx.privacy = m_privacy.get();
    m_ctx.actions = m_actions.get();
    m_ctx.apps = m_apps.get();
    m_ctx.desktopFiles = m_desktopFiles.get();
    m_ctx.iconCache = m_iconCache.get();
    m_ctx.audio = m_audio.get();
    m_ctx.brightness = m_brightness.get();
    m_ctx.capsLock = m_capsLock.get();
    m_ctx.clipboard = m_clipboard.get();
    m_ctx.network = m_network.get();
    m_ctx.bluetooth = m_bluetooth.get();
    m_ctx.power = m_power.get();
    m_ctx.recorder = m_recorder.get();
    m_ctx.inhibitor = m_inhibitor.get();
    m_ctx.udisks = m_udisks.get();
    m_ctx.showOsd = [this](const QString& kind, double value, bool muted) {
        showOsd(kind, value, muted);
    };
    m_ctx.showPluginOsd = [this](const QString& icon, const QString& label, double value) {
        showPluginOsd(icon, label, value);
    };
    m_ctx.gamingActive = [this]() { return m_gaming; };
    m_ctx.setGaming = [this](bool active) { setGaming(active); };
    m_ctx.triggerAction = [this](const QString& action) { handleAction(action); };
    m_ctx.promptWifiPassword = [this](QScreen* scr, const QString& ssid) {
        promptWifiPassword(scr, ssid);
    };
    m_ctx.reservedEdgePx = [this](const QScreen* scr, int edge) {
        return m_panelManager ? m_panelManager->reservedEdgePx(scr, static_cast<PanelEdge>(edge)) : 0;
    };
    m_ctx.visibleEdgePx = [this](const QScreen* scr, int edge) {
        return m_panelManager ? m_panelManager->visibleEdgePx(scr, static_cast<PanelEdge>(edge)) : 0;
    };

    m_systemState = std::make_unique<ShellSystemState>(m_ctx, this);
    m_ctx.systemState = m_systemState.get();

    m_plugins = std::make_unique<plugin::PluginHost>(m_ctx, this);
    m_ctx.plugins = m_plugins.get();

    m_panelManager = std::make_unique<PanelManager>(m_ctx, this);
    m_ctx.panels = m_panelManager.get();

    m_systemState->bindServices();
    registerActions();
}

ShellApp::~ShellApp() {
    if (m_notifiedReady) {
        (void)SystemdNotify::notifyStopping();
    }
    if (m_desktopPolicy) m_desktopPolicy->stop();
    if (m_wellbeing) m_wellbeing->stop();
    if (m_polkit) m_polkit->stop();
    if (m_nmSecretAgent) m_nmSecretAgent->stop();
    if (m_notif) m_notif->setScreenLockProbe({});
    if (m_sessionLock) m_sessionLock->stop();
    if (m_sinkProc) m_sinkProc->cancel();
    if (m_sourceProc) m_sourceProc->cancel();

    m_dialogs.reset();
    m_wallpaper.reset();
    m_overview.reset();
    m_switcher.reset();
    m_popover.reset();
    m_spotlight.reset();
    m_notifCenter.reset();
    m_controlCenter.reset();
    m_notifToasts.reset();
    m_osd.reset();
    if (m_panelManager) {
        m_panelManager->shutdown();
        m_ctx.panels = nullptr;
        m_panelManager.reset();
    }

    if (m_plugins) {
        m_plugins->stop();
        m_ctx.plugins = nullptr;
        m_plugins.reset();
    }
    m_ctx.systemState = nullptr;
    m_systemState.reset();

    m_sinkProc.reset();
    m_sourceProc.reset();
}

bool ShellApp::start() {
    syncTheme();

    auto& bar = m_settings->bar();
    auto& app = m_settings->appearance();
    auto& glass = m_settings->glass();
    auto& sysSec = m_settings->system();
    auto& pwr = m_settings->power();
    auto& notifSec = m_settings->notifications();

    bar.darkMode.observe(this, [this]() {
        syncTheme();
        policy::syncPairedWallpaper(m_ctx);
    });
    bar.wallpaperAppearance.observe(this, [this]() {
        policy::syncPairedWallpaper(m_ctx);
    });
    bar.accent.observe(this, [this]() { syncTheme(); });
    bar.fontFamily.observe(this, [this]() { syncTheme(); });
    bar.reduceMotion.observe(this, [this]() { syncTheme(); });
    bar.highContrast.observe(this, [this]() { syncTheme(); });
    bar.iconTheme.observe(this, [this]() { syncTheme(); });
    bar.showA11yMenu.observe(this, [this](bool show) {
        if (!show && m_popover && m_popover->isOpen()
            && m_popover->currentKind() == PopoverKind::Accessibility) {
            m_popover->closeOverlay();
        }
    });
    app.reduceMotion.observe(this, [this]() { syncTheme(); });
    app.iconTheme.observe(this, [this]() { syncTheme(); });
    glass.reduceTransparency.observe(this, [this]() { syncTheme(); });

    sysSec.gamingMode.observe(this, [this](bool gaming) {
        setGaming(gaming);
    });
    m_gaming = sysSec.gamingMode.get();
    sysSec.overamplification.observe(this, [this](bool enabled) {
        if (!enabled) clampSinkVolumeIfOveramplified();
    });

    notifSec.notifDnd.observe(this, [this](bool dnd) {
        m_notif->setDnd(dnd);
    });
    m_notif->setDnd(notifSec.notifDnd.get());

    m_settings->spotlight().spotlightEnabled.observe(this, [this](bool enabled) {
        if (!enabled && m_spotlight && m_spotlight->isOpen()) {
            m_spotlight->closeOverlay();
        }
    });
    m_settings->spotlight().clipHistory.observe(this, [this](bool enabled) {
        if (!m_clipboard) return;
        if (enabled) {
            m_clipboard->start();
        } else {
            m_clipboard->stop();
        }
    });
    if (m_clipboard && m_settings->spotlight().clipHistory.get()) {
        m_clipboard->start();
    }

    pwr.idleBlankMinutes.observe(this, [this]() { syncIdlePolicy(); });
    pwr.idleLockMinutes.observe(this, [this]() { syncIdlePolicy(); });
    pwr.idleSuspendMinutes.observe(this, [this]() { syncIdlePolicy(); });
    pwr.keepAwake.observe(this, [this](bool awake) {
        m_inhibitor->setActive(awake);
        syncIdlePolicy();
    });
    connect(m_inhibitor.get(), &SystemInhibitor::activeChanged, this, &ShellApp::syncIdlePolicy);
    m_inhibitor->setActive(pwr.keepAwake.get());

    connect(m_brightness.get(), &Brightness::changed, this, [this]() {
        if (m_brightness->available()) showOsd(QStringLiteral("brightness"), m_brightness->value(), false);
    });
    connect(m_capsLock.get(), &CapsLock::activeChanged, this, [this]() {
        if (m_capsLock->isAvailable()) showOsd(QStringLiteral("capslock"), m_capsLock->isActive() ? 1.0 : 0.0, false);
    });

    registerIpcHandlers();
    if (!m_ipc->start())
        qWarning() << "[lerp-shell] IPC server failed to listen on" << m_ipc->socketPath();

    m_hypr->connectToHyprland();
    if (!m_tray->start())
        qWarning() << "[lerp-shell] StatusNotifierWatcher could not register on session D-Bus";
    if (!m_mpris->start())
        qWarning() << "[lerp-shell] MPRIS watcher could not start on session D-Bus";
    if (!m_notif->start())
        qWarning() << "[lerp-shell] org.freedesktop.Notifications could not register on session D-Bus";

    if (m_polkit) {
        connect(m_polkit.get(), &PolkitAgent::promptRequested, this,
                [this](const QString& title, const QString& message, const QString& identityLabel,
                       const QString& promptText, bool echoOn) {
                    if (m_polkitDialogActive && m_dialogs && m_dialogs->isOpen()
                        && m_dialogs->currentKind() == DialogKind::SecretPrompt) {
                        m_dialogs->setSecretPromptBusy(false);
                        return;
                    }
                    closeAllOverlays(m_dialogs.get());
                    m_polkitDialogActive = true;
                    SecretPromptSpec spec;
                    spec.icon = lerp::kit::IconId::ShieldLock;
                    spec.title = title;
                    spec.subtitle = identityLabel.isEmpty()
                        ? message
                        : QStringLiteral("%1\nUser: %2").arg(message, identityLabel);
                    spec.placeholder = promptText.isEmpty() ? QStringLiteral("Enter password...") : promptText;
                    spec.actionLabel = QStringLiteral("Authenticate");
                    spec.busyLabel = QStringLiteral("Authenticating\u2026");
                    spec.passwordMode = !echoOn;
                    spec.onSubmit = [this](QString response) {
                        if (m_polkit) m_polkit->submitResponse(std::move(response));
                    };
                    spec.onCancel = [this]() {
                        m_polkitDialogActive = false;
                        if (m_polkit) m_polkit->cancelActive();
                    };
                    ensureDialogs()->openSecretPrompt(activeScreen(), spec);
                });
        connect(m_polkit.get(), &PolkitAgent::promptError, this, [this](const QString& error) {
            if (m_polkitDialogActive && m_dialogs) {
                m_dialogs->showSecretPromptError(error);
            }
        });
        connect(m_polkit.get(), &PolkitAgent::promptFinished, this, [this]() {
            if (!m_polkitDialogActive) return;
            m_polkitDialogActive = false;
            if (m_dialogs) m_dialogs->closeSecretPrompt();
        });
        (void)m_polkit->start();
    }

    if (m_nmSecretAgent) {
        connect(m_nmSecretAgent.get(), &NetworkSecretAgent::secretRequested, this,
                [this](quint64 requestId, const QString& title,
                       const QString& subtitle, const QString& placeholder) {
                    closeAllOverlays(m_dialogs.get());
                    m_activeNmSecretId = requestId;
                    SecretPromptSpec spec;
                    spec.icon = lerp::kit::IconId::Wifi;
                    spec.title = title;
                    spec.subtitle = subtitle;
                    spec.placeholder = placeholder;
                    spec.actionLabel = QStringLiteral("Connect");
                    spec.busyLabel = QStringLiteral("Connecting\u2026");
                    spec.passwordMode = true;
                    spec.onSubmit = [this, requestId](QString secret) {
                        if (m_activeNmSecretId == requestId) m_activeNmSecretId = 0;
                        if (m_dialogs) m_dialogs->closeSecretPrompt();
                        if (m_nmSecretAgent) m_nmSecretAgent->submitSecret(requestId, std::move(secret));
                    };
                    spec.onCancel = [this, requestId]() {
                        if (m_activeNmSecretId == requestId) m_activeNmSecretId = 0;
                        if (m_nmSecretAgent) m_nmSecretAgent->cancelSecret(requestId);
                    };
                    ensureDialogs()->openSecretPrompt(activeScreen(), spec);
                });
        connect(m_nmSecretAgent.get(), &NetworkSecretAgent::secretCancelled, this,
                [this](quint64 requestId) {
                    if (m_activeNmSecretId != requestId) return;
                    m_activeNmSecretId = 0;
                    if (m_dialogs) m_dialogs->closeSecretPrompt();
                });
        (void)m_nmSecretAgent->start();
    }

    if (m_network) {
        connect(m_network.get(), &NetworkBridge::operationFinished, this,
                [this](const QString& op, bool ok, const QString& error) {
                    if (op != QLatin1String("connectWifi") || m_wifiPromptSsid.isEmpty()) return;
                    if (ok) {
                        m_wifiPromptSsid.clear();
                        if (m_dialogs) m_dialogs->closeSecretPrompt();
                        if (m_systemState) m_systemState->refreshNetwork(true);
                    } else if (m_dialogs && m_dialogs->isOpen()
                               && m_dialogs->currentKind() == DialogKind::SecretPrompt) {
                        m_dialogs->showSecretPromptError(
                            error.isEmpty() ? QStringLiteral("Could not connect to Wi-Fi network.") : error);
                    }
                });
    }

    if (m_sessionLock) {
        connect(m_hypr.get(), &HyprClient::sessionLockChanged,
            m_sessionLock.get(), &SessionLockMonitor::setCompositorLocked);
    m_sessionLock->start();
        if (m_notif) {
            QPointer<SessionLockMonitor> lockMon(m_sessionLock.get());
            m_notif->setScreenLockProbe([lockMon]() {
                return lockMon ? lockMon->probeLockedNow() : false;
            });
            m_notif->setScreenLocked(m_sessionLock->isLocked());
            connect(m_sessionLock.get(), &SessionLockMonitor::lockedChanged,
                    m_notif.get(), &NotifDaemon::setScreenLocked);
        }
    }

    m_osd = std::make_unique<OsdWindow>(m_ctx);
    m_notifToasts = std::make_unique<NotificationToastWindow>(m_ctx);

    if (m_notif) {
        connect(m_notif.get(), &NotifDaemon::toastsChanged, this, [this]() {
            if (!m_notif) return;
            const auto& toasts = m_notif->activeToasts();
            QSet<quint32> currentIds;
            currentIds.reserve(toasts.size());
            bool hasNewToast = false;
            for (const NotificationItem& item : toasts) {
                currentIds.insert(item.id);
                if (!m_seenToastIds.contains(item.id)) {
                    hasNewToast = true;
                }
            }
            m_seenToastIds = std::move(currentIds);
            if (hasNewToast && m_settings
                && m_settings->accessibility().visualAlerts.get()
                && m_settings->notifications().notificationsEnabled.get()) {
                triggerVisualAlert();
            }
        });
    }

    if (m_plugins) {
        plugin::registerBuiltinPlugins(*m_plugins);
        connect(m_plugins.get(), &plugin::PluginHost::activeThemeChanged, this, &ShellApp::syncTheme);
        connect(m_plugins.get(), &plugin::PluginHost::pluginOsdRequested, this,
                [this](const QString& icon, const QString& label, double value) {
                    if (m_ctx.showPluginOsd) m_ctx.showPluginOsd(icon, label, value);
                });
        m_plugins->start();
        if (m_plugins->activeThemePatch().valid) {
            syncTheme();
        }
    }

    (void)m_idle->start();
    syncIdlePolicy();

    if (m_wellbeing) {
        m_wellbeing->setPlaySoundCallback([this]() {
            if (!m_audio || !m_settings) return;
            m_audio->playTestSound(m_settings->system().alertSound.get());
        });
        sysSec.screenTimeLimitEnabled.observe(this, [this]() { syncWellbeingPolicy(); });
        sysSec.screenTimeLimitHours.observe(this, [this]() { syncWellbeingPolicy(); });
        sysSec.screenTimeGrayscale.observe(this, [this]() { syncWellbeingPolicy(); });
        sysSec.breakEyesight.observe(this, [this]() { syncWellbeingPolicy(); });
        sysSec.breakMovement.observe(this, [this]() { syncWellbeingPolicy(); });
        sysSec.breakMovementMins.observe(this, [this]() { syncWellbeingPolicy(); });
        sysSec.breakSounds.observe(this, [this]() { syncWellbeingPolicy(); });
        m_settings->accessibility().invert.observe(this, [this]() { syncWellbeingPolicy(); });
        syncWellbeingPolicy();
        m_wellbeing->start();
    }

    if (m_desktopPolicy && m_settings) {
        m_desktopPolicy->setNightLightCallback([this](bool shouldBeOn) {
            const bool current = m_settings && m_settings->system().nightOn.get();
            if (m_settings && current != shouldBeOn) {
                m_settings->system().nightOn.set(shouldBeOn);
            }
            if (m_actions && (shouldBeOn || current)) {
                const int temp = m_settings ? m_settings->system().nightTemp.get() : 4000;
                m_actions->setNightLight(shouldBeOn, temp);
            }
        });
        auto& inpSec = m_settings->input();
        sysSec.nightSchedule.observe(this, [this]() { syncDesktopPolicy(); });
        sysSec.nightStartHour.observe(this, [this]() { syncDesktopPolicy(); });
        sysSec.nightEndHour.observe(this, [this]() { syncDesktopPolicy(); });
        sysSec.fileHistoryEnabled.observe(this, [this]() { syncDesktopPolicy(); });
        sysSec.fileHistoryDays.observe(this, [this]() { syncDesktopPolicy(); });
        sysSec.autoEmptyTrash.observe(this, [this]() { syncDesktopPolicy(); });
        sysSec.autoDeleteTemp.observe(this, [this]() { syncDesktopPolicy(); });
        sysSec.autoDeleteDays.observe(this, [this]() { syncDesktopPolicy(); });
        inpSec.kbSwitchPerWindow.observe(this, [this]() { syncDesktopPolicy(); });
        inpSec.kbLayout.observe(this, [this]() { syncDesktopPolicy(); });
        syncDesktopPolicy();
        m_desktopPolicy->start();
    }

    // Register native hyprland-global-shortcuts-v1 shell binds and portal shortcuts.
    connect(m_shortcuts.get(), &GlobalShortcuts::triggered, this, &ShellApp::handleGlobalShortcut);
    if (m_shortcuts->start()) {
        m_shortcuts->registerDefaultShellShortcuts();
    } else {
        qWarning() << "[lerp-shell] hyprland-global-shortcuts-v1 unavailable";
    }

    // Bind foreign-toplevel + hyprland mapping protocols for Dock minimize rects.
    if (!m_toplevels->start()) {
        qWarning() << "[lerp-shell] zwlr_foreign_toplevel_manager_v1 / hyprland_toplevel_mapping_v1 unavailable";
    }

    connect(m_portal.get(), &PortalBridge::bindingsSynced, this,
            [this](const QVector<ShortcutBinding>& bindings) {
                QVector<GlobalShortcuts::BindingSpec> specs;
                specs.reserve(bindings.size());
                for (const ShortcutBinding& b : bindings) {
                    specs.push_back({b.key, b.description, {}});
                }
                m_shortcuts->syncAppShortcuts(QStringLiteral("lerp-gs"), specs);
            });
    connect(m_portal.get(), &PortalBridge::promptRequested, this, [this](const QJsonObject& payload) {
        const QString reqId = payload.value(QStringLiteral("requestId")).toString();
        if (reqId.isEmpty()) return;
        QString requester = payload.value(QStringLiteral("appName")).toString().trimmed();
        if (requester.isEmpty()) requester = payload.value(QStringLiteral("appId")).toString().trimmed();
        if (requester.isEmpty()) requester = QStringLiteral("An application");

        QJsonObject triggers;
        QStringList lines;
        for (const QJsonValue& v : payload.value(QStringLiteral("shortcuts")).toArray()) {
            const QJsonObject item = v.toObject();
            const QString id = item.value(QStringLiteral("id")).toString();
            const QString desc = item.value(QStringLiteral("description")).toString(id);
            const QString trig = item.value(QStringLiteral("trigger")).toString();
            const QString disp = item.value(QStringLiteral("display")).toString(trig);
            if (!id.isEmpty() && !trig.isEmpty()) triggers.insert(id, trig);
            if (lines.size() < 5) {
                lines.push_back(disp.isEmpty() ? desc : QStringLiteral("%1 (%2)").arg(desc, disp));
            }
        }
        QString msg = QStringLiteral("%1 wants to register global keyboard shortcuts.").arg(requester);
        if (!lines.isEmpty()) msg += QStringLiteral("\n") + lines.join(QStringLiteral("\n"));

        auto* dlg = ensureDialogs();
        closeAllOverlays(dlg);
        m_activePortalDialogId = reqId;
        dlg->openConfirm(
            activeScreen(),
            QStringLiteral("Allow Global Shortcuts?"),
            msg,
            QStringLiteral("Allow"),
            false,
            [this, reqId, triggers]() {
                if (m_activePortalDialogId == reqId) m_activePortalDialogId.clear();
                m_portal->sendShortcutsResult(reqId, true, triggers);
            },
            [this, reqId]() {
                if (m_activePortalDialogId == reqId) m_activePortalDialogId.clear();
                m_portal->sendShortcutsResult(reqId, false, {});
            },
            /*allowEnterConfirm=*/false);
    });
    connect(m_portal.get(), &PortalBridge::remotePromptRequested, this, [this](const QJsonObject& payload) {
        const QString reqId = payload.value(QStringLiteral("requestId")).toString();
        if (reqId.isEmpty()) return;
        QString requester = payload.value(QStringLiteral("appName")).toString().trimmed();
        if (requester.isEmpty()) requester = payload.value(QStringLiteral("appId")).toString().trimmed();
        if (requester.isEmpty()) requester = QStringLiteral("An application");
        const bool canRemember = payload.value(QStringLiteral("canRemember")).toBool();
        auto remember = std::make_shared<bool>(false);

        auto* dlg = ensureDialogs();
        closeAllOverlays(dlg);
        m_activePortalDialogId = reqId;
        dlg->openConfirm(
            activeScreen(),
            QStringLiteral("Allow Remote Control?"),
            QStringLiteral("%1 wants to control your pointer and keyboard.").arg(requester),
            QStringLiteral("Allow"),
            true,
            [this, reqId, remember]() {
                if (m_activePortalDialogId == reqId) m_activePortalDialogId.clear();
                m_portal->sendRemoteResult(reqId, true, *remember);
            },
            [this, reqId]() {
                if (m_activePortalDialogId == reqId) m_activePortalDialogId.clear();
                m_portal->sendRemoteResult(reqId, false, false);
            },
            /*allowEnterConfirm=*/false,
            canRemember ? QStringLiteral("Remember this decision") : QString(),
            [remember](bool checked) { *remember = checked; });
    });
    connect(m_portal.get(), &PortalBridge::dialogPromptRequested, this, [this](const QJsonObject& payload) {
        const QString reqId = payload.value(QStringLiteral("requestId")).toString();
        if (reqId.isEmpty()) return;
        const QString title = payload.value(QStringLiteral("title")).toString();
        QString body = payload.value(QStringLiteral("text")).toString();
        const QString hint = payload.value(QStringLiteral("hint")).toString().trimmed();
        if (!hint.isEmpty()) body += body.isEmpty() ? hint : (QStringLiteral("\n") + hint);
        QStringList buttons;
        for (const QJsonValue& v : payload.value(QStringLiteral("buttons")).toArray()) {
            if (const QString b = v.toString().trimmed(); !b.isEmpty()) buttons.push_back(b);
        }

        auto* dlg = ensureDialogs();
        closeAllOverlays(dlg);
        m_activePortalDialogId = reqId;
        dlg->openChoiceDialog(
            activeScreen(),
            title,
            body,
            buttons,
            [this, reqId](const QString& button) {
                if (m_activePortalDialogId == reqId) m_activePortalDialogId.clear();
                m_portal->sendDialogResult(reqId, button);
            });
    });
    connect(m_portal.get(), &PortalBridge::screenShareRequested, this, [this](const QJsonObject& payload) {
        const QString reqId = payload.value(QStringLiteral("requestId")).toString();
        QString requester = payload.value(QStringLiteral("appName")).toString().trimmed();
        if (requester.isEmpty()) requester = payload.value(QStringLiteral("appId")).toString().trimmed();
        auto* dlg = ensureDialogs();
        closeAllOverlays(dlg);
        m_activePortalDialogId = reqId;
        dlg->openScreenShare(
            activeScreen(),
            [this, reqId, dlg](const QString& selection) {
                if (m_activePortalDialogId == reqId) m_activePortalDialogId.clear();
                const bool accepted = !selection.isEmpty();
                const bool remember = dlg && dlg->shareAllowRestore();
                m_portal->sendScreenShareResult(reqId, accepted, selection, remember);
            },
            requester);
    });
    connect(m_portal.get(), &PortalBridge::appChooserRequested, this, [this](const QJsonObject& payload) {
        const QString reqId = payload.value(QStringLiteral("requestId")).toString();
        const QString file = payload.value(QStringLiteral("file")).toString();
        const QString mime = payload.value(QStringLiteral("mimeType")).toString();
        auto* dlg = ensureDialogs();
        closeAllOverlays(dlg);
        m_activePortalDialogId = reqId;
        dlg->openAppChooser(activeScreen(), file, mime,
                            [this, reqId](bool accepted, const QString& appId, bool remember) {
                                if (m_activePortalDialogId == reqId) m_activePortalDialogId.clear();
                                m_portal->sendAppChooserResult(reqId, accepted, appId, remember);
                            });
    });
    connect(m_portal.get(), &PortalBridge::screenshotRequested, this, [this](const QJsonObject& payload) {
        const QString reqId = payload.value(QStringLiteral("requestId")).toString();
        closeAllOverlays();
        launchCapture({QStringLiteral("--region"), QStringLiteral("--portal-screenshot"), reqId});
    });
    connect(m_portal.get(), &PortalBridge::pickColorRequested, this, [this](const QJsonObject& payload) {
        const QString reqId = payload.value(QStringLiteral("requestId")).toString();
        closeAllOverlays();
        launchCapture({QStringLiteral("--color"), QStringLiteral("--portal-color"), reqId});
    });
    connect(m_portal.get(), &PortalBridge::promptClosed, this, [this](const QString& reqId) {
        if (!reqId.isEmpty() && m_activePortalDialogId == reqId && m_dialogs && m_dialogs->isOpen()) {
            m_activePortalDialogId.clear();
            m_dialogs->closeOverlay();
        }
    });
    if (!m_portal->start()) {
        qWarning() << "[lerp-shell] PortalBridge could not listen on" << m_portal->socketPath();
    }

    connect(m_recorder.get(), &RecorderBridge::runningChanged, this, [this]() {
        m_privacy->setRecording(m_recorder->running());
    });
    m_privacy->setRecording(m_recorder->running());
    m_privacy->start();

    connect(m_panelManager.get(), &PanelManager::panelActionTriggered,
            this, &ShellApp::handlePanelAction);
    connect(m_panelManager.get(), &PanelManager::firstFrameReady, this, [this]() {
        if (m_loggedFirstFrame) return;
        m_loggedFirstFrame = true;
        qInfo().noquote() << QStringLiteral("[lerp-shell] frame-1 ready in %1 ms (%2)")
                                 .arg(m_startTimer.elapsed())
                                 .arg(formatMetrics());
        notifySystemdReady();
    });
    m_panelManager->start();

    (void)SystemdNotify::startWatchdog(this);
    const bool hasVisiblePanel = m_panelManager && m_panelManager->hasAnyVisiblePanel();
    // Notify on frame-1 when a panel is visible, with a short safety fallback so
    // headless / DPMS-off / hidden-panel sessions never hang systemd readiness.
    QTimer::singleShot(hasVisiblePanel ? 500 : 0, this, &ShellApp::notifySystemdReady);

    return true;
}

void ShellApp::syncTheme() {
    if (m_syncingTheme) return;
    const QScopedValueRollback<bool> guard(m_syncingTheme, true);

    auto& theme = lerp::kit::Theme::instance();
    const auto& bar = m_settings->bar();
    const auto& app = m_settings->appearance();
    const auto& glass = m_settings->glass();

    bool dark = bar.darkMode.get();
    QColor accent;
    if (!bar.accent.get().isEmpty()) {
        const QColor c(bar.accent.get());
        if (c.isValid()) accent = c;
    }
    QString fontFamily = bar.fontFamily.get();
    // Check both bar & appearance settings (avoid latching Theme::reduceMotion() via policy::isReduceMotion).
    bool reduceMotion = bar.reduceMotion.get() || app.reduceMotion.get();
    bool reduceTransparency = glass.reduceTransparency.get();

    if (m_plugins) {
        const plugin::ThemeTokenPatch patch = m_plugins->activeThemePatch();
        if (patch.valid) {
            if (patch.dark.has_value()) dark = *patch.dark;
            if (patch.accent.has_value() && patch.accent->isValid()) accent = *patch.accent;
            if (patch.fontFamily.has_value() && !patch.fontFamily->trimmed().isEmpty()) {
                fontFamily = patch.fontFamily->trimmed();
            }
            if (patch.reduceMotion.has_value()) reduceMotion = *patch.reduceMotion;
            if (patch.reduceTransparency.has_value()) reduceTransparency = *patch.reduceTransparency;
        }
    }

    theme.setDark(dark);
    if (accent.isValid()) theme.setAccent(accent);
    else theme.clearAccentOverride();
    if (!fontFamily.isEmpty()) theme.setFontFamily(fontFamily);
    theme.setReduceMotion(reduceMotion);
    theme.setHighContrast(bar.highContrast.get());
    theme.setReduceTransparency(reduceTransparency);

    QString iconTheme = bar.iconTheme.get().trimmed();
    if (iconTheme.isEmpty()) iconTheme = app.iconTheme.get().trimmed();
    if (!iconTheme.isEmpty()) {
        if (theme.iconTheme() != iconTheme) theme.setIconTheme(iconTheme);
        if (QIcon::themeName() != iconTheme) QIcon::setThemeName(iconTheme);
        if (m_iconCache && m_iconCache->theme() != iconTheme) m_iconCache->setTheme(iconTheme);
    }

    if (m_plugins) {
        m_plugins->notifyShellThemeChanged();
    }
}

void ShellApp::syncIdlePolicy() {
    if (!m_idle || !m_settings) return;
    const auto& pwr = m_settings->power();
    m_idle->setTimeouts({pwr.idleBlankMinutes.get(), pwr.idleLockMinutes.get(), pwr.idleSuspendMinutes.get()});
    m_idle->setInhibited(m_gaming || pwr.keepAwake.get() || (m_inhibitor && m_inhibitor->isActive()));
}

void ShellApp::syncWellbeingPolicy() {
    if (!m_wellbeing || !m_settings) return;
    const auto& sysSec = m_settings->system();
    const auto& a11y = m_settings->accessibility();
    m_wellbeing->setConfig({
        .screenTimeLimitEnabled = sysSec.screenTimeLimitEnabled.get(),
        .screenTimeLimitHours = sysSec.screenTimeLimitHours.get(),
        .screenTimeGrayscale = sysSec.screenTimeGrayscale.get(),
        .breakEyesight = sysSec.breakEyesight.get(),
        .breakMovement = sysSec.breakMovement.get(),
        .breakMovementMins = sysSec.breakMovementMins.get(),
        .breakSounds = sysSec.breakSounds.get(),
        .a11yInvertActive = a11y.invert.get(),
    });
}

void ShellApp::syncDesktopPolicy() {
    if (!m_desktopPolicy || !m_settings) return;
    const auto& sysSec = m_settings->system();
    const auto& inpSec = m_settings->input();
    m_desktopPolicy->setConfig({
        .nightSchedule = sysSec.nightSchedule.get(),
        .nightStartHour = sysSec.nightStartHour.get(),
        .nightEndHour = sysSec.nightEndHour.get(),
        .fileHistoryEnabled = sysSec.fileHistoryEnabled.get(),
        .fileHistoryDays = sysSec.fileHistoryDays.get(),
        .autoEmptyTrash = sysSec.autoEmptyTrash.get(),
        .autoDeleteTemp = sysSec.autoDeleteTemp.get(),
        .autoDeleteDays = sysSec.autoDeleteDays.get(),
        .kbSwitchPerWindow = inpSec.kbSwitchPerWindow.get(),
        .kbLayout = inpSec.kbLayout.get(),
    });
}

void ShellApp::triggerVisualAlert(QScreen* preferredScreen) {
    if (!m_osd) return;
    QRect activeWinRect;
    if (m_settings
        && m_settings->accessibility().visualAlertArea.get().trimmed().toLower() == QLatin1String("window")
        && m_hypr) {
        activeWinRect = m_hypr->queryActiveWindowRect();
    }
    m_osd->flashVisualAlert(activeScreen(preferredScreen), activeWinRect);
}

QScreen* ShellApp::activeScreen(QScreen* preferred) const {
    return sys::focusedScreen(m_hypr.get(), preferred);
}

void ShellApp::closeAllOverlays(const QObject* except) {
    auto closeIf = [except](const auto& overlay) {
        if (overlay && overlay.get() != except && overlay->isOpen()) overlay->closeOverlay();
    };
    closeIf(m_controlCenter);
    closeIf(m_notifCenter);
    closeIf(m_spotlight);
    closeIf(m_popover);
    closeIf(m_switcher);
    closeIf(m_overview);
    closeIf(m_wallpaper);
    closeIf(m_dialogs);
    if (m_plugins) m_plugins->closeAllPluginSurfaces(except);
}

ControlCenterWindow* ShellApp::ensureControlCenter() {
    if (!m_controlCenter) {
        m_controlCenter = std::make_unique<ControlCenterWindow>(m_ctx);
        connect(m_controlCenter.get(), &ControlCenterWindow::openSubPopover, this, [this](const QString& kind) {
            handleAction(QStringLiteral("popover:") + kind);
        });
    }
    return m_controlCenter.get();
}

NotificationCenterWindow* ShellApp::ensureNotifCenter() {
    if (!m_notifCenter) m_notifCenter = std::make_unique<NotificationCenterWindow>(m_ctx);
    return m_notifCenter.get();
}

SpotlightWindow* ShellApp::ensureSpotlight() {
    if (!m_spotlight) {
        m_spotlight = std::make_unique<SpotlightWindow>(m_ctx);
        connect(m_spotlight.get(), &SpotlightWindow::actionTriggered, this, [this](const QString& act) {
            handleAction(act);
        });
    }
    return m_spotlight.get();
}

BarPopoverWindow* ShellApp::ensurePopover() {
    if (!m_popover) {
        m_popover = std::make_unique<BarPopoverWindow>(m_ctx);
        connect(m_popover.get(), &BarPopoverWindow::actionTriggered, this, [this](const QString& act) {
            handleAction(act);
        });
    }
    return m_popover.get();
}

SwitcherWindow* ShellApp::ensureSwitcher() {
    if (!m_switcher) m_switcher = std::make_unique<SwitcherWindow>(m_ctx);
    return m_switcher.get();
}

OverviewWindow* ShellApp::ensureOverview() {
    if (!m_overview) m_overview = std::make_unique<OverviewWindow>(m_ctx);
    return m_overview.get();
}

WallpaperWindow* ShellApp::ensureWallpaper() {
    if (!m_wallpaper) m_wallpaper = std::make_unique<WallpaperWindow>(m_ctx);
    return m_wallpaper.get();
}

SystemDialogWindow* ShellApp::ensureDialogs() {
    if (!m_dialogs) m_dialogs = std::make_unique<SystemDialogWindow>(m_ctx);
    return m_dialogs.get();
}

void ShellApp::launchCapture(const QStringList& args) {
    m_actions->runDetachedTool(QStringLiteral("lerp-capture"), args);
}

void ShellApp::handleGlobalShortcut(const QString& appId, const QString& id, bool pressed) {
    if (appId == QLatin1String("lerp-gs")) {
        if (!m_portal) return;
        for (const ShortcutBinding& b : m_portal->activeBindings()) {
            if (b.key == id) {
                m_portal->sendEvent(b.appId, b.shortcutId, pressed);
                break;
            }
        }
        return;
    }
    if (appId != QLatin1String("lerp")) return;

    if (id == QLatin1String("switcher-commit")) {
        if (!pressed && m_switcher && m_switcher->isOpen()) m_switcher->commitSelection();
        return;
    }
    if (!pressed) return;

    if (const auto action = m_actionRegistry.actionForShortcut(id)) {
        (void)handleAction(*action);
        return;
    }

    if (id == QLatin1String("apps-grid-close")) {
        if (m_spotlight) m_spotlight->closeOverlay();
    } else if (id == QLatin1String("overview-close")) {
        if (m_overview) m_overview->closeOverlay();
    } else if (id == QLatin1String("settings")) {
        m_actions->runDetachedTool(QStringLiteral("lerp-settings"));
    } else if (id == QLatin1String("bar-toggle")) {
        if (m_panelManager) m_panelManager->togglePrimaryBar();
    } else if (id == QLatin1String("switcher-next") || id == QLatin1String("switcher-prev")) {
        auto* sw = ensureSwitcher();
        closeAllOverlays(sw);
        sw->openOrStep(activeScreen(), id == QLatin1String("switcher-prev") ? -1 : 1);
    } else if (id == QLatin1String("switcher-commit-now")) {
        if (m_switcher && m_switcher->isOpen()) m_switcher->commitSelection();
    } else if (id == QLatin1String("switcher-cancel")) {
        if (m_switcher && m_switcher->isOpen()) m_switcher->closeOverlay();
    } else if (id == QLatin1String("gesture-volume-up")) {
        adjustHardwareVolume(0.02);
    } else if (id == QLatin1String("gesture-volume-down")) {
        adjustHardwareVolume(-0.02);
    } else if (id == QLatin1String("hardware-volume-up")) {
        adjustHardwareVolume(0.05);
    } else if (id == QLatin1String("hardware-volume-down")) {
        adjustHardwareVolume(-0.05);
    } else if (id == QLatin1String("hardware-mute")) {
        toggleHardwareMute();
    } else if (id == QLatin1String("hardware-mic-mute")) {
        toggleHardwareMicMute();
    } else if (id == QLatin1String("hardware-brightness-up")) {
        adjustHardwareBrightness(0.05);
    } else if (id == QLatin1String("hardware-brightness-down")) {
        adjustHardwareBrightness(-0.05);
    } else if (id == QLatin1String("hardware-keyboard-up")) {
        adjustKeyboardBacklight(0.10);
    } else if (id == QLatin1String("hardware-keyboard-down")) {
        adjustKeyboardBacklight(-0.10);
    }
}

void ShellApp::querySinkVolumeOsd(bool zeroWhenMuted) {
    if (!m_sinkProc) return;
    m_sinkProc->run(
        QStringLiteral("wpctl"),
        {QStringLiteral("get-volume"), QStringLiteral("@DEFAULT_AUDIO_SINK@")},
        [this, zeroWhenMuted](int code, const QByteArray& stdoutData) {
            if (code == 0) {
                const QString out = QString::fromUtf8(stdoutData).trimmed();
                static const QRegularExpression re(QStringLiteral(R"(Volume:\s*([0-9.]+))"));
                const auto m = re.match(out);
                if (m.hasMatch() || zeroWhenMuted) {
                    const double maxVol = policy::maxSinkVolume(m_ctx);
                    const double v = m.hasMatch()
                        ? std::clamp(m.captured(1).toDouble(), 0.0, maxVol)
                        : 0.0;
                    const bool muted = out.contains(QLatin1String("MUTED"));
                    showOsd(QStringLiteral("volume"), (zeroWhenMuted && muted) ? 0.0 : v, muted);
                }
            }
            if (m_audio) m_audio->refreshSoundInfo();
        });
}

void ShellApp::clampSinkVolumeIfOveramplified() {
    if (!m_sinkProc) return;
    m_sinkProc->run(
        QStringLiteral("wpctl"),
        {QStringLiteral("get-volume"), QStringLiteral("@DEFAULT_AUDIO_SINK@")},
        [this](int code, const QByteArray& stdoutData) {
            if (code != 0 || policy::maxSinkVolume(m_ctx) > 1.0) return;
            const QString out = QString::fromUtf8(stdoutData).trimmed();
            static const QRegularExpression re(QStringLiteral(R"(Volume:\s*([0-9.]+))"));
            const auto m = re.match(out);
            if (!m.hasMatch()) return;
            const double vol = m.captured(1).toDouble();
            if (vol <= 1.0 || !m_sinkProc) return;
            m_sinkProc->run(
                QStringLiteral("wpctl"),
                {QStringLiteral("set-volume"), QStringLiteral("-l"), QStringLiteral("1"),
                 QStringLiteral("@DEFAULT_AUDIO_SINK@"), QStringLiteral("1.0")},
                [this](int, const QByteArray&) {
                    if (m_audio) m_audio->refreshSoundInfo();
                });
        });
}

void ShellApp::enqueueAudioCmd(const QStringList& args, std::function<void()> onDone) {
    if (m_audioCmdQueue.size() >= 16) return;
    m_audioCmdQueue.push_back({args, std::move(onDone)});
    if (!m_audioCmdRunning) drainAudioCmdQueue();
}

void ShellApp::drainAudioCmdQueue() {
    if (m_audioCmdRunning || m_audioCmdQueue.isEmpty()) return;
    m_audioCmdRunning = true;
    QueuedAudioCmd next = m_audioCmdQueue.takeFirst();
    auto* proc = new QProcess(this);
    auto* deadline = new QTimer(proc);
    deadline->setSingleShot(true);
    auto done = std::make_shared<bool>(false);
    auto finish = [this, proc, deadline, done, cb = std::move(next.onDone)]() mutable {
        if (*done) return;
        *done = true;
        deadline->stop();
        if (proc->state() != QProcess::NotRunning) proc->kill();
        proc->deleteLater();
        m_audioCmdRunning = false;
        if (cb) cb();
        drainAudioCmdQueue();
    };
    connect(deadline, &QTimer::timeout, this, [finish]() mutable { finish(); });
    connect(proc, &QProcess::finished, this, [finish](int, QProcess::ExitStatus) mutable { finish(); });
    connect(proc, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError err) mutable {
        if (err == QProcess::FailedToStart) finish();
    });
    deadline->start(4000);
    proc->start(QStringLiteral("wpctl"), next.args);
}

void ShellApp::adjustHardwareVolume(double delta) {
    const int pct = std::max(1, static_cast<int>(std::lround(std::abs(delta) * 100.0)));
    const QString arg = delta >= 0.0 ? QStringLiteral("%1%+").arg(pct) : QStringLiteral("%1%-").arg(pct);
    const QString limit = policy::maxSinkVolume(m_ctx) > 1.0
        ? QStringLiteral("1.5")
        : QStringLiteral("1");
    enqueueAudioCmd(
        {QStringLiteral("set-volume"), QStringLiteral("-l"), limit,
         QStringLiteral("@DEFAULT_AUDIO_SINK@"), arg},
        [this]() { querySinkVolumeOsd(false); });
}

void ShellApp::toggleHardwareMute() {
    enqueueAudioCmd(
        {QStringLiteral("set-mute"), QStringLiteral("@DEFAULT_AUDIO_SINK@"), QStringLiteral("toggle")},
        [this]() { querySinkVolumeOsd(true); });
}

void ShellApp::toggleHardwareMicMute() {
    enqueueAudioCmd(
        {QStringLiteral("set-mute"), QStringLiteral("@DEFAULT_AUDIO_SOURCE@"), QStringLiteral("toggle")},
        [this]() {
            if (!m_sourceProc) return;
            m_sourceProc->run(
                QStringLiteral("wpctl"),
                {QStringLiteral("get-volume"), QStringLiteral("@DEFAULT_AUDIO_SOURCE@")},
                [this](int code, const QByteArray& stdoutData) {
                    if (code == 0) {
                        const QString out = QString::fromUtf8(stdoutData).trimmed();
                        const bool muted = out.contains(QLatin1String("MUTED"));
                        showOsd(QStringLiteral("mic"), muted ? 0.0 : 1.0, muted);
                    }
                });
        });
}

void ShellApp::adjustHardwareBrightness(double delta) {
    if (m_brightness && m_brightness->available()) {
        const double next = std::clamp(m_brightness->value() + delta, 0.05, 1.0);
        const int targetPct = static_cast<int>(std::lround(next * 100.0));
        if (targetPct == m_brightness->percent()) {
            showOsd(QStringLiteral("brightness"), m_brightness->value(), false);
            return;
        }
        m_brightness->setBrightness(targetPct);
        return;
    }
    const int step = std::max(1, static_cast<int>(std::lround(std::abs(delta) * 100.0)));
    m_actions->runDetachedTool(
        QStringLiteral("ddcutil"),
        {QStringLiteral("setvcp"), QStringLiteral("10"), delta >= 0.0 ? QStringLiteral("+") : QStringLiteral("-"),
         QString::number(step)});
}

void ShellApp::adjustKeyboardBacklight(double delta) {
    if (m_brightness) {
        const QVariantMap st = m_brightness->kbdBacklightStatus();
        if (st.value(QStringLiteral("available")).toBool()) {
            const int cur = st.value(QStringLiteral("percent")).toInt();
            const int next = std::clamp(cur + static_cast<int>(std::lround(delta * 100.0)), 0, 100);
            m_brightness->setKbdBacklight(next);
            showOsd(QStringLiteral("keyboard"), static_cast<double>(next) / 100.0, false);
            return;
        }
    }
    const int step = std::max(1, static_cast<int>(std::lround(std::abs(delta) * 100.0)));
    const QString arg = delta >= 0.0 ? QStringLiteral("%1%+").arg(step) : QStringLiteral("%1%-").arg(step);
    m_actions->runDetachedTool(
        QStringLiteral("brightnessctl"),
        {QStringLiteral("-q"), QStringLiteral("-d"), QStringLiteral("*kbd_backlight*"), QStringLiteral("set"), arg});
}

std::expected<QString, QString> ShellApp::toggleRecording() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now < m_recordGuardUntilMs) {
        return std::unexpected(QStringLiteral("recording toggle rate-limited"));
    }
    m_recordGuardUntilMs = now + 1500;
    if (!m_recorder) {
        return std::unexpected(QStringLiteral("screen recorder unavailable"));
    }

    if (m_recorder->running()) {
        m_recorder->stopRecording();
        return QStringLiteral("stopped");
    }

    const auto* sysSec = m_settings ? &m_settings->system() : nullptr;
    const bool audio = sysSec ? sysSec->recordAudio.get() : false;
    const bool allOutputs = sysSec ? sysSec->recordAllOutputs.get() : false;
    QString dir = sysSec ? sysSec->recordDir.get().trimmed() : QString();
    if (dir.isEmpty()) {
        dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/Videos");
    } else {
        dir = sys::expandHomePath(dir);
    }
    QDir().mkpath(dir);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"));
    const QString target = dir + QStringLiteral("/Recording-%1.mp4").arg(stamp);

    QStringList outputs;
    if (m_hypr) {
        if (allOutputs) {
            for (const MonitorState& m : m_hypr->monitors()) {
                if (!m.name.isEmpty()) outputs.push_back(m.name);
            }
        } else if (const MonitorState* m = m_hypr->focusedMonitor(); m && !m->name.isEmpty()) {
            outputs.push_back(m->name);
        }
    }
    if (outputs.isEmpty()) {
        if (QScreen* s = activeScreen()) outputs.push_back(s->name());
    }
    if (!m_recorder->startRecording(target, outputs, audio, allOutputs)) {
        m_recordGuardUntilMs = 0;
        return std::unexpected(QStringLiteral("failed to start screen recording"));
    }
    return QStringLiteral("recording");
}

void ShellApp::registerActions() {
    auto toggleOverlay = [this](auto* overlay, QScreen* scr) {
        if (overlay->isOpen()) {
            overlay->closeOverlay();
            return;
        }
        closeAllOverlays(overlay);
        overlay->openOn(scr);
    };
    auto openSpotlight = [this](const QString& mode, QScreen* scr) {
        if (m_settings && !m_settings->spotlight().spotlightEnabled.get()) {
            if (m_spotlight && m_spotlight->isOpen()) m_spotlight->closeOverlay();
            return;
        }
        auto* sp = ensureSpotlight();
        if (sp->isOpen() && mode.isEmpty()) {
            sp->closeOverlay();
            return;
        }
        closeAllOverlays(sp);
        sp->openOn(scr, mode);
    };

    m_actionRegistry.registerAction(QStringLiteral("controlcenter"),
        [this, toggleOverlay](QScreen* scr) { toggleOverlay(ensureControlCenter(), scr); },
        {QStringLiteral("cc")});
    m_actionRegistry.registerAction(QStringLiteral("notifications"),
        [this, toggleOverlay](QScreen* scr) { toggleOverlay(ensureNotifCenter(), scr); },
        {QStringLiteral("notif")});
    m_actionRegistry.registerAction(QStringLiteral("spotlight"),
        [openSpotlight](QScreen* scr) { openSpotlight(QString(), scr); });
    m_actionRegistry.registerPrefix(QStringLiteral("spotlight:"), openSpotlight);
    m_actionRegistry.registerPrefix(QStringLiteral("popover:"), [this](const QString& kind, QScreen* scr) {
        PanelEdge fallbackEdge = PanelEdge::Top;
        if (m_panelManager) {
            for (const auto& p : m_panelManager->store().layout().panels) {
                if (p.enabled && !p.usesMagnifiedDock()) {
                    fallbackEdge = p.edge;
                    break;
                }
            }
        }
        handlePanelAction(QStringLiteral("popover:") + kind, scr, QPoint(-1, -1), fallbackEdge);
    });
    m_actionRegistry.registerAction(QStringLiteral("overview"),
        [this, toggleOverlay](QScreen* scr) { toggleOverlay(ensureOverview(), scr); });
    m_actionRegistry.registerAction(QStringLiteral("wallpaper"),
        [this, toggleOverlay](QScreen* scr) { toggleOverlay(ensureWallpaper(), scr); });
    m_actionRegistry.registerAction(QStringLiteral("forcequit"), [this](QScreen* scr) {
        auto* dlg = ensureDialogs();
        closeAllOverlays(dlg);
        dlg->openForceQuit(scr);
    });
    m_actionRegistry.registerAction(QStringLiteral("screenshot"), [this](QScreen*) {
        closeAllOverlays();
        launchCapture({QStringLiteral("--region")});
    }, {QStringLiteral("screenshot_selection")});
    m_actionRegistry.registerAction(QStringLiteral("record"), [this](QScreen*) {
        if (const auto res = toggleRecording(); !res.has_value()) {
            qWarning() << "[shell] record action ignored:" << res.error();
        }
    });
    m_actionRegistry.registerAction(QStringLiteral("media-play-pause"), [this](QScreen*) {
        if (m_mpris) m_mpris->playPause();
    });
    m_actionRegistry.registerAction(QStringLiteral("media-pause"), [this](QScreen*) {
        if (m_mpris && m_mpris->isPlaying()) m_mpris->playPause();
    });
    m_actionRegistry.registerAction(QStringLiteral("media-next"), [this](QScreen*) {
        if (m_mpris) m_mpris->next();
    });
    m_actionRegistry.registerAction(QStringLiteral("media-previous"), [this](QScreen*) {
        if (m_mpris) m_mpris->previous();
    });
    m_actionRegistry.registerAction(QStringLiteral("hardware-power-button"), [this](QScreen*) {
        if (!m_actions) return;
        const QString mode = m_settings
            ? m_settings->system().powerButtonAction.get().trimmed().toLower()
            : QStringLiteral("suspend");
        if (mode == QLatin1String("suspend")) {
            m_actions->runSessionAction(QStringLiteral("suspend"));
        } else if (mode == QLatin1String("poweroff") || mode == QLatin1String("shutdown")) {
            m_actions->runSessionAction(QStringLiteral("poweroff"));
        }
    }, {QStringLiteral("power-button")});
    m_actionRegistry.registerAction(QStringLiteral("visual-alert"), [this](QScreen* scr) {
        triggerVisualAlert(scr);
    });
    m_actionRegistry.registerPrefix(QStringLiteral("confirm:"), [this](const QString& kind, QScreen* scr) {
        auto* dlg = ensureDialogs();
        closeAllOverlays(dlg);
        const auto onConfirm = [this, kind]() { m_actions->runSessionAction(kind); };
        if (kind == QLatin1String("restart")) {
            dlg->openConfirm(scr, QStringLiteral("Restart PC?"), QStringLiteral("Unsaved work in open apps may be lost."),
                             QStringLiteral("Restart"), true, onConfirm);
        } else if (kind == QLatin1String("shutdown")) {
            dlg->openConfirm(scr, QStringLiteral("Shut Down PC?"), QStringLiteral("All applications will be closed."),
                             QStringLiteral("Shut Down"), true, onConfirm);
        } else if (kind == QLatin1String("logout")) {
            dlg->openConfirm(scr, QStringLiteral("Log Out?"), QStringLiteral("Your current desktop session will end."),
                             QStringLiteral("Log Out"), true, onConfirm);
        }
    });

    // Global shortcut bindings mapped directly into the same action registry.
    m_actionRegistry.bindShortcut(QStringLiteral("spotlight"), QStringLiteral("spotlight"));
    m_actionRegistry.bindShortcut(QStringLiteral("apps-grid"), QStringLiteral("spotlight:apps"));
    m_actionRegistry.bindShortcut(QStringLiteral("notifications-toggle"), QStringLiteral("notif"));
    m_actionRegistry.bindShortcut(QStringLiteral("mission-control"), QStringLiteral("overview"));
    m_actionRegistry.bindShortcut(QStringLiteral("app-expose"), QStringLiteral("overview"));
    m_actionRegistry.bindShortcut(QStringLiteral("clipboard"), QStringLiteral("spotlight:clipboard"));
    m_actionRegistry.bindShortcut(QStringLiteral("emoji"), QStringLiteral("spotlight:emoji"));
    m_actionRegistry.bindShortcut(QStringLiteral("wallpapers"), QStringLiteral("wallpaper"));
    m_actionRegistry.bindShortcut(QStringLiteral("force-quit"), QStringLiteral("forcequit"));
    m_actionRegistry.bindShortcut(QStringLiteral("screenshot-region"), QStringLiteral("screenshot"));
    m_actionRegistry.bindShortcut(QStringLiteral("media-play-pause"), QStringLiteral("media-play-pause"));
    m_actionRegistry.bindShortcut(QStringLiteral("media-pause"), QStringLiteral("media-pause"));
    m_actionRegistry.bindShortcut(QStringLiteral("media-next"), QStringLiteral("media-next"));
    m_actionRegistry.bindShortcut(QStringLiteral("media-previous"), QStringLiteral("media-previous"));
    m_actionRegistry.bindShortcut(QStringLiteral("hardware-power-button"), QStringLiteral("hardware-power-button"));
    m_actionRegistry.bindShortcut(QStringLiteral("power-button"), QStringLiteral("power-button"));
}

bool ShellApp::handleAction(const QString& action, QScreen* preferredScreen) {
    QScreen* scr = activeScreen(preferredScreen);
    if (m_actionRegistry.dispatch(action, scr)) return true;
    qWarning() << "[shell] unknown action:" << action;
    return false;
}

void ShellApp::handlePanelAction(const QString& action,
                                 QScreen* screen,
                                 const QPoint& anchorLocal,
                                 PanelEdge edge) {
    if (action.startsWith(QLatin1String("popover:"))) {
        const PopoverKind k = popoverKindFromString(action.section(u':', 1));
        if (k == PopoverKind::None) return;
        auto* pop = ensurePopover();
        if (pop->isOpen() && pop->currentKind() == k) {
            pop->closeOverlay();
            return;
        }
        closeAllOverlays(pop);
        pop->open(k, activeScreen(screen), anchorLocal, edge);
        return;
    }
    handleAction(action, screen);
}

void ShellApp::promptWifiPassword(QScreen* preferredScreen, const QString& ssid) {
    if (ssid.isEmpty() || !m_network) return;
    closeAllOverlays(m_dialogs.get());
    m_wifiPromptSsid = ssid;

    SecretPromptSpec spec;
    spec.icon = lerp::kit::IconId::Wifi;
    spec.title = QStringLiteral("Join Wi-Fi Network");
    spec.subtitle = ssid;
    spec.placeholder = QStringLiteral("Enter Wi-Fi password...");
    spec.actionLabel = QStringLiteral("Connect");
    spec.busyLabel = QStringLiteral("Connecting\u2026");
    spec.passwordMode = true;
    spec.onSubmit = [this, ssid](QString password) {
        if (!m_network) {
            sys::scrubSecret(password);
            if (m_dialogs) m_dialogs->showSecretPromptError(QStringLiteral("Network service unavailable."));
            return;
        }
        m_network->connectWifi(ssid, password);
        sys::scrubSecret(password);
    };
    spec.onCancel = [this, ssid]() {
        if (m_wifiPromptSsid == ssid) m_wifiPromptSsid.clear();
    };
    ensureDialogs()->openSecretPrompt(activeScreen(preferredScreen), spec);
}

void ShellApp::notifySystemdReady() {
    if (m_notifiedReady) return;
    m_notifiedReady = true;
    (void)SystemdNotify::notifyReady();
}

void ShellApp::setGaming(bool active) {
    if (m_gaming == active) return;
    m_gaming = active;
    syncIdlePolicy();
    if (m_panelManager) m_panelManager->setGaming(active);
    lerp::kit::scheduleMemoryTrim(policy::kMemoryTrimDelayMs);
}

void ShellApp::showOsd(const QString& kind, double value, bool muted) {
    if (m_osd) m_osd->showOsd(kind, value, muted);
}

void ShellApp::showPluginOsd(const QString& icon, const QString& label, double value) {
    if (m_osd) m_osd->showPluginOsd(icon, label, value);
}

QString ShellApp::formatMetrics() const {
    const auto m = lerp::kit::collectRenderLoopMetrics();
    const qint64 rss = readProcStatusKiB("VmRSS:");
    const qint64 anon = readProcStatusKiB("RssAnon:");
    const qint64 file = readProcStatusKiB("RssFile:");
    return QStringLiteral("windows=%1 visible=%2 items=%3 rssKB=%4 anonKB=%5 fileKB=%6")
        .arg(m.windowCount)
        .arg(m.visibleWindowCount)
        .arg(m.totalQuickItems)
        .arg(rss)
        .arg(anon)
        .arg(file);
}

} // namespace lerp::shell

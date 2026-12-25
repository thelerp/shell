#include "panels/PanelConfig.hpp"
#include "panels/PanelLayoutStore.hpp"
#include "platform/HyprClient.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace lerp::shell;

class PanelLayoutTest final : public QObject {
    Q_OBJECT

private slots:
    void roundTripPanelConfig() {
        PanelConfig cfg;
        cfg.id = QStringLiteral("taskbar");
        cfg.edge = PanelEdge::Bottom;
        cfg.lengthMode = PanelLengthMode::Fill;
        cfg.alignment = PanelAlignment::Center;
        cfg.thicknessPx = 46;
        cfg.floating = true;
        cfg.edgeMarginPx = 8;
        cfg.cornerRadiusPx = 14;
        cfg.visibility = PanelVisibility::DodgeWindows;
        cfg.opacityMode = PanelOpacityMode::Transparent;
        cfg.keepStyleOnMaximize = false;
        cfg.exclusiveZone = true; // Should normalize to false when DodgeWindows
        cfg.output = {OutputTargetKind::Index, 1, {}};
        cfg.start = {{QStringLiteral("builtin.launcher-button"), {}}};
        cfg.center = {{QStringLiteral("builtin.taskbar-apps"), {{QStringLiteral("showTitles"), true}}}};
        cfg.end = {{QStringLiteral("builtin.clock"), {}}};

        const PanelConfig parsed = panelConfigFromJson(toJson(cfg));
        QCOMPARE(parsed.id, QStringLiteral("taskbar"));
        QCOMPARE(parsed.edge, PanelEdge::Bottom);
        QCOMPARE(parsed.lengthMode, PanelLengthMode::Fill);
        QCOMPARE(parsed.thicknessPx, 46);
        QCOMPARE(parsed.floating, true);
        QCOMPARE(parsed.edgeMarginPx, 8);
        QCOMPARE(parsed.visibility, PanelVisibility::DodgeWindows);
        QCOMPARE(parsed.opacityMode, PanelOpacityMode::Transparent);
        QCOMPARE(parsed.exclusiveZone, true);
        QVERIFY(!parsed.reservesExclusiveZone()); // DodgeWindows does not reserve, without wiping the flag
        QCOMPARE(parsed.keepStyleOnMaximize, false);
        QCOMPARE(parsed.output.kind, OutputTargetKind::Index);
        QCOMPARE(parsed.output.index, 1);
        QCOMPARE(parsed.center.size(), 1);
        QCOMPARE(parsed.center[0].config.value(QStringLiteral("showTitles")).toBool(), true);
    }

    void multiPanelExclusiveZoneArbitration() {
        PanelConfig thinTop;
        thinTop.id = QStringLiteral("thin-top");
        thinTop.edge = PanelEdge::Top;
        thinTop.thicknessPx = 24;
        thinTop.visibility = PanelVisibility::AlwaysVisible;
        thinTop.exclusiveZone = true;

        PanelConfig thickTop;
        thickTop.id = QStringLiteral("thick-top");
        thickTop.edge = PanelEdge::Top;
        thickTop.thicknessPx = 36;
        thickTop.visibility = PanelVisibility::AlwaysVisible;
        thickTop.exclusiveZone = true;

        PanelConfig bottomBar;
        bottomBar.id = QStringLiteral("bottom-bar");
        bottomBar.edge = PanelEdge::Bottom;
        bottomBar.thicknessPx = 46;
        bottomBar.visibility = PanelVisibility::AlwaysVisible;
        bottomBar.exclusiveZone = true;

        // Hyprlerp stacks multiple same-edge positive exclusive-zone surfaces natively.
        QVERIFY(thinTop.reservesExclusiveZone());
        QVERIFY(thickTop.reservesExclusiveZone());
        QVERIFY(bottomBar.reservesExclusiveZone());

        // Dock icon <-> thickness conversion round-trips losslessly.
        for (int iconPx : {24, 48, 52, 56, 96}) {
            QCOMPARE(dockIconPxForThickness(dockThicknessForIconPx(iconPx)), iconPx);
        }

        PanelConfig floatingDock;
        floatingDock.id = QStringLiteral("dock");
        floatingDock.lengthMode = PanelLengthMode::FitContent;
        floatingDock.floating = true;
        QVERIFY(panelPriorityHigher(thickTop, floatingDock));
        QVERIFY(!panelPriorityHigher(floatingDock, thickTop));
    }

    void presetStoreApplyAndExport() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString layoutFile = tmp.filePath(QStringLiteral("shell-layout.json"));
        const QString userDir = tmp.filePath(QStringLiteral("presets"));
        QVERIFY(QDir().mkpath(userDir));

        // Write a custom user preset (verifies arbitrary bottom-taskbar + centered-anchor schema).
        ShellLayoutConfig customLayout;
        customLayout.presetId = QStringLiteral("custom-taskbar");
        PanelConfig bar;
        bar.id = QStringLiteral("taskbar");
        bar.edge = PanelEdge::Bottom;
        bar.thicknessPx = 46;
        bar.start = {{QStringLiteral("builtin.launcher-button"), {}}};
        bar.center = {{QStringLiteral("builtin.taskbar-apps"), {}}};
        bar.end = {{QStringLiteral("builtin.clock"), {}}};
        customLayout.panels.push_back(bar);
        customLayout.overlays.launcherAnchor = OverlayAnchor::BottomCenter;
        customLayout.overlays.controlCenterAnchor = OverlayAnchor::BottomEnd;
        customLayout.overlays.notificationsAnchor = OverlayAnchor::TopCenter;

        ShellPreset preset;
        preset.id = QStringLiteral("custom-taskbar");
        preset.name = QStringLiteral("Custom Taskbar");
        preset.layout = customLayout;
        QFile presetFile(QDir(userDir).filePath(QStringLiteral("custom-taskbar.json")));
        QVERIFY(presetFile.open(QIODevice::WriteOnly));
        presetFile.write(QJsonDocument(toJson(preset)).toJson(QJsonDocument::Indented));
        presetFile.close();

        PanelLayoutStore store;
        store.setPaths(layoutFile, {}, userDir);
        QVERIFY(store.load());
        QCOMPARE(store.layout().presetId, QStringLiteral("lerp"));
        QCOMPARE(store.layout().panels.size(), 2);
        QVERIFY(store.layout().panels[1].usesMagnifiedDock());

        const auto applied = store.applyPreset(u"custom-taskbar");
        QVERIFY(applied.has_value());
        QCOMPARE(store.layout().presetId, QStringLiteral("custom-taskbar"));
        QCOMPARE(store.layout().panels.size(), 1);
        QCOMPARE(store.layout().panels[0].edge, PanelEdge::Bottom);
        QCOMPARE(store.layout().overlays.launcherAnchor, OverlayAnchor::BottomCenter);
        QCOMPARE(store.layout().overlays.controlCenterAnchor, OverlayAnchor::BottomEnd);
        QCOMPARE(store.layout().overlays.notificationsAnchor, OverlayAnchor::TopCenter);
        QVERIFY(QFile::exists(layoutFile));

        const auto exported = store.exportCurrentAsPreset(QStringLiteral("my-win"), QStringLiteral("My Windows"));
        QVERIFY(exported.has_value());
        QVERIFY(QFile::exists(*exported));

        const auto found = store.findPreset(u"my-win");
        QVERIFY(found.has_value());
        QCOMPARE(found->name, QStringLiteral("My Windows"));
        QVERIFY(found->userDefined);
    }

    void hyprClientTracksMaximizedState() {
        HyprClient hypr;
        QJsonArray monitors;
        QJsonObject mon;
        mon.insert(QStringLiteral("id"), 0);
        mon.insert(QStringLiteral("name"), QStringLiteral("DP-1"));
        mon.insert(QStringLiteral("width"), 1920);
        mon.insert(QStringLiteral("height"), 1080);
        QJsonObject ws;
        ws.insert(QStringLiteral("id"), 1);
        mon.insert(QStringLiteral("activeWorkspace"), ws);
        monitors.push_back(mon);

        QJsonArray workspaces;
        QJsonObject wso;
        wso.insert(QStringLiteral("id"), 1);
        wso.insert(QStringLiteral("hasfullscreen"), true); // Real Hyprlerp sets this for maximized tiled windows
        workspaces.push_back(wso);

        QJsonArray clients;
        QJsonObject c;
        c.insert(QStringLiteral("address"), QStringLiteral("0x1234"));
        c.insert(QStringLiteral("class"), QStringLiteral("firefox"));
        c.insert(QStringLiteral("monitor"), 0);
        c.insert(QStringLiteral("workspace"), ws);
        c.insert(QStringLiteral("fullscreen"), 1); // Hyprland maximized mode
        clients.push_back(c);

        hypr.hydrateFromJson(monitors, workspaces, clients);
        QCOMPARE(hypr.monitors().size(), 1);
        QVERIFY(hypr.monitors()[0].activeWorkspaceHasMaximized);
        QVERIFY(!hypr.monitors()[0].activeWorkspaceHasFullscreen);
        QCOMPARE(hypr.windows().size(), 1);
        QVERIFY(hypr.windows()[0].maximized);
        QVERIFY(!hypr.windows()[0].fullscreen);
    }

    void strictLayoutValidationRejectsInvalidAndAllowsExplicitEmpty() {
        QVERIFY(!parseShellLayoutConfigStrict(QJsonObject{}).has_value());
        QVERIFY(!parseShellLayoutConfigStrict(QJsonObject{{QStringLiteral("panels"), QStringLiteral("bad")}}).has_value());
        QVERIFY(!parseShellLayoutConfigStrict(QJsonObject{
            {QStringLiteral("panels"), QJsonArray{QJsonObject{{QStringLiteral("edge"), QStringLiteral("top")}}}}
        }).has_value());

        const auto emptyOk = parseShellLayoutConfigStrict(QJsonObject{
            {QStringLiteral("panels"), QJsonArray{}}
        });
        QVERIFY(emptyOk.has_value());
        QVERIFY(emptyOk->panels.isEmpty());

        // Reject invalid module entries, unknown enums, duplicate IDs, and unnamed output='name'.
        QVERIFY(!parsePanelConfigStrict(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("bad-mod")},
            {QStringLiteral("start"), QJsonArray{123}},
        }).has_value());
        QVERIFY(!parsePanelConfigStrict(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("bad-out")},
            {QStringLiteral("output"), QStringLiteral("name")},
        }).has_value());
        QVERIFY(!parseShellLayoutConfigStrict(QJsonObject{
            {QStringLiteral("panels"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("dup")}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("dup")}},
            }},
        }).has_value());
    }

    void magnifiedDockPreservesSiblingModules() {
        PanelConfig dock;
        dock.id = QStringLiteral("dock");
        dock.edge = PanelEdge::Bottom;
        dock.start.push_back(PanelModuleConfig{.id = QStringLiteral("builtin.clock"), .config = {}});
        dock.center.push_back(PanelModuleConfig{.id = QStringLiteral("builtin.dock-apps"), .config = {}});
        dock.end.push_back(PanelModuleConfig{.id = QStringLiteral("builtin.tray"), .config = {}});
        dock.normalize();
        QVERIFY(dock.usesMagnifiedDock());
        QCOMPARE(dock.start.size(), 1);
        QCOMPARE(dock.center.size(), 1);
        QCOMPARE(dock.end.size(), 1);
        QCOMPARE(dock.center[0].id, QStringLiteral("builtin.dock-apps"));
    }
};

QTEST_MAIN(PanelLayoutTest)
#include "tst_panel_layout.moc"

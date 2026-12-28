#include "plugins/PluginApi.hpp"
#include "plugins/PluginRegistry.hpp"
#include "plugins/PluginTypes.hpp"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <limits>

using namespace lerp::shell::plugin;
using namespace Qt::StringLiterals;

namespace {

QJsonObject makeValidManifestJson(const QString& id = QStringLiteral("org.example.demo"),
                                  const QStringList& kinds = {QStringLiteral("bar-widget")},
                                  const QJsonObject& entryPoints = QJsonObject{
                                      {QStringLiteral("barWidget"), QStringLiteral("libdemo.so")}}) {
    QJsonArray kindsArr;
    for (const QString& k : kinds) kindsArr.append(k);
    return QJsonObject{
        {QStringLiteral("schemaVersion"), 1},
        {QStringLiteral("apiVersion"), 1},
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), QStringLiteral("Demo Plugin")},
        {QStringLiteral("version"), QStringLiteral("1.2.3")},
        {QStringLiteral("kinds"), kindsArr},
        {QStringLiteral("entryPoints"), entryPoints},
    };
}

QVariantMap makeScannedRow(const QString& dir,
                           const QJsonObject& manifest,
                           bool builtin = false,
                           const QString& scanError = {}) {
    QVariantMap row{
        {QStringLiteral("dir"), dir},
        {QStringLiteral("builtin"), builtin},
    };
    if (!scanError.isEmpty()) {
        row.insert(QStringLiteral("error"), scanError);
    } else {
        row.insert(QStringLiteral("manifest"), manifest.toVariantMap());
    }
    return row;
}

class MockPluginContext final : public StubPluginContext {
public:
    explicit MockPluginContext(const QString& id) {
        m_id = m_manifest.id = id;
    }

    void notifyChanged(std::uint32_t mask) override { lastChangeMask |= mask; }

    std::uint32_t lastChangeMask = 0;
};

} // namespace

class TstPluginRegistry final : public QObject {
    Q_OBJECT

private slots:
    void kindCapabilityIpcSectionAndPathHelpers() {
        const QVector<PluginKind> allKinds = {
            PluginKind::BarWidget,
            PluginKind::Panel,
            PluginKind::Overlay,
            PluginKind::Menu,
            PluginKind::Service,
            PluginKind::DockItem,
            PluginKind::DesktopWidget,
            PluginKind::ControlTile,
            PluginKind::SearchProvider,
            PluginKind::SettingsPage,
            PluginKind::Command,
            PluginKind::Ipc,
            PluginKind::Theme,
        };
        QCOMPARE(allKinds.size(), 13);
        for (const PluginKind k : allKinds) {
            const QString s = kindToString(k);
            QVERIFY(!s.isEmpty());
            const auto parsed = stringToKind(s);
            QVERIFY(parsed.has_value());
            QCOMPARE(*parsed, k);
            QVERIFY(!entryPointKeyForKind(k).isEmpty());
        }
        QVERIFY(!stringToKind(u"bar").has_value());
        QVERIFY(!stringToKind(u"nonexistent").has_value());

        const QStringList caps = {
            QStringLiteral("exec"), QStringLiteral("network"), QStringLiteral("files"),
            QStringLiteral("clipboard"), QStringLiteral("clipboard-read"), QStringLiteral("secrets"),
            QStringLiteral("notifications"), QStringLiteral("capture"),
            QStringLiteral("audio"), QStringLiteral("bluetooth"), QStringLiteral("power"),
            QStringLiteral("hyprland"), QStringLiteral("settings-write"), QStringLiteral("ipc"),
            QStringLiteral("keybind"),
        };
        for (const QString& cap : caps) {
            QVERIFY2(isKnownCapability(cap), qPrintable(cap));
        }
        QVERIFY(!isKnownCapability(u"root"));
        QVERIFY(!isKnownCapability(u""));

        const QStringList reserved = {
            QStringLiteral("about"), QStringLiteral("appearance"), QStringLiteral("appstore"),
            QStringLiteral("bar"), QStringLiteral("clock"), QStringLiteral("config"),
            QStringLiteral("controlcenter"), QStringLiteral("dock"), QStringLiteral("files"),
            QStringLiteral("gaming"), QStringLiteral("glass"), QStringLiteral("hardware"),
            QStringLiteral("live"), QStringLiteral("notifications"), QStringLiteral("photos"),
            QStringLiteral("plugins"), QStringLiteral("preview"), QStringLiteral("reminders"),
            QStringLiteral("screenshot"), QStringLiteral("settings"), QStringLiteral("spotlight"),
            QStringLiteral("switcher"), QStringLiteral("tray"), QStringLiteral("wallpapers"),
            QStringLiteral("widgets"), QStringLiteral("plugin"), QStringLiteral("ping"),
            QStringLiteral("metrics"), QStringLiteral("quit"), QStringLiteral("close"),
        };
        for (const QString& target : reserved) {
            QVERIFY2(isReservedIpcTarget(target), qPrintable(target));
        }
        QVERIFY(!isReservedIpcTarget(u"org.example.custom"));
        QVERIFY(!isReservedIpcTarget(u"protonvpn"));
        QVERIFY(!isReservedIpcTarget(u""));

        QCOMPARE(normalizeBarSection(u"left"), QStringLiteral("left"));
        QCOMPARE(normalizeBarSection(u"centerBegin"), QStringLiteral("centerBegin"));
        QCOMPARE(normalizeBarSection(u"centre-begin"), QStringLiteral("centerBegin"));
        QCOMPARE(normalizeBarSection(u"centre_end"), QStringLiteral("centerEnd"));
        QCOMPARE(normalizeBarSection(u"CENTRE"), QStringLiteral("center"));
        QCOMPARE(normalizeBarSection(u"tray"), QStringLiteral("rightBegin"));
        QCOMPARE(normalizeBarSection(u"right-begin"), QStringLiteral("rightBegin"));
        QCOMPARE(normalizeBarSection(u" right "), QStringLiteral("right"));
        QVERIFY(normalizeBarSection(u"bottom").isEmpty());
        QVERIFY(normalizeBarSection(u"").isEmpty());

        QVERIFY(isValidPluginId(u"org.example.demo"));
        QVERIFY(isValidPluginId(u"lerp.appearance-tools"));
        QVERIFY(isValidPluginId(u"a1.b2-c3.d4"));
        QVERIFY(!isValidPluginId(u"single"));
        QVERIFY(!isValidPluginId(u"Org.example.demo"));
        QVERIFY(!isValidPluginId(u"org..demo"));
        QVERIFY(!isValidPluginId(u".org.demo"));
        QVERIFY(!isValidPluginId(u"org.demo."));
        QVERIFY(!isValidPluginId(u"a-b.demo"));

        QVERIFY(isValidSemver(u"0.0.1"));
        QVERIFY(isValidSemver(u"12.34.56"));
        QVERIFY(!isValidSemver(u"1.0"));
        QVERIFY(!isValidSemver(u"1.0.0.0"));
        QVERIFY(!isValidSemver(u"1.0.0-alpha"));
        QVERIFY(!isValidSemver(u"v1.0.0"));

        QVERIFY(isSafeRelativePath(u"BarWidget.qml"));
        QVERIFY(isSafeRelativePath(u"lib/libsample.so"));
        QVERIFY(!isSafeRelativePath(u""));
        QVERIFY(!isSafeRelativePath(u"/etc/passwd"));
        QVERIFY(!isSafeRelativePath(u"../escape.so"));
        QVERIFY(!isSafeRelativePath(u"a/../../b.so"));
        QVERIFY(!isSafeRelativePath(u"file:///tmp/x.so"));
        QVERIFY(!isSafeRelativePath(u"http://example.com/x.qml"));
        QVERIFY(!isSafeRelativePath(QString::fromLatin1("a\0b.so", 6)));
    }

    void manifestValidationAndRuntimeDetection() {
        // 1. Non-builtin plugin without a native .so library is rejected as Invalid.
        {
            const QJsonObject json = makeValidManifestJson(
                QStringLiteral("org.example.nonnative"),
                {QStringLiteral("bar-widget"), QStringLiteral("panel")},
                QJsonObject{
                    {QStringLiteral("barWidget"), QStringLiteral("BarWidget.qml")},
                    {QStringLiteral("panel"), QStringLiteral("Panel.qml")},
                });
            const auto res = validateManifest(json, /*builtin=*/false);
            QVERIFY(!res.ok);
            QCOMPARE(res.runtime, PluginRuntime::Invalid);
            QVERIFY(res.error.contains(QStringLiteral("native library")));
        }

        // 2. Native .so via top-level "library" key (no per-kind entryPoints required).
        {
            QJsonObject json = makeValidManifestJson(
                QStringLiteral("org.example.native"),
                {QStringLiteral("bar-widget"), QStringLiteral("command")});
            json.remove(QStringLiteral("entryPoints"));
            json.insert(QStringLiteral("library"), QStringLiteral("libexample.so"));
            const auto res = validateManifest(json, /*builtin=*/false);
            QVERIFY2(res.ok, qPrintable(res.error));
            QCOMPARE(res.runtime, PluginRuntime::NativeSo);
            QCOMPARE(res.manifest.libraryPath, QStringLiteral("libexample.so"));
        }

        // 3. Native .so via entryPoints["library"].
        {
            const QJsonObject json = makeValidManifestJson(
                QStringLiteral("org.example.native2"),
                {QStringLiteral("panel"), QStringLiteral("control-tile")},
                QJsonObject{{QStringLiteral("library"), QStringLiteral("build/libnative2.so")}});
            const auto res = validateManifest(json, /*builtin=*/false);
            QVERIFY2(res.ok, qPrintable(res.error));
            QCOMPARE(res.runtime, PluginRuntime::NativeSo);
            QCOMPARE(res.manifest.libraryPath, QStringLiteral("build/libnative2.so"));
            QCOMPARE(res.manifest.panel.style, QStringLiteral("window"));
        }

        // 4. Native .so via entry point ending in .so.
        {
            const QJsonObject json = makeValidManifestJson(
                QStringLiteral("org.example.native3"),
                {QStringLiteral("bar-widget")},
                QJsonObject{{QStringLiteral("barWidget"), QStringLiteral("libwidget.so")}});
            const auto res = validateManifest(json, /*builtin=*/false);
            QVERIFY2(res.ok, qPrintable(res.error));
            QCOMPARE(res.runtime, PluginRuntime::NativeSo);
            QCOMPARE(res.manifest.libraryPath, QStringLiteral("libwidget.so"));
        }

        // 5. Builtin allows lerp.* namespace and required: true.
        {
            QJsonObject json = makeValidManifestJson(QStringLiteral("lerp.clock"));
            json.insert(QStringLiteral("required"), true);
            const auto res = validateManifest(json, /*builtin=*/true);
            QVERIFY2(res.ok, qPrintable(res.error));
            QCOMPARE(res.runtime, PluginRuntime::Builtin);
            QVERIFY(res.manifest.required);
        }

        // 6. Non-builtin rejects lerp.* prefix and required: true.
        {
            QJsonObject json = makeValidManifestJson(QStringLiteral("lerp.spoof"));
            json.insert(QStringLiteral("required"), true);
            const auto res = validateManifest(json, /*builtin=*/false);
            QVERIFY(!res.ok);
            QCOMPARE(res.runtime, PluginRuntime::Invalid);
            QVERIFY(res.error.contains(QStringLiteral("reserved prefix")));
            QVERIFY(res.error.contains(QStringLiteral("required")));
        }

        // 7. Reject schemaVersion != 1 and apiVersion > kHostApiVersion.
        {
            QJsonObject json = makeValidManifestJson();
            json.insert(QStringLiteral("schemaVersion"), 2);
            json.insert(QStringLiteral("apiVersion"), kHostApiVersion + 1);
            const auto res = validateManifest(json, false);
            QVERIFY(!res.ok);
            QVERIFY(res.error.contains(QStringLiteral("schemaVersion")));
            QVERIFY(res.error.contains(QStringLiteral("apiVersion")));
        }

        // 8. Reject duplicate kinds and reserved "bar" kind.
        {
            const QJsonObject dupJson = makeValidManifestJson(
                QStringLiteral("org.example.dup"),
                {QStringLiteral("command"), QStringLiteral("command")},
                QJsonObject{{QStringLiteral("command"), QStringLiteral("Cmd.qml")}});
            QVERIFY(!validateManifest(dupJson, false).ok);

            const QJsonObject barJson = makeValidManifestJson(
                QStringLiteral("org.example.bar"),
                {QStringLiteral("bar")},
                QJsonObject{{QStringLiteral("bar"), QStringLiteral("Bar.qml")}});
            const auto barRes = validateManifest(barJson, false);
            QVERIFY(!barRes.ok);
            QVERIFY(barRes.error.contains(QStringLiteral("bar")));
        }

        // 9. Reject path traversal & unknown capabilities & bad settings schema.
        {
            QJsonObject json = makeValidManifestJson(
                QStringLiteral("org.example.bad"),
                {QStringLiteral("bar-widget")},
                QJsonObject{{QStringLiteral("barWidget"), QStringLiteral("../evil.qml")}});
            json.insert(QStringLiteral("capabilities"), QJsonArray{QStringLiteral("god-mode")});
            json.insert(QStringLiteral("settings"), QJsonObject{
                {QStringLiteral("defaults"), QJsonObject{{QStringLiteral("mode"), QStringLiteral("invalid")}}},
                {QStringLiteral("schema"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("key"), QStringLiteral("mode")},
                        {QStringLiteral("type"), QStringLiteral("enum")},
                        {QStringLiteral("values"), QJsonArray{QStringLiteral("a"), QStringLiteral("b")}},
                    },
                    QJsonObject{
                        {QStringLiteral("key"), QStringLiteral("count")},
                        {QStringLiteral("type"), QStringLiteral("int")},
                        {QStringLiteral("min"), 10},
                        {QStringLiteral("max"), 5},
                    },
                }},
            });
            const auto res = validateManifest(json, false);
            QVERIFY(!res.ok);
            QVERIFY(res.error.contains(QStringLiteral("safe relative path")));
            QVERIFY(res.error.contains(QStringLiteral("god-mode")));
            QVERIFY(res.error.contains(QStringLiteral("enum")));
            QVERIFY(res.error.contains(QStringLiteral("min < max")));
        }
    }

    void manifestMetadataDiagnostics() {
        auto json = makeValidManifestJson();
        json.insert(u"capabilities"_s, QJsonArray{false});
        json.insert(u"startupCheck"_s, QJsonObject{{u"binaries"_s, QJsonArray{u"  "_s}}});
        json.insert(u"barWidget"_s, QJsonObject{{u"allowMultiple"_s, 1}});
        json.insert(u"panel"_s, QJsonObject{{u"height"_s, false}, {u"style"_s, u"window"_s}, {u"popover"_s, 1}});
        json.insert(u"desktopWidget"_s, QJsonObject{{u"width"_s, false}, {u"height"_s, 0}});
        json.insert(u"controlTile"_s, QJsonObject{{u"title"_s, u""_s}});
        json.insert(u"searchProvider"_s, QJsonObject{{u"minChars"_s, 1.5}});
        const auto result = validateManifest(json, false);
        QVERIFY(!result.ok);
        QCOMPARE(result.error, u"unknown capability: <non-string>; "
                               "startupCheck.binaries[0] must be a non-empty string; "
                               "barWidget.allowMultiple must be a boolean; "
                               "panel.height must be greater than zero; "
                               "desktopWidget.width must be a number; "
                               "desktopWidget.height must be greater than zero; "
                               "controlTile.title must be a non-empty string; "
                               "searchProvider.minChars must be a non-negative integer"_s);
    }

    void duplicateRankTrustSafeModeSessionAndStartupBinaries() {
        PluginRegistry reg;

        // Register a valid builtin manifest for lerp.clock.
        PluginManifest clockBuiltin;
        clockBuiltin.id = QStringLiteral("lerp.clock");
        clockBuiltin.name = QStringLiteral("Clock");
        clockBuiltin.version = QStringLiteral("1.0.0");
        clockBuiltin.kinds = {PluginKind::BarWidget};
        clockBuiltin.required = true;
        clockBuiltin.sessionModes = {QStringLiteral("user"), QStringLiteral("lock")};
        reg.registerBuiltinManifest(clockBuiltin);

        // Duplicate precedence test:
        // - org.example.override: valid user (3) beats valid builtin (2)
        // - org.example.baduser: valid builtin (2) beats invalid user (1)
        // - org.example.bothbad: invalid user (1) beats invalid builtin (0)
        // - org.example.clone: user clone of lerp.clock (trusted iff in trustedClones)
        // - org.example.missingbin: requires nonexistent binary
        // - org.example.presentbin: requires "sh"
        QJsonObject cloneJson = makeValidManifestJson(QStringLiteral("org.example.clone"));
        cloneJson.insert(QStringLiteral("clonedFrom"), QStringLiteral("lerp.clock"));

        QJsonObject fakeCloneJson = makeValidManifestJson(QStringLiteral("org.example.fakeclone"));
        fakeCloneJson.insert(QStringLiteral("clonedFrom"), QStringLiteral("lerp.doesnotexist"));

        QJsonObject missingBinJson = makeValidManifestJson(QStringLiteral("org.example.missingbin"));
        missingBinJson.insert(QStringLiteral("startupCheck"),
                              QJsonObject{{QStringLiteral("binaries"),
                                           QJsonArray{QStringLiteral("nonexistent-lerp-bin-xyz-999")}}});

        QJsonObject presentBinJson = makeValidManifestJson(QStringLiteral("org.example.presentbin"));
        presentBinJson.insert(QStringLiteral("startupCheck"),
                              QJsonObject{{QStringLiteral("binaries"),
                                           QJsonArray{QStringLiteral("sh")}}});

        QJsonObject invalidUserJson = makeValidManifestJson(QStringLiteral("org.example.baduser"));
        invalidUserJson.insert(QStringLiteral("version"), QStringLiteral("not-semver"));

        QJsonObject invalidBothUser = makeValidManifestJson(QStringLiteral("org.example.bothbad"));
        invalidBothUser.insert(QStringLiteral("schemaVersion"), 99);
        QJsonObject invalidBothBuiltin = makeValidManifestJson(QStringLiteral("org.example.bothbad"));
        invalidBothBuiltin.insert(QStringLiteral("schemaVersion"), 99);

        const QVariantList rows = {
            makeScannedRow(QStringLiteral("/builtin/override"),
                           makeValidManifestJson(QStringLiteral("org.example.override")), true),
            makeScannedRow(QStringLiteral("/user/override"),
                           makeValidManifestJson(QStringLiteral("org.example.override")), false),

            makeScannedRow(QStringLiteral("/user/baduser"), invalidUserJson, false),
            makeScannedRow(QStringLiteral("/builtin/baduser"),
                           makeValidManifestJson(QStringLiteral("org.example.baduser")), true),

            makeScannedRow(QStringLiteral("/builtin/bothbad"), invalidBothBuiltin, true),
            makeScannedRow(QStringLiteral("/user/bothbad"), invalidBothUser, false),

            makeScannedRow(QStringLiteral("/user/clone"), cloneJson, false),
            makeScannedRow(QStringLiteral("/user/fakeclone"), fakeCloneJson, false),
            makeScannedRow(QStringLiteral("/user/missingbin"), missingBinJson, false),
            makeScannedRow(QStringLiteral("/user/presentbin"), presentBinJson, false),
        };

        reg.setPolicyState(
            /*enabledIds=*/{QStringLiteral("org.example.override"),
                            QStringLiteral("org.example.clone"),
                            QStringLiteral("org.example.fakeclone"),
                            QStringLiteral("org.example.missingbin"),
                            QStringLiteral("org.example.presentbin")},
            /*disabledIds=*/{QStringLiteral("lerp.clock")}, // required builtin must remain enabled!
            /*trustedClones=*/{QStringLiteral("org.example.clone"),
                               QStringLiteral("org.example.fakeclone")},
            /*placements=*/{});
        reg.ingestScannedRows(rows);

        const PluginDescriptor* overrideDesc = reg.find(u"org.example.override");
        QVERIFY(overrideDesc != nullptr);
        QCOMPARE(overrideDesc->builtin, false);
        QCOMPARE(overrideDesc->dir, QStringLiteral("/user/override"));
        QVERIFY(overrideDesc->enabled);

        const PluginDescriptor* badUserDesc = reg.find(u"org.example.baduser");
        QVERIFY(badUserDesc != nullptr);
        QCOMPARE(badUserDesc->builtin, true);
        QCOMPARE(badUserDesc->dir, QStringLiteral("/builtin/baduser"));
        QVERIFY(badUserDesc->error.isEmpty());

        const PluginDescriptor* bothBadDesc = reg.find(u"org.example.bothbad");
        QVERIFY(bothBadDesc != nullptr);
        QCOMPARE(bothBadDesc->builtin, false);
        QCOMPARE(bothBadDesc->dir, QStringLiteral("/user/bothbad"));
        QVERIFY(!bothBadDesc->error.isEmpty());
        QVERIFY(!bothBadDesc->enabled);

        const PluginDescriptor* clockDesc = reg.find(u"lerp.clock");
        QVERIFY(clockDesc != nullptr);
        QVERIFY(clockDesc->trusted);
        QVERIFY(clockDesc->enabled);

        const PluginDescriptor* cloneDesc = reg.find(u"org.example.clone");
        QVERIFY(cloneDesc != nullptr);
        QVERIFY(cloneDesc->trusted);

        const PluginDescriptor* fakeCloneDesc = reg.find(u"org.example.fakeclone");
        QVERIFY(fakeCloneDesc != nullptr);
        QVERIFY(!fakeCloneDesc->trusted);

        const PluginDescriptor* missingBinDesc = reg.find(u"org.example.missingbin");
        QVERIFY(missingBinDesc != nullptr);
        QVERIFY(!missingBinDesc->enabled);

        const PluginDescriptor* presentBinDesc = reg.find(u"org.example.presentbin");
        QVERIFY(presentBinDesc != nullptr);
        QVERIFY(presentBinDesc->enabled);

        // Safe mode disables user plugins while keeping builtins enabled.
        reg.setSafeMode(true);
        QVERIFY(reg.find(u"lerp.clock")->enabled);
        QVERIFY(!reg.find(u"org.example.override")->enabled);
        QVERIFY(!reg.find(u"org.example.presentbin")->enabled);

        reg.setSafeMode(false);
        QVERIFY(reg.find(u"org.example.override")->enabled);

        // Session mode filtering: "lock" keeps lerp.clock (["user", "lock"]), drops user-only plugins.
        reg.setSessionMode(QStringLiteral("lock"));
        QVERIFY(reg.find(u"lerp.clock")->enabled);
        QVERIFY(!reg.find(u"org.example.override")->enabled);
    }

    void barPlacementsAndDeterministicSorting() {
        PluginRegistry reg;

        auto makeWidget = [](const QString& id, const QString& section, int index) {
            PluginManifest m;
            m.id = id;
            m.name = id;
            m.version = QStringLiteral("1.0.0");
            m.kinds = {PluginKind::BarWidget};
            m.barWidget.defaultSection = section;
            m.barWidget.defaultIndex = index;
            return m;
        };

        reg.registerBuiltinManifest(makeWidget(QStringLiteral("lerp.zeta"), QStringLiteral("right"), 10));
        reg.registerBuiltinManifest(makeWidget(QStringLiteral("lerp.alpha"), QStringLiteral("right"), 10));
        reg.registerBuiltinManifest(makeWidget(QStringLiteral("lerp.clock"), QStringLiteral("right"), 100));
        reg.registerBuiltinManifest(makeWidget(QStringLiteral("lerp.lefty"), QStringLiteral("left"), 5));

        // Override lerp.clock to "tray" (normalizes to rightBegin) at index 1.
        reg.setPolicyState({}, {}, {}, {
            BarPlacement{QStringLiteral("lerp.clock"), QStringLiteral("tray"), 1},
        });

        const auto rightWidgets = reg.barWidgetsFor(u"right");
        QCOMPARE(rightWidgets.size(), 2);
        // Same index 10 -> deterministic alphabetical tie-break: alpha before zeta.
        QCOMPARE(rightWidgets[0]->id, QStringLiteral("lerp.alpha"));
        QCOMPARE(rightWidgets[1]->id, QStringLiteral("lerp.zeta"));

        const auto rightBeginWidgets = reg.barWidgetsFor(u"right-begin");
        QCOMPARE(rightBeginWidgets.size(), 1);
        QCOMPARE(rightBeginWidgets[0]->id, QStringLiteral("lerp.clock"));

        const auto allPlacements = reg.effectivePlacements();
        QCOMPARE(allPlacements.size(), 4);
        QCOMPARE(allPlacements[0].id, QStringLiteral("lerp.clock"));
        QCOMPARE(allPlacements[0].section, QStringLiteral("rightBegin"));
        QCOMPARE(allPlacements[0].index, 1);
        QCOMPARE(allPlacements[1].id, QStringLiteral("lerp.lefty"));
        QCOMPARE(allPlacements[2].id, QStringLiteral("lerp.alpha"));
        QCOMPARE(allPlacements[3].id, QStringLiteral("lerp.zeta"));
    }

    void retryWidgetsAndLoadErrorRecovery() {
        PluginRegistry reg;
        reg.setSafeMode(false);
        const auto load = u"org.example.load"_s;
        const auto runtime = u"org.example.runtime"_s;
        const auto builtin = u"lerp.clock"_s;
        const auto disabled = u"org.example.disabled"_s;
        const auto invalid = u"org.example.invalid"_s;
        auto bad = makeValidManifestJson(invalid);
        bad.insert(u"version"_s, u"bad"_s);
        reg.ingestScannedRows({
            makeScannedRow(load, makeValidManifestJson(load)),
            makeScannedRow(runtime, makeValidManifestJson(runtime)),
            makeScannedRow(builtin, makeValidManifestJson(builtin), true),
            makeScannedRow(disabled, makeValidManifestJson(disabled)),
            makeScannedRow(invalid, bad),
        });
        reg.setPolicyState({load, runtime, invalid}, {}, {}, {{load, u"tray"_s, 2}, {runtime, u"tray"_s, 1}});
        QVERIFY(!reg.recordError(load, u"missing library"_s, true));
        QVERIFY(!reg.recordError(builtin, u"failed"_s, true));
        QVERIFY(!reg.recordError(disabled, u"failed"_s, true));
        for (int i = 0; i < kCircuitBreakerThreshold; ++i)
            reg.recordError(runtime, u"crash"_s);
        QVERIFY(reg.barWidgetsFor(u"right", true).isEmpty());
        QVERIFY(reg.barWidgetsFor(u"tray").isEmpty());
        QVERIFY(reg.effectivePlacements().isEmpty());
        const auto retry = reg.barWidgetsFor(u"rightBegin", true);
        QCOMPARE(retry.size(), 2);
        QCOMPARE(retry[0]->id, runtime);
        QVERIFY(retry[0]->unhealthy);
        QCOMPARE(retry[1]->id, load);
        QVERIFY(!retry[1]->unhealthy);
        QCOMPARE(retry[1]->error, u"load: missing library"_s);

        reg.setSafeMode(true);
        QVERIFY(reg.barWidgetsFor(u"tray", true).isEmpty());
        reg.setSafeMode(false);
        reg.setSessionMode(u"lock"_s);
        QVERIFY(reg.barWidgetsFor(u"tray", true).isEmpty());
        reg.setSessionMode(u"user"_s);

        reg.recordError(runtime, u"later load failure"_s, true);
        reg.clearLoadErrors();
        QCOMPARE(reg.barWidgetsFor(u"tray").size(), 1);
        QVERIFY(reg.find(load)->enabled);
        QVERIFY(reg.find(load)->error.isEmpty());
        QVERIFY(reg.find(runtime)->unhealthy);
        QVERIFY(!reg.find(runtime)->enabled);
        QVERIFY(!reg.find(invalid)->error.isEmpty());
        for (int i = 0; i < kCircuitBreakerThreshold; ++i)
            reg.recordError(load, u"broken library"_s, true);
        QVERIFY(reg.find(load)->unhealthy);
        reg.clearLoadErrors();
        QVERIFY(reg.find(load)->enabled);
        QVERIFY(!reg.find(load)->unhealthy);
        QVERIFY(reg.find(runtime)->unhealthy);
    }

    void batchedPolicyUpdatesPreserveTrustAndPlacements() {
        PluginRegistry reg;
        QSignalSpy changed(&reg, &PluginRegistry::registryChanged);
        const auto source = u"lerp.source"_s;
        const auto clone = u"org.example.clone"_s;
        auto json = makeValidManifestJson(clone);
        json.insert(u"clonedFrom"_s, source);

        reg.beginUpdate();
        reg.setSafeMode(false);
        reg.ingestScannedRows({makeScannedRow(source, makeValidManifestJson(source), true),
                               makeScannedRow(clone, json)});
        reg.beginUpdate();
        reg.setPolicyState({}, {}, {clone}, {{clone, u"left"_s, 12}});
        reg.setEnabledLists({clone}, {source});
        reg.endUpdate();
        QCOMPARE(changed.count(), 0);
        reg.endUpdate();
        QCOMPARE(changed.count(), 1);
        QVERIFY(reg.find(clone));
        QVERIFY(reg.find(clone)->trusted);
        QCOMPARE(reg.barWidgetsFor(u"left").size(), 1);
        QCOMPARE(reg.effectivePlacements().first().index, 12);

        reg.setPlacements({{clone, u"center"_s, 7}});
        QVERIFY(reg.find(clone)->trusted);
        QVERIFY(reg.find(clone)->enabled);
        QVERIFY(!reg.find(source)->enabled);
        QCOMPARE(reg.barWidgetsFor(u"center").size(), 1);
        QVERIFY(reg.barWidgetsFor(u"left").isEmpty());
    }

    void settingsAndTranslationsRefreshOnRescan() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        PluginRegistry reg;
        reg.setPaths(dir.path(), {});
        const auto id = u"org.example.settings"_s;
        auto* store = reg.settingsStore(id);
        auto* catalog = reg.translations(id);
        QVERIFY(store && catalog);
        QCOMPARE(catalog->translate(u"key"_s), u"key"_s);
        QVERIFY(QDir().mkpath(dir.filePath(u"translations"_s)));
        QFile translations(dir.filePath(u"translations/en.json"_s));
        QVERIFY(translations.open(QIODevice::WriteOnly));
        translations.write(R"({"key":"Updated"})");
        translations.close();
        QVERIFY(QDir().mkpath(dir.filePath(id)));
        QFile config(store->filePath());
        QVERIFY(config.open(QIODevice::WriteOnly));
        config.write(R"({"count":999,"flag":"true","extra":"kept"})");
        config.close();

        auto json = makeValidManifestJson(id);
        auto scan = [&](int max, int fallback) {
            json.insert(u"settings"_s, QJsonObject{
                {u"defaults"_s, QJsonObject{{u"count"_s, fallback}}},
                {u"schema"_s, QJsonArray{
                    QJsonObject{{u"key"_s, u"count"_s}, {u"type"_s, u"int"_s}, {u"min"_s, 0}, {u"max"_s, max}},
                    QJsonObject{{u"key"_s, u"flag"_s}, {u"type"_s, u"bool"_s}},
                }},
            });
            reg.ingestScannedRows({makeScannedRow(dir.path(), json)});
        };
        scan(10, 4);
        QCOMPARE(catalog->translate(u"key"_s), u"Updated"_s);
        QCOMPARE(store->value(u"count"_s).toInt(), 4);
        QCOMPARE(store->value(u"flag"_s).typeId(), int(QMetaType::Bool));
        QCOMPARE(store->value(u"extra"_s).toString(), u"kept"_s);
        QVERIFY(store->setValue(u"count"_s, 9));
        scan(5, 2);
        QCOMPARE(store->value(u"count"_s).toInt(), 2);
        QVERIFY(!store->setValue(u"count"_s, 9));
        store->reset();
        QVERIFY(store->setValue(u"count"_s, 3));
        store->flushNow();
        QVERIFY(config.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(config.readAll()).object(), QJsonObject({{u"count"_s, 3}}));
    }

    void malformedSettingsJsonRefusesOverwrite() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString id = u"org.example.corrupt"_s;

        auto writeRaw = [&](const QByteArray& bytes) {
            QVERIFY(QDir().mkpath(dir.filePath(id)));
            QFile f(dir.filePath(id + u"/config.json"_s));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(f.write(bytes), bytes.size());
        };
        auto readRaw = [&]() {
            QFile f(dir.filePath(id + u"/config.json"_s));
            if (!f.open(QIODevice::ReadOnly)) return QByteArray();
            return f.readAll();
        };

        // 1. Malformed JSON syntax must fail setValue() and keep original bytes untouched.
        const QByteArray malformed = "{not valid json";
        writeRaw(malformed);
        {
            PluginSettingsStore store(id, dir.path(), {}, {});
            QSignalSpy changedSpy(&store, &PluginSettingsStore::changed);
            QString err;
            QVERIFY(!store.setValue(u"key"_s, u"value"_s, &err));
            QVERIFY2(!err.isEmpty(), "expected descriptive error for malformed JSON");
            QCOMPARE(changedSpy.count(), 0);
            store.flushNow();
        }
        QCOMPARE(readRaw(), malformed);

        // 2. Non-object JSON root must also fail setValue() and keep original bytes untouched.
        const QByteArray arrayRoot = "[1, 2, 3]";
        writeRaw(arrayRoot);
        {
            PluginSettingsStore store(id, dir.path(), {}, {});
            QString err;
            QVERIFY(!store.setValue(u"key"_s, u"value"_s, &err));
            QVERIFY(!err.isEmpty());
            store.flushNow();
        }
        QCOMPARE(readRaw(), arrayRoot);

        // 3. Explicit reset() allows recovering a corrupt config file.
        {
            PluginSettingsStore store(id, dir.path(), {}, {});
            store.reset();
            QString err;
            QVERIFY(store.setValue(u"key"_s, u"recovered"_s, &err));
            QVERIFY(err.isEmpty());
            store.flushNow();
        }
        QCOMPARE(QJsonDocument::fromJson(readRaw()).object(), QJsonObject({{u"key"_s, u"recovered"_s}}));
    }

    void activeThemeSelectionAndFallback() {
        PluginRegistry reg;

        PluginManifest themeA;
        themeA.id = QStringLiteral("lerp.theme-a");
        themeA.name = QStringLiteral("Theme A");
        themeA.version = QStringLiteral("1.0.0");
        themeA.kinds = {PluginKind::Theme};
        reg.registerBuiltinManifest(themeA);

        PluginManifest themeB;
        themeB.id = QStringLiteral("lerp.theme-b");
        themeB.name = QStringLiteral("Theme B");
        themeB.version = QStringLiteral("1.0.0");
        themeB.kinds = {PluginKind::Theme};
        reg.registerBuiltinManifest(themeB);

        QCOMPARE(reg.activeThemePluginId(u""), QString{});
        QCOMPARE(reg.activeThemePluginId(u"lerp.theme-b"), QStringLiteral("lerp.theme-b"));
        QCOMPARE(reg.activeThemePluginId(u"org.stale.theme"), QStringLiteral("lerp.theme-a"));
    }

    void settingCoercionAndStoresRoundTrip() {
        // Coercion tests for all 6 types.
        {
            SettingFieldSpec boolSpec;
            boolSpec.key = QStringLiteral("flag");
            boolSpec.type = QStringLiteral("bool");
            QVERIFY(coerceSettingValue(boolSpec, true).ok);
            QCOMPARE(coerceSettingValue(boolSpec, QStringLiteral("true")).value.toBool(), true);
            QCOMPARE(coerceSettingValue(boolSpec, QStringLiteral("0")).value.toBool(), false);
            QVERIFY(!coerceSettingValue(boolSpec, QStringLiteral("maybe")).ok);

            SettingFieldSpec enumSpec;
            enumSpec.key = QStringLiteral("mode");
            enumSpec.type = QStringLiteral("enum");
            enumSpec.values = {QStringLiteral("compact"), QStringLiteral("full")};
            QVERIFY(coerceSettingValue(enumSpec, QStringLiteral("full")).ok);
            QVERIFY(!coerceSettingValue(enumSpec, QStringLiteral("mini")).ok);

            SettingFieldSpec intSpec;
            intSpec.key = QStringLiteral("count");
            intSpec.type = QStringLiteral("int");
            intSpec.min = 1;
            intSpec.max = 10;
            intSpec.hasMin = true;
            intSpec.hasMax = true;
            const auto okInt = coerceSettingValue(intSpec, QStringLiteral("7"));
            QVERIFY(okInt.ok);
            QCOMPARE(okInt.value.toInt(), 7);
            QVERIFY(!coerceSettingValue(intSpec, 0).ok);
            QVERIFY(!coerceSettingValue(intSpec, 11).ok);
            QVERIFY(!coerceSettingValue(intSpec, 3.5).ok);

            SettingFieldSpec realSpec;
            realSpec.key = QStringLiteral("opacity");
            realSpec.type = QStringLiteral("real");
            realSpec.min = 0.0;
            realSpec.max = 1.0;
            realSpec.hasMin = true;
            realSpec.hasMax = true;
            const auto okReal = coerceSettingValue(realSpec, 0.75);
            QVERIFY(okReal.ok);
            QCOMPARE(okReal.value.toDouble(), 0.75);
            QVERIFY(!coerceSettingValue(realSpec, std::numeric_limits<double>::quiet_NaN()).ok);
            QVERIFY(!coerceSettingValue(realSpec, std::numeric_limits<double>::infinity()).ok);
            QVERIFY(!coerceSettingValue(realSpec, 1.5).ok);

            SettingFieldSpec colorSpec;
            colorSpec.key = QStringLiteral("accent");
            colorSpec.type = QStringLiteral("color");
            QVERIFY(coerceSettingValue(colorSpec, QStringLiteral("#3B82F6")).ok);
            QVERIFY(coerceSettingValue(colorSpec, QStringLiteral("#f0a8")).ok);
            QVERIFY(coerceSettingValue(colorSpec, QStringLiteral("#3B82F680")).ok);
            QVERIFY(coerceSettingValue(colorSpec, QColor(10, 20, 30)).ok);
            QVERIFY(!coerceSettingValue(colorSpec, QStringLiteral("not-a-color")).ok);

            SettingFieldSpec strSpec;
            strSpec.key = QStringLiteral("format");
            strSpec.type = QStringLiteral("string");
            QVERIFY(coerceSettingValue(strSpec, QStringLiteral("HH:mm")).ok);
            QVERIFY(coerceSettingValue(strSpec, QString()).ok);
        }

        // PluginSettingsStore + PluginStateStore persistence round-trip in QTemporaryDir.
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString cfgRoot = tempDir.filePath(QStringLiteral("config"));
        const QString stateRoot = tempDir.filePath(QStringLiteral("state"));

        SettingFieldSpec countSpec;
        countSpec.key = QStringLiteral("count");
        countSpec.type = QStringLiteral("int");
        countSpec.min = 1;
        countSpec.max = 100;
        countSpec.hasMin = true;
        countSpec.hasMax = true;

        const QVector<SettingFieldSpec> schema = {countSpec};
        const QVariantMap defaults = {
            {QStringLiteral("count"), 10},
            {QStringLiteral("label"), QStringLiteral("Default")},
        };

        {
            PluginSettingsStore store(QStringLiteral("org.example.store"), cfgRoot, schema, defaults);
            QSignalSpy changedSpy(&store, &PluginSettingsStore::changed);
            QCOMPARE(store.value(QStringLiteral("count")).toInt(), 10);
            QCOMPARE(store.value(QStringLiteral("label")).toString(), QStringLiteral("Default"));

            QString err;
            QVERIFY(!store.setValue(QStringLiteral("count"), 999, &err));
            QVERIFY(!err.isEmpty());
            QCOMPARE(changedSpy.count(), 0);

            QVERIFY(store.setValue(QStringLiteral("count"), QStringLiteral("42"), &err));
            QCOMPARE(store.value(QStringLiteral("count")).toInt(), 42);
            QCOMPARE(changedSpy.count(), 1);
            // Destructor must flush pending debounced save.
        }

        // Secret fields must never be written to plaintext config.json.
        {
            SettingFieldSpec tokenSpec;
            tokenSpec.key = QStringLiteral("apiToken");
            tokenSpec.type = QStringLiteral("string");
            tokenSpec.secret = true;
            PluginSettingsStore secretStore(QStringLiteral("org.example.secret"), cfgRoot, {tokenSpec}, {});
            QString err;
            QVERIFY(!secretStore.setValue(QStringLiteral("apiToken"), QStringLiteral("super-secret"), &err));
            QVERIFY(err.contains(QStringLiteral("Secret Service")));
            secretStore.flushNow();
            QVERIFY(!QFileInfo::exists(QDir(cfgRoot).filePath(QStringLiteral("org.example.secret/config.json"))));
        }

        const QString cfgFile = QDir(cfgRoot).filePath(QStringLiteral("org.example.store/config.json"));
        QVERIFY(QFileInfo::exists(cfgFile));

        {
            PluginSettingsStore reloaded(QStringLiteral("org.example.store"), cfgRoot, schema, defaults);
            QCOMPARE(reloaded.value(QStringLiteral("count")).toInt(), 42);
            QCOMPARE(reloaded.value(QStringLiteral("label")).toString(), QStringLiteral("Default"));

            reloaded.reset();
            QCOMPARE(reloaded.value(QStringLiteral("count")).toInt(), 10);
            reloaded.flushNow();
        }

        {
            PluginSettingsStore afterReset(QStringLiteral("org.example.store"), cfgRoot, schema, defaults);
            QCOMPARE(afterReset.value(QStringLiteral("count")).toInt(), 10);
        }

        {
            PluginStateStore state(QStringLiteral("org.example.store"), stateRoot);
            QCOMPARE(state.value(QStringLiteral("cursor"), -1).toInt(), -1);
            state.setValue(QStringLiteral("cursor"), 7);
            state.setValue(QStringLiteral("last"), QStringLiteral("abc"));
            // Destructor flushes pending debounced save.
        }

        {
            PluginStateStore reloadedState(QStringLiteral("org.example.store"), stateRoot);
            QCOMPARE(reloadedState.value(QStringLiteral("cursor"), -1).toInt(), 7);
            QCOMPARE(reloadedState.value(QStringLiteral("last")).toString(), QStringLiteral("abc"));
            reloadedState.clear();
            reloadedState.flushNow();
        }

        {
            PluginStateStore clearedState(QStringLiteral("org.example.store"), stateRoot);
            QCOMPARE(clearedState.value(QStringLiteral("cursor"), -1).toInt(), -1);
        }

        // Shared cross-surface in-memory store via PluginRegistry.
        PluginRegistry reg;
        QCOMPARE(reg.getShared(QStringLiteral("org.example.store"), QStringLiteral("k"), 5).toInt(), 5);
        reg.setShared(QStringLiteral("org.example.store"), QStringLiteral("k"), 99);
        QCOMPARE(reg.getShared(QStringLiteral("org.example.store"), QStringLiteral("k"), 5).toInt(), 99);
        reg.clearShared(QStringLiteral("org.example.store"));
        QCOMPARE(reg.getShared(QStringLiteral("org.example.store"), QStringLiteral("k"), 5).toInt(), 5);
    }

    void translationsDottedKeysAndFallback() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        QVERIFY(QDir(tempDir.path()).mkpath(QStringLiteral("translations")));

        auto writeFile = [&](const QString& rel, const QByteArray& content) {
            QFile f(tempDir.filePath(rel));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(f.write(content), content.size());
        };

        writeFile(QStringLiteral("translations/en.json"), R"json({
            "greeting": "Hello {name}!",
            "menu": {
                "title": "Settings ({count})",
                "onlyEnglish": "English Fallback"
            }
        })json");
        writeFile(QStringLiteral("translations/fr.json"), R"json({
            "greeting": "Bonjour {name} !",
            "menu": {
                "title": "Parametres ({count})"
            }
        })json");

        PluginTranslations tr;
        tr.configure(tempDir.path(), QStringLiteral("fr_FR.UTF-8"));

        QCOMPARE(tr.translate(QStringLiteral("greeting"), {{QStringLiteral("name"), QStringLiteral("Lerp")}}),
                 QStringLiteral("Bonjour Lerp !"));
        QCOMPARE(tr.translate(QStringLiteral("menu.title"), {{QStringLiteral("count"), 3}}),
                 QStringLiteral("Parametres (3)"));
        QCOMPARE(tr.translate(QStringLiteral("menu.onlyEnglish")),
                 QStringLiteral("English Fallback"));
        QCOMPARE(tr.translate(QStringLiteral("missing.key")),
                 QStringLiteral("missing.key"));
    }

    void themeTokenNormalization() {
        const QVariantMap raw = {
            {QStringLiteral("accent"), QStringLiteral("#3B82F680")},
            {QStringLiteral("dark"), false},
            {QStringLiteral("reduceMotion"), true},
            {QStringLiteral("reduceTransparency"), QStringLiteral("not-a-bool")}, // dropped
            {QStringLiteral("fontFamily"), QStringLiteral("Inter")},
            {QStringLiteral("unknownTop"), 123}, // dropped
            {QStringLiteral("space"), QVariantMap{
                {QStringLiteral("sm"), 6},
                {QStringLiteral("md"), -4},     // dropped (negative)
                {QStringLiteral("bogus"), 10},  // dropped (unknown key)
            }},
            {QStringLiteral("radius"), QVariantMap{
                {QStringLiteral("lg"), 12},
                {QStringLiteral("pill"), true}, // dropped (bool)
            }},
            {QStringLiteral("motion"), QVariantMap{
                {QStringLiteral("fast"), 120},
                {QStringLiteral("easeOut"), QStringLiteral("cubic-bezier(0.2, 0, 0, 1)")},
                {QStringLiteral("easeInOut"), QStringLiteral("")}, // dropped (empty)
            }},
            {QStringLiteral("type"), QVariantMap{
                {QStringLiteral("body"), 14},
                {QStringLiteral("title"), QStringLiteral("18")}, // dropped (string)
            }},
        };

        const ThemeTokenPatch patch = normalizeThemeTokens(raw);
        QVERIFY(patch.valid);
        QVERIFY(patch.accent.has_value());
        QCOMPARE(patch.accent->red(), 0x3B);
        QCOMPARE(patch.accent->green(), 0x82);
        QCOMPARE(patch.accent->blue(), 0xF6);
        QCOMPARE(patch.accent->alpha(), 0x80);
        QVERIFY(patch.dark.has_value());
        QCOMPARE(*patch.dark, false);
        QVERIFY(patch.reduceMotion.has_value());
        QCOMPARE(*patch.reduceMotion, true);
        QVERIFY(!patch.reduceTransparency.has_value());
        QVERIFY(patch.fontFamily.has_value());
        QCOMPARE(*patch.fontFamily, QStringLiteral("Inter"));
        QCOMPARE(patch.space.size(), 1);
        QCOMPARE(patch.space.value(QStringLiteral("sm")).toDouble(), 6.0);
        QCOMPARE(patch.radius.size(), 1);
        QCOMPARE(patch.radius.value(QStringLiteral("lg")).toDouble(), 12.0);
        QCOMPARE(patch.motion.size(), 2);
        QCOMPARE(patch.motion.value(QStringLiteral("fast")).toDouble(), 120.0);
        QCOMPARE(patch.motion.value(QStringLiteral("easeOut")).toString(),
                 QStringLiteral("cubic-bezier(0.2, 0, 0, 1)"));
        QCOMPARE(patch.type.size(), 1);
        QCOMPARE(patch.type.value(QStringLiteral("body")).toDouble(), 14.0);

        // #RGBA 4-digit hex expands alpha properly.
        const ThemeTokenPatch shortAlpha = normalizeThemeTokens({{QStringLiteral("accent"), QStringLiteral("#f0a8")}});
        QVERIFY(shortAlpha.valid);
        QVERIFY(shortAlpha.accent.has_value());
        QCOMPARE(shortAlpha.accent->red(), 0xFF);
        QCOMPARE(shortAlpha.accent->green(), 0x00);
        QCOMPARE(shortAlpha.accent->blue(), 0xAA);
        QCOMPARE(shortAlpha.accent->alpha(), 0x88);

        // All-invalid tokens produce valid == false.
        const ThemeTokenPatch invalid = normalizeThemeTokens({
            {QStringLiteral("accent"), QStringLiteral("blue")},
            {QStringLiteral("dark"), 1},
            {QStringLiteral("fontFamily"), QStringLiteral("")},
        });
        QVERIFY(!invalid.valid);
    }

    void circuitBreakerAndRecovery() {
        PluginRegistry reg;

        PluginManifest builtin;
        builtin.id = QStringLiteral("lerp.core");
        builtin.name = QStringLiteral("Core");
        builtin.version = QStringLiteral("1.0.0");
        builtin.kinds = {PluginKind::Service};
        reg.registerBuiltinManifest(builtin);

        reg.setPolicyState({QStringLiteral("org.example.flaky"), QStringLiteral("org.example.slow")},
                           {}, {}, {});
        reg.ingestScannedRows({
            makeScannedRow(QStringLiteral("/user/flaky"),
                           makeValidManifestJson(QStringLiteral("org.example.flaky")), false),
            makeScannedRow(QStringLiteral("/user/slow"),
                           makeValidManifestJson(QStringLiteral("org.example.slow")), false),
        });

        QSignalSpy unhealthySpy(&reg, &PluginRegistry::pluginTrippedUnhealthy);

        // 4 errors within 60s -> stays healthy.
        for (int i = 0; i < 4; ++i) {
            QVERIFY(!reg.recordError(QStringLiteral("org.example.flaky"),
                                     QStringLiteral("err-%1").arg(i),
                                     false,
                                     1000 + i * 1000));
            const PluginDescriptor* d = reg.find(u"org.example.flaky");
            QVERIFY(d != nullptr);
            QVERIFY(!d->unhealthy);
            QVERIFY(d->enabled);
        }
        QCOMPARE(unhealthySpy.count(), 0);

        // 5th error within 60s -> trips circuit breaker!
        QVERIFY(reg.recordError(QStringLiteral("org.example.flaky"),
                                QStringLiteral("boom"),
                                false,
                                5000));
        QCOMPARE(unhealthySpy.count(), 1);
        {
            const PluginDescriptor* d = reg.find(u"org.example.flaky");
            QVERIFY(d != nullptr);
            QVERIFY(d->unhealthy);
            QVERIFY(!d->enabled);
            QVERIFY(d->error.startsWith(QStringLiteral("unhealthy: ")));
            QCOMPARE(d->errorHistory.size(), 5);
            QCOMPARE(d->revision, 1);
        }

        // Recovery via clearErrorsAndBumpRevision.
        reg.clearErrorsAndBumpRevision(QStringLiteral("org.example.flaky"));
        {
            const PluginDescriptor* d = reg.find(u"org.example.flaky");
            QVERIFY(d != nullptr);
            QVERIFY(!d->unhealthy);
            QVERIFY(d->enabled);
            QVERIFY(d->error.isEmpty());
            QVERIFY(d->errorHistory.isEmpty());
            QCOMPARE(d->revision, 2);
        }

        // 5 errors spread across > 60s window must stay healthy.
        for (int i = 0; i < 5; ++i) {
            QVERIFY(!reg.recordError(QStringLiteral("org.example.slow"),
                                     QStringLiteral("slow-%1").arg(i),
                                     false,
                                     static_cast<qint64>(i) * 20'000));
        }
        QVERIFY(!reg.find(u"org.example.slow")->unhealthy);
        QVERIFY(reg.find(u"org.example.slow")->enabled);

        // Builtin plugins do NOT trip unhealthy even after 6 rapid errors (and history caps at 10).
        for (int i = 0; i < 12; ++i) {
            QVERIFY(!reg.recordError(QStringLiteral("lerp.core"),
                                     QStringLiteral("b-%1").arg(i),
                                     false,
                                     1000 + i * 100));
        }
        const PluginDescriptor* coreDesc = reg.find(u"lerp.core");
        QVERIFY(coreDesc != nullptr);
        QVERIFY(!coreDesc->unhealthy);
        QVERIFY(coreDesc->enabled);
        QCOMPARE(coreDesc->errorHistory.size(), kMaxErrorHistory);
        QCOMPARE(coreDesc->errorHistory.first(), QStringLiteral("b-2"));
        QCOMPARE(coreDesc->errorHistory.last(), QStringLiteral("b-11"));
    }

    void nativeSoDynamicLoading() {
        const QString soPath = QStringLiteral(LERP_TEST_NATIVE_PLUGIN_PATH);
        QVERIFY2(QFileInfo::exists(soPath), qPrintable(soPath));

        QLibrary lib(soPath);
        QVERIFY2(lib.load(), qPrintable(lib.errorString()));

        auto abiInfoFn = reinterpret_cast<AbiInfoFn>(lib.resolve("lerp_plugin_abi_info"));
        auto createFn = reinterpret_cast<CreatePluginFn>(lib.resolve("lerp_plugin_create"));
        auto destroyFn = reinterpret_cast<DestroyPluginFn>(lib.resolve("lerp_plugin_destroy"));

        QVERIFY(createFn != nullptr);
        QVERIFY(destroyFn != nullptr);
        QVERIFY(abiInfoFn != nullptr);
        const auto abi = abiInfoFn();
        QCOMPARE(abi.abiVersion, kPluginAbiVersion);
        QCOMPARE(abi.qtMajor, std::uint32_t(QT_VERSION_MAJOR));
        QCOMPARE(abi.qtMinor, std::uint32_t(QT_VERSION_MINOR));
        QCOMPARE(abi.apiSignature, kPluginApiSignature);

        IPlugin* plugin = createFn();
        QVERIFY(plugin != nullptr);

        MockPluginContext ctx(QStringLiteral("test.sample-native"));
        QVERIFY(plugin->onLoad(&ctx));

        // Commands
        const auto cmds = plugin->commands();
        QCOMPARE(cmds.size(), 1);
        QCOMPARE(cmds[0].id, QStringLiteral("ping"));
        QVERIFY(!cmds[0].title.isEmpty());
        QVERIFY(plugin->runCommand(QStringLiteral("ping")));
        QCOMPARE(ctx.getShared(QStringLiteral("pings"), 0).toInt(), 1);

        // Control tile
        const auto tileBefore = plugin->controlTileState();
        QCOMPARE(tileBefore.pluginId, QStringLiteral("test.sample-native"));
        QCOMPARE(tileBefore.active, false);
        plugin->toggleControlTile();
        const auto tileAfter = plugin->controlTileState();
        QCOMPARE(tileAfter.active, true);
        QVERIFY(hasChange(ctx.lastChangeMask, PluginChange::ControlTile));

        plugin->setControlTileValue(0.6);
        QCOMPARE(plugin->controlTileState().value, 0.6);

        // Search provider
        const auto hits = plugin->searchQuery(QStringLiteral("sample"));
        QCOMPARE(hits.size(), 1);
        QCOMPARE(hits[0].id, QStringLiteral("sample-result"));
        QVERIFY(plugin->activateSearchResult(QStringLiteral("sample-result"), {}));
        QCOMPARE(ctx.getShared(QStringLiteral("lastSearchResult"), {}).toString(),
                 QStringLiteral("sample-result"));
        QVERIFY(plugin->searchQuery(QStringLiteral("unrelated-query")).isEmpty());

        // Bar widget
        const auto bar = plugin->barWidgetState();
        QCOMPARE(bar.text, QStringLiteral("Sample"));
        QVERIFY(bar.visible);
        QVERIFY(bar.active);

        // Menu items
        const auto menu = plugin->menuItems();
        QCOMPARE(menu.size(), 3);
        QCOMPARE(menu[0].id, QStringLiteral("toggle"));
        QVERIFY(menu[0].checked);
        QVERIFY(menu[1].separator);
        QCOMPARE(menu[2].id, QStringLiteral("ping"));
        QVERIFY(plugin->runMenuItem(QStringLiteral("toggle")));
        QCOMPARE(plugin->controlTileState().active, false);

        // Service & theme
        plugin->startService();
        QVERIFY(plugin->isServiceRunning());
        QCOMPARE(plugin->serviceStatus().value(QStringLiteral("running")).toBool(), true);
        plugin->stopService();
        QVERIFY(!plugin->isServiceRunning());

        const auto theme = plugin->themeTokens();
        QVERIFY(theme.valid);
        QVERIFY(theme.accent.has_value());

        plugin->onUnload();
        destroyFn(plugin);
        QVERIFY(lib.unload());
    }
};

QTEST_MAIN(TstPluginRegistry)
#include "tst_plugin_registry.moc"

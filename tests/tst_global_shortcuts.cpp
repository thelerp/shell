#include "platform/GlobalShortcuts.hpp"

#include <QSet>
#include <QSignalSpy>
#include <QStringList>
#include <QTest>

using namespace lerp::shell;

class TestGlobalShortcuts : public QObject {
    Q_OBJECT

private slots:
    void defaultShellBindingsCompleteAndUnique();
    void offscreenStartStopAndSyncSafety();
};

void TestGlobalShortcuts::defaultShellBindingsCompleteAndUnique() {
    const auto& bindings = GlobalShortcuts::defaultShellBindings();

    const QStringList expectedIds = {
        QStringLiteral("spotlight"),
        QStringLiteral("apps-grid"),
        QStringLiteral("apps-grid-close"),
        QStringLiteral("notifications-toggle"),
        QStringLiteral("mission-control"),
        QStringLiteral("app-expose"),
        QStringLiteral("overview-close"),
        QStringLiteral("clipboard"),
        QStringLiteral("emoji"),
        QStringLiteral("settings"),
        QStringLiteral("bar-toggle"),
        QStringLiteral("wallpapers"),
        QStringLiteral("screenshot-region"),
        QStringLiteral("force-quit"),
        QStringLiteral("switcher-next"),
        QStringLiteral("switcher-prev"),
        QStringLiteral("switcher-commit"),
        QStringLiteral("switcher-commit-now"),
        QStringLiteral("switcher-cancel"),
        QStringLiteral("gesture-volume-up"),
        QStringLiteral("gesture-volume-down"),
        QStringLiteral("hardware-volume-up"),
        QStringLiteral("hardware-volume-down"),
        QStringLiteral("hardware-power-button"),
        QStringLiteral("hardware-mute"),
        QStringLiteral("hardware-mic-mute"),
        QStringLiteral("hardware-brightness-up"),
        QStringLiteral("hardware-brightness-down"),
        QStringLiteral("hardware-keyboard-up"),
        QStringLiteral("hardware-keyboard-down"),
        QStringLiteral("media-play-pause"),
        QStringLiteral("media-pause"),
        QStringLiteral("media-next"),
        QStringLiteral("media-previous"),
    };

    QCOMPARE(expectedIds.size(), 34);
    QCOMPARE(bindings.size(), expectedIds.size());

    QSet<QString> seen;
    for (const auto& spec : bindings) {
        QVERIFY2(!spec.id.isEmpty(), "Shortcut id must not be empty");
        QVERIFY2(!spec.description.isEmpty(), qPrintable(QStringLiteral("Missing description for ") + spec.id));
        QVERIFY2(!seen.contains(spec.id), qPrintable(QStringLiteral("Duplicate shortcut id: ") + spec.id));
        seen.insert(spec.id);
    }

    for (const QString& expectedId : expectedIds) {
        QVERIFY2(seen.contains(expectedId), qPrintable(QStringLiteral("Missing expected shortcut id: ") + expectedId));
    }
}

void TestGlobalShortcuts::offscreenStartStopAndSyncSafety() {
    GlobalShortcuts gs;
    QSignalSpy availSpy(&gs, &GlobalShortcuts::availableChanged);
    QSignalSpy trigSpy(&gs, &GlobalShortcuts::triggered);

    QVERIFY(!gs.isAvailable());
    QVERIFY(!gs.start());
    QVERIFY(!gs.isAvailable());
    QCOMPARE(availSpy.count(), 0);

    gs.registerDefaultShellShortcuts();
    gs.syncAppShortcuts(QStringLiteral("lerp-gs"), {
        {QStringLiteral("portal-action-1"), QStringLiteral("Portal Action 1"), QStringLiteral("Super+P")},
        {QStringLiteral("portal-action-2"), QStringLiteral("Portal Action 2"), {}},
    });
    gs.syncAppShortcuts(QStringLiteral("lerp-gs"), {});
    gs.syncAppShortcuts({}, {{QStringLiteral("ignored"), QStringLiteral("Ignored"), {}}});

    gs.stop();
    gs.stop();
    QVERIFY(!gs.isAvailable());
    QCOMPARE(availSpy.count(), 0);
    QCOMPARE(trigSpy.count(), 0);
}

QTEST_MAIN(TestGlobalShortcuts)
#include "tst_global_shortcuts.moc"

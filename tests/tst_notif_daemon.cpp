#include "overlays/NotificationGrouping.hpp"
#include "platform/NotifDaemon.hpp"

#include <QColor>
#include <QSignalSpy>
#include <QSize>
#include <QTest>

using namespace lerp::shell;

class TestNotifDaemon : public QObject {
    Q_OBJECT

private slots:
    void pushAndHintsAndTimeouts();
    void replacesIdUpdatesInPlaceAndResetsTimer();
    void dismissAndCloseNotification();
    void invokeActionResidentAndNonResident();
    void dndSuppressionAndCriticalBypass();
    void mutedAppsMatchingAndSuppression();
    void lockScreenNotificationSuppression();
    void transientAndHistoryCapAndRemoval();
    void activeToastCap();
    void expiryTimerAutoClosesTimedToasts();
    void decodeImageDataRgbAndRgbaAndInvalid();
    void removeHistoryIdsBatchEmitsOnce();
    void notificationGroupingCollapseExpandAndFallbackKeys();
    void backdropMaskFeatheringAndSolidEdges();
};

void TestNotifDaemon::pushAndHintsAndTimeouts() {
    NotifDaemon daemon;
    QSignalSpy toastSpy(&daemon, &NotifDaemon::toastsChanged);
    QSignalSpy historySpy(&daemon, &NotifDaemon::historyChanged);

    const QVariantMap hints1{
        {QStringLiteral("urgency"), static_cast<uchar>(0)},
        {QStringLiteral("image-path"), QStringLiteral("/tmp/pic.png")},
    };
    const quint32 id1 = daemon.pushNotification(
        QStringLiteral("Mail"), 0, QStringLiteral("mail-unread"), QStringLiteral("New message"),
        QStringLiteral("Hello from Lerp"),
        {QStringLiteral("default"), QStringLiteral("Open"), QStringLiteral("reply"),
         QStringLiteral("Reply")},
        hints1, -1);

    QCOMPARE(id1, 1U);
    QCOMPARE(toastSpy.count(), 1);
    QCOMPARE(historySpy.count(), 1);
    QCOMPARE(daemon.activeToasts().size(), 1);
    QCOMPARE(daemon.history().size(), 1);

    const NotificationItem& first = daemon.activeToasts().front();
    QCOMPARE(first.id, id1);
    QCOMPARE(first.appName, QStringLiteral("Mail"));
    QCOMPARE(first.appIcon, QStringLiteral("mail-unread"));
    QCOMPARE(first.summary, QStringLiteral("New message"));
    QCOMPARE(first.body, QStringLiteral("Hello from Lerp"));
    QCOMPARE(first.urgency, 0);
    QCOMPARE(first.timeoutMs, NotifDaemon::kDefaultTimeoutMs);
    QCOMPARE(first.imagePath, QStringLiteral("/tmp/pic.png"));
    QVERIFY(first.timestampMs > 0);
    QCOMPARE(first.actions.size(), 2);
    QCOMPARE(first.actions[0], (NotifAction{QStringLiteral("default"), QStringLiteral("Open")}));
    QCOMPARE(first.actions[1], (NotifAction{QStringLiteral("reply"), QStringLiteral("Reply")}));

    // Timeout clamping: below min -> 1000, above max -> 60000, 0 -> persistent, critical default -> 0
    const quint32 idShort = daemon.pushNotification(
        QStringLiteral("App"), 0, {}, QStringLiteral("Short"), {}, {}, {}, 100);
    QCOMPARE(daemon.activeToasts().front().id, idShort);
    QCOMPARE(daemon.activeToasts().front().timeoutMs, NotifDaemon::kMinTimeoutMs);

    const quint32 idLong = daemon.pushNotification(
        QStringLiteral("App"), 0, {}, QStringLiteral("Long"), {}, {}, {}, 999999);
    QCOMPARE(daemon.activeToasts().front().id, idLong);
    QCOMPARE(daemon.activeToasts().front().timeoutMs, NotifDaemon::kMaxTimeoutMs);

    const QVariantMap critHints{
        {QStringLiteral("urgency"), 2},
        {QStringLiteral("image_path"), QStringLiteral("file:///tmp/crit.png")},
    };
    const quint32 idCrit = daemon.pushNotification(
        QStringLiteral("Sys"), 0, {}, QStringLiteral("Critical"), {}, {}, critHints, -1);
    QCOMPARE(daemon.activeToasts().front().id, idCrit);
    QCOMPARE(daemon.activeToasts().front().urgency, 2);
    QCOMPARE(daemon.activeToasts().front().timeoutMs, 0);
    QCOMPARE(daemon.activeToasts().front().imagePath, QStringLiteral("file:///tmp/crit.png"));
}

void TestNotifDaemon::replacesIdUpdatesInPlaceAndResetsTimer() {
    NotifDaemon daemon;
    const quint32 id1 = daemon.pushNotification(
        QStringLiteral("Player"), 0, {}, QStringLiteral("Track 1"), QStringLiteral("Artist A"), {},
        {}, 1000);
    const quint32 id2 = daemon.pushNotification(
        QStringLiteral("Chat"), 0, {}, QStringLiteral("Ping"), QStringLiteral("Hi"), {}, {}, 0);

    // Newest first: [id2, id1]
    QCOMPARE(daemon.activeToasts().size(), 2);
    QCOMPARE(daemon.activeToasts()[0].id, id2);
    QCOMPARE(daemon.activeToasts()[1].id, id1);

    // Replace id1 in place and make it persistent (timeout 0).
    const quint32 replaced = daemon.pushNotification(
        QStringLiteral("Player"), id1, {}, QStringLiteral("Track 2"), QStringLiteral("Artist B"),
        {}, {}, 0);

    QCOMPARE(replaced, id1);
    QCOMPARE(daemon.activeToasts().size(), 2);
    QCOMPARE(daemon.activeToasts()[0].id, id2);
    QCOMPARE(daemon.activeToasts()[1].id, id1);
    QCOMPARE(daemon.activeToasts()[1].summary, QStringLiteral("Track 2"));
    QCOMPARE(daemon.activeToasts()[1].body, QStringLiteral("Artist B"));
    QCOMPARE(daemon.activeToasts()[1].timeoutMs, 0);

    QCOMPARE(daemon.history().size(), 2);
    QCOMPARE(daemon.history()[1].id, id1);
    QCOMPARE(daemon.history()[1].summary, QStringLiteral("Track 2"));

    // Next allocated ID must not collide.
    const quint32 id3 = daemon.pushNotification(
        QStringLiteral("App"), 0, {}, QStringLiteral("Next"), {}, {}, {}, 0);
    QVERIFY(id3 != id1 && id3 != id2);
}

void TestNotifDaemon::dismissAndCloseNotification() {
    NotifDaemon daemon;
    QSignalSpy toastSpy(&daemon, &NotifDaemon::toastsChanged);
    QSignalSpy closedSpy(&daemon, &NotifDaemon::notificationClosed);

    const quint32 id1 = daemon.pushNotification(
        QStringLiteral("App"), 0, {}, QStringLiteral("One"), {}, {}, {}, 0);
    const quint32 id2 = daemon.pushNotification(
        QStringLiteral("App"), 0, {}, QStringLiteral("Two"), {}, {}, {}, 0);
    toastSpy.clear();

    // dismissToast removes from active toasts, keeps in history, emits reason 2.
    daemon.dismissToast(id1);
    QCOMPARE(daemon.activeToasts().size(), 1);
    QCOMPARE(daemon.activeToasts().front().id, id2);
    QCOMPARE(daemon.history().size(), 2);
    QCOMPARE(toastSpy.count(), 1);
    QCOMPARE(closedSpy.count(), 1);
    QCOMPARE(closedSpy.at(0).at(0).toUInt(), id1);
    QCOMPARE(closedSpy.at(0).at(1).toUInt(), NotifDaemon::kReasonDismissed);

    // Repeating dismissToast on already-dismissed ID is a no-op.
    daemon.dismissToast(id1);
    QCOMPARE(closedSpy.count(), 1);

    // closeNotification removes from active toasts and emits reason 3.
    daemon.closeNotification(id2);
    QVERIFY(daemon.activeToasts().isEmpty());
    QCOMPARE(closedSpy.count(), 2);
    QCOMPARE(closedSpy.at(1).at(0).toUInt(), id2);
    QCOMPARE(closedSpy.at(1).at(1).toUInt(), NotifDaemon::kReasonClosed);
}

void TestNotifDaemon::invokeActionResidentAndNonResident() {
    NotifDaemon daemon;
    QSignalSpy actionSpy(&daemon, &NotifDaemon::actionInvoked);
    QSignalSpy closedSpy(&daemon, &NotifDaemon::notificationClosed);

    const quint32 normalId = daemon.pushNotification(
        QStringLiteral("Chat"), 0, {}, QStringLiteral("Msg"), {},
        {QStringLiteral("reply"), QStringLiteral("Reply")}, {}, 0);

    const quint32 residentId = daemon.pushNotification(
        QStringLiteral("Music"), 0, {}, QStringLiteral("Playing"), {},
        {QStringLiteral("next"), QStringLiteral("Next")},
        {{QStringLiteral("resident"), true}}, 0);

    // Non-resident: emits actionInvoked and dismisses toast (reason 2).
    daemon.invokeAction(normalId, QStringLiteral("reply"));
    QCOMPARE(actionSpy.count(), 1);
    QCOMPARE(actionSpy.at(0).at(0).toUInt(), normalId);
    QCOMPARE(actionSpy.at(0).at(1).toString(), QStringLiteral("reply"));
    QCOMPARE(closedSpy.count(), 1);
    QCOMPARE(closedSpy.at(0).at(0).toUInt(), normalId);
    QCOMPARE(closedSpy.at(0).at(1).toUInt(), NotifDaemon::kReasonDismissed);
    QCOMPARE(daemon.activeToasts().size(), 1);
    QCOMPARE(daemon.activeToasts().front().id, residentId);

    // Resident: emits actionInvoked and keeps toast visible.
    daemon.invokeAction(residentId, QStringLiteral("next"));
    QCOMPARE(actionSpy.count(), 2);
    QCOMPARE(actionSpy.at(1).at(0).toUInt(), residentId);
    QCOMPARE(actionSpy.at(1).at(1).toString(), QStringLiteral("next"));
    QCOMPARE(closedSpy.count(), 1);
    QCOMPARE(daemon.activeToasts().size(), 1);
    QCOMPARE(daemon.activeToasts().front().id, residentId);
}

void TestNotifDaemon::dndSuppressionAndCriticalBypass() {
    NotifDaemon daemon;
    QSignalSpy dndSpy(&daemon, &NotifDaemon::dndChanged);
    QSignalSpy toastSpy(&daemon, &NotifDaemon::toastsChanged);
    QSignalSpy historySpy(&daemon, &NotifDaemon::historyChanged);

    QVERIFY(!daemon.dnd());
    daemon.setDnd(true);
    QVERIFY(daemon.dnd());
    QCOMPARE(dndSpy.count(), 1);
    QCOMPARE(dndSpy.at(0).at(0).toBool(), true);

    // Normal notification suppressed from toasts, still recorded in history.
    const quint32 normalId = daemon.pushNotification(
        QStringLiteral("App"), 0, {}, QStringLiteral("Normal"), {}, {},
        {{QStringLiteral("urgency"), 1}}, 0);
    QVERIFY(daemon.activeToasts().isEmpty());
    QCOMPARE(toastSpy.count(), 0);
    QCOMPARE(historySpy.count(), 1);
    QCOMPARE(daemon.history().size(), 1);
    QCOMPARE(daemon.history().front().id, normalId);

    // Critical notification bypasses DND.
    const quint32 critId = daemon.pushNotification(
        QStringLiteral("Battery"), 0, {}, QStringLiteral("Battery Low"), {}, {},
        {{QStringLiteral("urgency"), 2}}, -1);
    QCOMPARE(daemon.activeToasts().size(), 1);
    QCOMPARE(daemon.activeToasts().front().id, critId);
    QCOMPARE(toastSpy.count(), 1);
    QCOMPARE(daemon.history().size(), 2);
}

void TestNotifDaemon::mutedAppsMatchingAndSuppression() {
    // Helper matching: case-insensitive, whitespace-trimmed, .desktop stripped on both sides.
    QVERIFY(!NotifDaemon::isAppMuted(QStringLiteral("Firefox"), {}, {}));
    QVERIFY(NotifDaemon::isAppMuted(
        QStringLiteral("Firefox"), {}, {QStringLiteral("firefox.desktop")}));
    QVERIFY(NotifDaemon::isAppMuted(
        QStringLiteral("  DISCORD.DESKTOP "), {}, {QStringLiteral("  discord  ")}));
    QVERIFY(NotifDaemon::isAppMuted(
        QStringLiteral("Mozilla Firefox"),
        QStringLiteral("org.mozilla.firefox.desktop"),
        {QStringLiteral("  ORG.MOZILLA.FIREFOX  ")}));
    QVERIFY(NotifDaemon::isAppMuted(
        QStringLiteral("Slack"),
        QStringLiteral("com.slack.Slack"),
        {QStringLiteral("com.slack.slack.desktop")}));
    QVERIFY(!NotifDaemon::isAppMuted(
        QStringLiteral("Firefox"), {}, {QStringLiteral("fire")}));
    QVERIFY(!NotifDaemon::isAppMuted(
        QString(), QString(), {QStringLiteral(""), QStringLiteral("   "), QStringLiteral(".desktop")}));

    NotifDaemon daemon;
    QSignalSpy mutedSpy(&daemon, &NotifDaemon::mutedAppsChanged);
    QSignalSpy toastSpy(&daemon, &NotifDaemon::toastsChanged);
    QSignalSpy historySpy(&daemon, &NotifDaemon::historyChanged);

    daemon.setMutedApps({QStringLiteral("  Discord.desktop "), QStringLiteral("org.mozilla.firefox")});
    QCOMPARE(mutedSpy.count(), 1);

    // Muted via appName: no popup toast, still recorded in notification history.
    const quint32 discordId = daemon.pushNotification(
        QStringLiteral("Discord"), 0, {}, QStringLiteral("DM"), QStringLiteral("Hey"), {}, {}, 0);
    QVERIFY(daemon.activeToasts().isEmpty());
    QCOMPARE(toastSpy.count(), 0);
    QCOMPARE(historySpy.count(), 1);
    QCOMPARE(daemon.history().front().id, discordId);

    // Muted via desktop-entry hint (with .desktop suffix): suppressed from toasts, kept in history.
    const quint32 ffId = daemon.pushNotification(
        QStringLiteral("Browser"), 0, {}, QStringLiteral("Download done"), {}, {},
        {{QStringLiteral("desktop-entry"), QStringLiteral("ORG.MOZILLA.FIREFOX.desktop")}}, 0);
    QVERIFY(daemon.activeToasts().isEmpty());
    QCOMPARE(toastSpy.count(), 0);
    QCOMPARE(historySpy.count(), 2);
    QCOMPARE(daemon.history().front().id, ffId);
    QCOMPARE(daemon.history().front().desktopEntry, QStringLiteral("ORG.MOZILLA.FIREFOX.desktop"));

    // Non-muted app still shows popup toast normally.
    const quint32 mailId = daemon.pushNotification(
        QStringLiteral("Mail"), 0, {}, QStringLiteral("Hello"), {}, {},
        {{QStringLiteral("desktop-entry"), QStringLiteral("org.lerp.Mail")}}, 0);
    QCOMPARE(daemon.activeToasts().size(), 1);
    QCOMPARE(daemon.activeToasts().front().id, mailId);
    QCOMPARE(toastSpy.count(), 1);
    QCOMPARE(daemon.history().size(), 3);
}

void TestNotifDaemon::lockScreenNotificationSuppression() {
    NotifDaemon daemon;
    QSignalSpy toastSpy(&daemon, &NotifDaemon::toastsChanged);

    QVERIFY(!daemon.screenLocked());
    QVERIFY(daemon.lockScreenNotifications());

    // Locked + lockScreenNotifications enabled -> toast still allowed.
    daemon.setScreenLocked(true);
    const quint32 allowedId = daemon.pushNotification(
        QStringLiteral("Mail"), 0, {}, QStringLiteral("Allowed on lock"), {}, {}, {}, 0);
    QCOMPARE(daemon.activeToasts().size(), 1);
    QCOMPARE(daemon.activeToasts().front().id, allowedId);
    QCOMPARE(toastSpy.count(), 1);

    // Locked + lockScreenNotifications disabled -> suppresses popups (even critical), keeps history.
    daemon.setLockScreenNotifications(false);
    toastSpy.clear();
    const quint32 suppressedId = daemon.pushNotification(
        QStringLiteral("Chat"), 0, {}, QStringLiteral("Private msg"), {}, {},
        {{QStringLiteral("urgency"), 2}}, 0);
    QCOMPARE(daemon.activeToasts().size(), 1);
    QCOMPARE(daemon.activeToasts().front().id, allowedId);
    QCOMPARE(toastSpy.count(), 0);
    QCOMPARE(daemon.history().front().id, suppressedId);

    // Unlocked + lockScreenNotifications disabled -> popups resume normally.
    daemon.setScreenLocked(false);
    const quint32 unlockedId = daemon.pushNotification(
        QStringLiteral("Chat"), 0, {}, QStringLiteral("After unlock"), {}, {}, {}, 0);
    QCOMPARE(daemon.activeToasts().size(), 2);
    QCOMPARE(daemon.activeToasts().front().id, unlockedId);
    QCOMPARE(toastSpy.count(), 1);

    // External lock probe also suppresses when lockScreenNotifications is false.
    bool probeLocked = true;
    daemon.setScreenLockProbe([&probeLocked]() { return probeLocked; });
    toastSpy.clear();
    const quint32 probedId = daemon.pushNotification(
        QStringLiteral("Chat"), 0, {}, QStringLiteral("Probed lock"), {}, {}, {}, 0);
    QCOMPARE(toastSpy.count(), 0);
    QCOMPARE(daemon.history().front().id, probedId);

    probeLocked = false;
    const quint32 unprobedId = daemon.pushNotification(
        QStringLiteral("Chat"), 0, {}, QStringLiteral("Probed unlock"), {}, {}, {}, 0);
    QCOMPARE(toastSpy.count(), 1);
    QCOMPARE(daemon.activeToasts().front().id, unprobedId);
}

void TestNotifDaemon::transientAndHistoryCapAndRemoval() {
    NotifDaemon daemon;

    // Transient notification shows in active toasts but is NOT saved to history.
    const quint32 transientId = daemon.pushNotification(
        QStringLiteral("Volume"), 0, {}, QStringLiteral("80%"), {}, {},
        {{QStringLiteral("transient"), true}}, 0);
    QCOMPARE(daemon.activeToasts().size(), 1);
    QCOMPARE(daemon.activeToasts().front().id, transientId);
    QVERIFY(daemon.history().isEmpty());

    // Push 65 persistent-history items -> capped at 60, newest first.
    quint32 lastId = 0;
    for (int i = 0; i < 65; ++i) {
        lastId = daemon.pushNotification(
            QStringLiteral("Batch"), 0, {}, QStringLiteral("Item %1").arg(i), {}, {}, {}, 0);
    }
    QCOMPARE(daemon.history().size(), NotifDaemon::kMaxHistory);
    QCOMPARE(daemon.history().front().id, lastId);
    QCOMPARE(daemon.history().front().summary, QStringLiteral("Item 64"));
    QCOMPARE(daemon.history().back().summary, QStringLiteral("Item 5"));

    // removeHistory removes a single entry.
    daemon.removeHistory(lastId);
    QCOMPARE(daemon.history().size(), NotifDaemon::kMaxHistory - 1);
    QCOMPARE(daemon.history().front().summary, QStringLiteral("Item 63"));

    // clearHistory empties history.
    daemon.clearHistory();
    QVERIFY(daemon.history().isEmpty());
}

void TestNotifDaemon::activeToastCap() {
    NotifDaemon daemon;
    quint32 lastId = 0;
    for (int i = 0; i < 6; ++i) {
        lastId = daemon.pushNotification(
            QStringLiteral("App"), 0, {}, QStringLiteral("Toast %1").arg(i), {}, {}, {}, 0);
    }
    QCOMPARE(daemon.activeToasts().size(), NotifDaemon::kMaxActiveToasts);
    QCOMPARE(daemon.activeToasts().front().id, lastId);
    QCOMPARE(daemon.activeToasts().front().summary, QStringLiteral("Toast 5"));
    QCOMPARE(daemon.activeToasts().back().summary, QStringLiteral("Toast 2"));
}

void TestNotifDaemon::expiryTimerAutoClosesTimedToasts() {
    NotifDaemon daemon;
    QSignalSpy closedSpy(&daemon, &NotifDaemon::notificationClosed);

    const quint32 persistentId = daemon.pushNotification(
        QStringLiteral("App"), 0, {}, QStringLiteral("Sticky"), {}, {}, {}, 0);
    const quint32 timedId = daemon.pushNotification(
        QStringLiteral("App"), 0, {}, QStringLiteral("Brief"), {}, {}, {}, 1000);

    QCOMPARE(daemon.activeToasts().size(), 2);

    QTRY_COMPARE_WITH_TIMEOUT(closedSpy.count(), 1, 2500);
    QCOMPARE(closedSpy.at(0).at(0).toUInt(), timedId);
    QCOMPARE(closedSpy.at(0).at(1).toUInt(), NotifDaemon::kReasonExpired);

    // Persistent toast remains active; expired toast stays in history.
    QCOMPARE(daemon.activeToasts().size(), 1);
    QCOMPARE(daemon.activeToasts().front().id, persistentId);
    QCOMPARE(daemon.history().size(), 2);
}

void TestNotifDaemon::decodeImageDataRgbAndRgbaAndInvalid() {
    // 2x2 RGB with 2 bytes padding per row (rowstride = 8, minRowBytes = 6).
    QByteArray rgb;
    rgb.append("\xFF\x00\x00\x00\xFF\x00\xAA\xBB", 8); // row 0: red, green + pad
    rgb.append("\x00\x00\xFF\x10\x20\x30\xCC\xDD", 8); // row 1: blue, (16,32,48) + pad

    const QImage rgbImg = NotifDaemon::decodeImageData(2, 2, 8, false, 8, 3, rgb);
    QVERIFY(!rgbImg.isNull());
    QCOMPARE(rgbImg.size(), QSize(2, 2));
    QVERIFY(!rgbImg.hasAlphaChannel());
    QCOMPARE(rgbImg.pixelColor(0, 0), QColor(255, 0, 0, 255));
    QCOMPARE(rgbImg.pixelColor(1, 0), QColor(0, 255, 0, 255));
    QCOMPARE(rgbImg.pixelColor(0, 1), QColor(0, 0, 255, 255));
    QCOMPARE(rgbImg.pixelColor(1, 1), QColor(16, 32, 48, 255));

    // 2x2 RGBA with rowstride = 12 (8 pixel bytes + 4 padding bytes), last row unpadded.
    QByteArray rgba;
    rgba.append("\xFF\x00\x00\x80\x00\xFF\x00\xFF\x00\x00\x00\x00", 12);
    rgba.append("\x00\x00\xFF\x40\x12\x34\x56\x78", 8);

    const QImage rgbaImg = NotifDaemon::decodeImageData(2, 2, 12, true, 8, 4, rgba);
    QVERIFY(!rgbaImg.isNull());
    QCOMPARE(rgbaImg.size(), QSize(2, 2));
    QVERIFY(rgbaImg.hasAlphaChannel());
    QCOMPARE(rgbaImg.pixelColor(0, 0), QColor(255, 0, 0, 128));
    QCOMPARE(rgbaImg.pixelColor(1, 0), QColor(0, 255, 0, 255));
    QCOMPARE(rgbaImg.pixelColor(0, 1), QColor(0, 0, 255, 64));
    QCOMPARE(rgbaImg.pixelColor(1, 1), QColor(0x12, 0x34, 0x56, 0x78));

    // Invalid inputs must return null QImage.
    QVERIFY(NotifDaemon::decodeImageData(0, 2, 8, true, 8, 4, rgba).isNull());
    QVERIFY(NotifDaemon::decodeImageData(2, -1, 8, true, 8, 4, rgba).isNull());
    QVERIFY(NotifDaemon::decodeImageData(2, 2, 8, true, 16, 4, rgba).isNull());
    QVERIFY(NotifDaemon::decodeImageData(2, 2, 6, true, 8, 3, rgb).isNull());
    QVERIFY(NotifDaemon::decodeImageData(2, 2, 4, false, 8, 3, rgb).isNull());
    QVERIFY(NotifDaemon::decodeImageData(2, 2, 8, true, 8, 4, QByteArray(4, '\0')).isNull());
    QVERIFY(NotifDaemon::decodeImageHint(QVariant(42)).isNull());
}

void TestNotifDaemon::removeHistoryIdsBatchEmitsOnce() {
    NotifDaemon daemon;
    const quint32 id1 = daemon.pushNotification(QStringLiteral("Slack"), 0, {}, QStringLiteral("One"), {}, {}, {}, 0);
    const quint32 id2 = daemon.pushNotification(QStringLiteral("Mail"), 0, {}, QStringLiteral("Two"), {}, {}, {}, 0);
    const quint32 id3 = daemon.pushNotification(QStringLiteral("Slack"), 0, {}, QStringLiteral("Three"), {}, {}, {}, 0);

    QSignalSpy histSpy(&daemon, &NotifDaemon::historyChanged);
    daemon.removeHistoryIds({id1, id3, 9999U});
    QCOMPARE(histSpy.count(), 1);
    QCOMPARE(daemon.history().size(), 1);
    QCOMPARE(daemon.history().front().id, id2);

    // Non-matching or empty list must not emit.
    daemon.removeHistoryIds({});
    daemon.removeHistoryIds({12345U});
    QCOMPARE(histSpy.count(), 1);
}

void TestNotifDaemon::notificationGroupingCollapseExpandAndFallbackKeys() {
    QVector<NotificationItem> history;
    auto push = [&](quint32 id, const QString& app, const QString& summary) {
        NotificationItem it;
        it.id = id;
        it.appName = app;
        it.summary = summary;
        history.push_back(it);
    };

    // Newest-first order: Slack(10), Mail(9), Slack(8), empty-app(7), Slack(6), empty-app(5), Mail(4)
    push(10, QStringLiteral("Slack"), QStringLiteral("Newest Slack"));
    push(9, QStringLiteral("  Mail  "), QStringLiteral("Newest Mail"));
    push(8, QStringLiteral("Slack"), QStringLiteral("Middle Slack"));
    push(7, QStringLiteral("   "), QStringLiteral("Nameless A"));
    push(6, QStringLiteral("Slack"), QStringLiteral("Oldest Slack"));
    push(5, QString(), QStringLiteral("Nameless B"));
    push(4, QStringLiteral("Mail"), QStringLiteral("Older Mail"));

    // All collapsed: groups ordered by newest notification [Slack(3), Mail(2), #7(1), #5(1)].
    const QVector<NotificationDisplayRow> collapsed = buildNotificationDisplayRows(history, {});
    QCOMPARE(collapsed.size(), 4);

    QVERIFY(!collapsed[0].isHeader);
    QCOMPARE(collapsed[0].groupKey, QStringLiteral("Slack"));
    QCOMPARE(collapsed[0].item.id, 10U);
    QCOMPARE(collapsed[0].stackCount, 3);
    QCOMPARE(collapsed[0].stackLayers(), 2);
    QCOMPARE(collapsed[0].stackPeekHeight(), 19.0);
    QCOMPARE(collapsed[0].nids, (QVector<quint32>{10U, 8U, 6U}));

    QVERIFY(!collapsed[1].isHeader);
    QCOMPARE(collapsed[1].groupKey, QStringLiteral("Mail"));
    QCOMPARE(collapsed[1].item.id, 9U);
    QCOMPARE(collapsed[1].stackCount, 2);
    QCOMPARE(collapsed[1].stackLayers(), 1);
    QCOMPARE(collapsed[1].stackPeekHeight(), 10.0);
    QCOMPARE(collapsed[1].nids, (QVector<quint32>{9U, 4U}));

    // Empty app names do not collapse together; each gets its own "#<id>" key.
    QCOMPARE(collapsed[2].groupKey, QStringLiteral("#7"));
    QCOMPARE(collapsed[2].stackCount, 1);
    QCOMPARE(collapsed[2].stackLayers(), 0);
    QCOMPARE(collapsed[3].groupKey, QStringLiteral("#5"));
    QCOMPARE(collapsed[3].stackCount, 1);

    // Expand Slack only: header + 3 Slack items, followed by collapsed Mail and singletons.
    const QVector<NotificationDisplayRow> expanded =
        buildNotificationDisplayRows(history, {QStringLiteral("Slack"), QStringLiteral("#7")});
    QCOMPARE(expanded.size(), 7);

    QVERIFY(expanded[0].isHeader);
    QCOMPARE(expanded[0].groupKey, QStringLiteral("Slack"));
    QCOMPARE(expanded[0].stackCount, 3);
    QCOMPARE(expanded[0].stackLayers(), 0);
    QCOMPARE(expanded[0].nids, (QVector<quint32>{10U, 8U, 6U}));

    QVERIFY(!expanded[1].isHeader);
    QCOMPARE(expanded[1].item.id, 10U);
    QCOMPARE(expanded[1].stackCount, 1);
    QCOMPARE(expanded[1].nids, (QVector<quint32>{10U}));

    QCOMPARE(expanded[2].item.id, 8U);
    QCOMPARE(expanded[3].item.id, 6U);

    // Mail stays collapsed; single-item "#7" never emits a header even if present in expandedApps.
    QVERIFY(!expanded[4].isHeader);
    QCOMPARE(expanded[4].groupKey, QStringLiteral("Mail"));
    QCOMPARE(expanded[4].stackCount, 2);
    QVERIFY(!expanded[5].isHeader);
    QCOMPARE(expanded[5].groupKey, QStringLiteral("#7"));
    QVERIFY(!expanded[6].isHeader);
    QCOMPARE(expanded[6].groupKey, QStringLiteral("#5"));
}

void TestNotifDaemon::backdropMaskFeatheringAndSolidEdges() {
    const BackdropMaskEdges topEnd{.left = true, .bottom = true};
    const QImage mask = renderNotifBackdropMask(432, 320, topEnd);
    QVERIFY(!mask.isNull());
    QCOMPARE(mask.format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(mask.size(), QSize(108, 80));

    // Feathered borders taper to zero; anchored top/right borders stay solid.
    QCOMPARE(qAlpha(mask.pixel(0, 20)), 0);
    QCOMPARE(qAlpha(mask.pixel(60, mask.height() - 1)), 0);
    QVERIFY(qAlpha(mask.pixel(mask.width() - 1, 0)) >= 245);
    QVERIFY(qAlpha(mask.pixel(mask.width() - 1, 20)) >= 245);
    QVERIFY(qAlpha(mask.pixel(60, 0)) >= 245);

    const int leftOuter = qAlpha(mask.pixel(2, 20));
    const int leftMid = qAlpha(mask.pixel(8, 20));
    const int interior = qAlpha(mask.pixel(30, 20));
    QVERIFY(leftOuter < leftMid);
    QVERIFY(leftMid < interior);
    QVERIFY(interior >= 245);

    QVERIFY(renderNotifBackdropMask(0, 100, topEnd).isNull());
    QVERIFY(renderNotifBackdropMask(100, -5, topEnd).isNull());
}

QTEST_MAIN(TestNotifDaemon)
#include "tst_notif_daemon.moc"

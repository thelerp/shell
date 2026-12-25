#include "platform/PortalBridge.hpp"
#include "platform/PrivacyMonitor.hpp"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <sys/stat.h>

using namespace lerp::shell;

namespace {

bool readJsonLine(QLocalSocket& sock, QByteArray& buffer, QJsonObject& outObj, int timeoutMs = 2000) {
    const QDeadlineTimer deadline(timeoutMs);
    while (!deadline.hasExpired()) {
        const qsizetype nl = buffer.indexOf('\n');
        if (nl >= 0) {
            const QByteArray line = buffer.left(nl).trimmed();
            buffer.remove(0, nl + 1);
            QJsonParseError err{};
            const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
            if (err.error == QJsonParseError::NoError && doc.isObject()) {
                outObj = doc.object();
                return true;
            }
            return false;
        }
        QCoreApplication::processEvents();
        if (sock.bytesAvailable() > 0 || sock.waitForReadyRead(20)) {
            buffer.append(sock.readAll());
        }
    }
    return false;
}

void writeJsonLine(QLocalSocket& sock, const QJsonObject& obj) {
    QByteArray line = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    line.append('\n');
    sock.write(line);
    sock.flush();
}

QJsonObject makePwNode(int id, const QJsonObject& props) {
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("type"), QStringLiteral("PipeWire:Interface:Node")},
        {QStringLiteral("info"),
         QJsonObject{
             {QStringLiteral("props"), props},
         }},
    };
}

QJsonObject makePwLink(int id, int outputNodeId, int inputNodeId, const QString& state = QStringLiteral("active")) {
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("type"), QStringLiteral("PipeWire:Interface:Link")},
        {QStringLiteral("info"),
         QJsonObject{
             {QStringLiteral("output-node-id"), outputNodeId},
             {QStringLiteral("input-node-id"), inputNodeId},
             {QStringLiteral("state"), state},
         }},
    };
}

} // namespace

class TestPortalBridgeAndPrivacy : public QObject {
    Q_OBJECT

private slots:
    void portalSocketSetupAndStaleCleanup();
    void portalHelloSyncAndEventRoundTrip();
    void portalPromptResultsRoundTrip();
    void portalPartialReadsAndMultipleLines();
    void portalDisconnectOrphanCleanup();
    void privacyParsePwDump();
    void privacyRecordingAndDots();
};

void TestPortalBridgeAndPrivacy::portalSocketSetupAndStaleCleanup() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString subDir = dir.filePath(QStringLiteral("runtime"));
    const QString sockPath = subDir + QStringLiteral("/lerp-globalshortcuts.sock");

    QVERIFY(QDir().mkpath(subDir));
    {
        QFile stale(sockPath);
        QVERIFY(stale.open(QIODevice::WriteOnly));
        stale.write("stale");
    }

    PortalBridge bridge;
    QVERIFY(bridge.start(sockPath));
    QVERIFY(bridge.isListening());
    QCOMPARE(bridge.socketPath(), sockPath);

    struct stat dirSt {};
    QCOMPARE(::stat(subDir.toUtf8().constData(), &dirSt), 0);
    QCOMPARE(dirSt.st_mode & 0777, mode_t{0700});

    const QFileDevice::Permissions sockPerms = QFileInfo(sockPath).permissions();
    QVERIFY(sockPerms.testFlag(QFileDevice::ReadOwner));
    QVERIFY(sockPerms.testFlag(QFileDevice::WriteOwner));
    QVERIFY(!sockPerms.testFlag(QFileDevice::ReadGroup));
    QVERIFY(!sockPerms.testFlag(QFileDevice::ReadOther));
}

void TestPortalBridgeAndPrivacy::portalHelloSyncAndEventRoundTrip() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sockPath = dir.filePath(QStringLiteral("portal.sock"));

    PortalBridge bridge;
    QVERIFY(bridge.start(sockPath));

    QSignalSpy syncSpy(&bridge, &PortalBridge::bindingsSynced);

    QLocalSocket client;
    client.connectToServer(sockPath);
    QVERIFY(client.waitForConnected(2000));

    QByteArray clientBuf;
    QJsonObject hello;
    QVERIFY(readJsonLine(client, clientBuf, hello));
    QCOMPARE(hello.value(QStringLiteral("type")).toString(), QStringLiteral("hello"));

    const QJsonObject syncMsg{
        {QStringLiteral("type"), QStringLiteral("sync")},
        {QStringLiteral("bindings"),
         QJsonArray{
             QJsonObject{
                 {QStringLiteral("key"), QStringLiteral("toggle_mute")},
                 {QStringLiteral("appId"), QStringLiteral("com.example.Chat")},
                 {QStringLiteral("shortcutId"), QStringLiteral("mute")},
                 {QStringLiteral("description"), QStringLiteral("Toggle Mute")},
             },
         }},
    };
    writeJsonLine(client, syncMsg);

    QTRY_COMPARE_WITH_TIMEOUT(syncSpy.count(), 1, 2000);
    QCOMPARE(bridge.activeBindings().size(), 1);
    QCOMPARE(bridge.activeBindings().at(0).key, QStringLiteral("toggle_mute"));
    QCOMPARE(bridge.activeBindings().at(0).appId, QStringLiteral("com.example.Chat"));
    QCOMPARE(bridge.activeBindings().at(0).shortcutId, QStringLiteral("mute"));
    QCOMPARE(bridge.activeBindings().at(0).description, QStringLiteral("Toggle Mute"));

    QVERIFY(bridge.sendEvent(QStringLiteral("com.example.Chat"), QStringLiteral("mute"), true));

    QJsonObject eventMsg;
    QVERIFY(readJsonLine(client, clientBuf, eventMsg));
    QCOMPARE(eventMsg.value(QStringLiteral("type")).toString(), QStringLiteral("event"));
    QCOMPARE(eventMsg.value(QStringLiteral("appId")).toString(), QStringLiteral("com.example.Chat"));
    QCOMPARE(eventMsg.value(QStringLiteral("shortcutId")).toString(), QStringLiteral("mute"));
    QCOMPARE(eventMsg.value(QStringLiteral("pressed")).toBool(), true);
    QVERIFY(eventMsg.value(QStringLiteral("timestamp")).toInteger() > 0);
}

void TestPortalBridgeAndPrivacy::portalPromptResultsRoundTrip() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sockPath = dir.filePath(QStringLiteral("prompts.sock"));

    PortalBridge bridge;
    QVERIFY(bridge.start(sockPath));

    QSignalSpy screenSpy(&bridge, &PortalBridge::screenShareRequested);
    QSignalSpy appSpy(&bridge, &PortalBridge::appChooserRequested);
    QSignalSpy shotSpy(&bridge, &PortalBridge::screenshotRequested);
    QSignalSpy colorSpy(&bridge, &PortalBridge::pickColorRequested);
    QSignalSpy promptSpy(&bridge, &PortalBridge::promptRequested);
    QSignalSpy remoteSpy(&bridge, &PortalBridge::remotePromptRequested);
    QSignalSpy dialogSpy(&bridge, &PortalBridge::dialogPromptRequested);
    QSignalSpy closedSpy(&bridge, &PortalBridge::promptClosed);

    QLocalSocket client;
    client.connectToServer(sockPath);
    QVERIFY(client.waitForConnected(2000));
    QByteArray clientBuf;
    QJsonObject hello;
    QVERIFY(readJsonLine(client, clientBuf, hello));
    QCOMPARE(hello.value(QStringLiteral("type")).toString(), QStringLiteral("hello"));

    // 1. screencast_prompt -> screencast_result
    writeJsonLine(client,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("screencast_prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("sc-1")},
                      {QStringLiteral("appId"), QStringLiteral("obs")},
                  });
    QTRY_COMPARE_WITH_TIMEOUT(screenSpy.count(), 1, 2000);
    QCOMPARE(screenSpy.at(0).at(0).toJsonObject().value(QStringLiteral("requestId")).toString(),
             QStringLiteral("sc-1"));
    QVERIFY(bridge.sendScreenShareResult(
        QStringLiteral("sc-1"), true, QStringLiteral("screen:DP-1"), true));
    QJsonObject reply;
    QVERIFY(readJsonLine(client, clientBuf, reply));
    QCOMPARE(reply.value(QStringLiteral("type")).toString(), QStringLiteral("screencast_result"));
    QCOMPARE(reply.value(QStringLiteral("requestId")).toString(), QStringLiteral("sc-1"));
    QCOMPARE(reply.value(QStringLiteral("accepted")).toBool(), true);
    QCOMPARE(reply.value(QStringLiteral("selection")).toString(), QStringLiteral("screen:DP-1"));
    QCOMPARE(reply.value(QStringLiteral("remember")).toBool(), true);

    // 2. appchooser_prompt -> appchooser_result
    writeJsonLine(client,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("appchooser_prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("ac-1")},
                  });
    QTRY_COMPARE_WITH_TIMEOUT(appSpy.count(), 1, 2000);
    QVERIFY(bridge.sendAppChooserResult(
        QStringLiteral("ac-1"), true, QStringLiteral("firefox.desktop"), false));
    QVERIFY(readJsonLine(client, clientBuf, reply));
    QCOMPARE(reply.value(QStringLiteral("type")).toString(), QStringLiteral("appchooser_result"));
    QCOMPARE(reply.value(QStringLiteral("requestId")).toString(), QStringLiteral("ac-1"));
    QCOMPARE(reply.value(QStringLiteral("accepted")).toBool(), true);
    QCOMPARE(reply.value(QStringLiteral("appId")).toString(), QStringLiteral("firefox.desktop"));
    QCOMPARE(reply.value(QStringLiteral("remember")).toBool(), false);

    // 3. screenshot_prompt -> screenshot_result
    writeJsonLine(client,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("screenshot_prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("ss-1")},
                  });
    QTRY_COMPARE_WITH_TIMEOUT(shotSpy.count(), 1, 2000);
    QVERIFY(bridge.sendScreenshotResult(
        QStringLiteral("ss-1"), true, QStringLiteral("file:///tmp/shot.png")));
    QVERIFY(readJsonLine(client, clientBuf, reply));
    QCOMPARE(reply.value(QStringLiteral("type")).toString(), QStringLiteral("screenshot_result"));
    QCOMPARE(reply.value(QStringLiteral("requestId")).toString(), QStringLiteral("ss-1"));
    QCOMPARE(reply.value(QStringLiteral("accepted")).toBool(), true);
    QCOMPARE(reply.value(QStringLiteral("uri")).toString(), QStringLiteral("file:///tmp/shot.png"));

    // 4. pickcolor_prompt -> pickcolor_result
    writeJsonLine(client,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("pickcolor_prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("pc-1")},
                  });
    QTRY_COMPARE_WITH_TIMEOUT(colorSpy.count(), 1, 2000);
    QVERIFY(bridge.sendPickColorResult(QStringLiteral("pc-1"), true, 0.25, 0.5, 0.75));
    QVERIFY(readJsonLine(client, clientBuf, reply));
    QCOMPARE(reply.value(QStringLiteral("type")).toString(), QStringLiteral("pickcolor_result"));
    QCOMPARE(reply.value(QStringLiteral("requestId")).toString(), QStringLiteral("pc-1"));
    QCOMPARE(reply.value(QStringLiteral("accepted")).toBool(), true);
    QCOMPARE(reply.value(QStringLiteral("r")).toDouble(), 0.25);
    QCOMPARE(reply.value(QStringLiteral("g")).toDouble(), 0.5);
    QCOMPARE(reply.value(QStringLiteral("b")).toDouble(), 0.75);

    // 5. prompt -> prompt_result, remote_prompt -> remote_result, dialog_prompt -> dialog_result
    writeJsonLine(client,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("gs-1")},
                  });
    QTRY_COMPARE_WITH_TIMEOUT(promptSpy.count(), 1, 2000);
    QVERIFY(bridge.sendShortcutsResult(
        QStringLiteral("gs-1"),
        true,
        QJsonObject{{QStringLiteral("mute"), QStringLiteral("CTRL+m")}}));
    QVERIFY(readJsonLine(client, clientBuf, reply));
    QCOMPARE(reply.value(QStringLiteral("type")).toString(), QStringLiteral("prompt_result"));
    QCOMPARE(reply.value(QStringLiteral("triggers")).toObject().value(QStringLiteral("mute")).toString(),
             QStringLiteral("CTRL+m"));

    writeJsonLine(client,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("remote_prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("rd-1")},
                  });
    QTRY_COMPARE_WITH_TIMEOUT(remoteSpy.count(), 1, 2000);
    QVERIFY(bridge.sendRemoteResult(QStringLiteral("rd-1"), true, true));
    QVERIFY(readJsonLine(client, clientBuf, reply));
    QCOMPARE(reply.value(QStringLiteral("type")).toString(), QStringLiteral("remote_result"));
    QCOMPARE(reply.value(QStringLiteral("remember")).toBool(), true);

    writeJsonLine(client,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("dialog_prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("dlg-1")},
                  });
    QTRY_COMPARE_WITH_TIMEOUT(dialogSpy.count(), 1, 2000);
    QVERIFY(bridge.sendDialogResult(QStringLiteral("dlg-1"), QStringLiteral("ok")));
    QVERIFY(readJsonLine(client, clientBuf, reply));
    QCOMPARE(reply.value(QStringLiteral("type")).toString(), QStringLiteral("dialog_result"));
    QCOMPARE(reply.value(QStringLiteral("button")).toString(), QStringLiteral("ok"));
    // dialog_result must not fall back when requestId is not tracked
    QVERIFY(!bridge.sendDialogResult(QStringLiteral("dlg-1"), QStringLiteral("cancel")));

    // 6. close_prompt
    writeJsonLine(client,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("close_prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("stale-1")},
                  });
    QTRY_COMPARE_WITH_TIMEOUT(closedSpy.count(), 1, 2000);
    QCOMPARE(closedSpy.at(0).at(0).toString(), QStringLiteral("stale-1"));
}

void TestPortalBridgeAndPrivacy::portalPartialReadsAndMultipleLines() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sockPath = dir.filePath(QStringLiteral("chunked.sock"));

    PortalBridge bridge;
    QVERIFY(bridge.start(sockPath));

    QSignalSpy screenSpy(&bridge, &PortalBridge::screenShareRequested);
    QSignalSpy colorSpy(&bridge, &PortalBridge::pickColorRequested);

    QLocalSocket client;
    client.connectToServer(sockPath);
    QVERIFY(client.waitForConnected(2000));
    QByteArray clientBuf;
    QJsonObject hello;
    QVERIFY(readJsonLine(client, clientBuf, hello));

    const QByteArray combined =
        QByteArrayLiteral("{\"type\":\"screencast_prompt\",\"requestId\":\"chunk-1\"}\n"
                          "{\"type\":\"pickcolor_prompt\",\"requestId\":\"chunk-2\"}\n");
    client.write(combined.left(20));
    client.flush();
    QTest::qWait(30);
    QCOMPARE(screenSpy.count(), 0);

    client.write(combined.mid(20));
    client.flush();

    QTRY_COMPARE_WITH_TIMEOUT(screenSpy.count(), 1, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(colorSpy.count(), 1, 2000);
    QCOMPARE(screenSpy.at(0).at(0).toJsonObject().value(QStringLiteral("requestId")).toString(),
             QStringLiteral("chunk-1"));
    QCOMPARE(colorSpy.at(0).at(0).toJsonObject().value(QStringLiteral("requestId")).toString(),
             QStringLiteral("chunk-2"));
}

void TestPortalBridgeAndPrivacy::portalDisconnectOrphanCleanup() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sockPath = dir.filePath(QStringLiteral("orphan.sock"));

    PortalBridge bridge;
    QVERIFY(bridge.start(sockPath));

    QSignalSpy screenSpy(&bridge, &PortalBridge::screenShareRequested);
    QSignalSpy dialogSpy(&bridge, &PortalBridge::dialogPromptRequested);
    QSignalSpy closedSpy(&bridge, &PortalBridge::promptClosed);

    QLocalSocket clientA;
    clientA.connectToServer(sockPath);
    QVERIFY(clientA.waitForConnected(2000));
    QByteArray bufA;
    QJsonObject helloA;
    QVERIFY(readJsonLine(clientA, bufA, helloA));

    QLocalSocket clientB;
    clientB.connectToServer(sockPath);
    QVERIFY(clientB.waitForConnected(2000));
    QByteArray bufB;
    QJsonObject helloB;
    QVERIFY(readJsonLine(clientB, bufB, helloB));

    writeJsonLine(clientA,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("screencast_prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("orphan-a1")},
                  });
    writeJsonLine(clientA,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("dialog_prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("orphan-a2")},
                  });
    writeJsonLine(clientB,
                  QJsonObject{
                      {QStringLiteral("type"), QStringLiteral("dialog_prompt")},
                      {QStringLiteral("requestId"), QStringLiteral("alive-b1")},
                  });

    QTRY_COMPARE_WITH_TIMEOUT(screenSpy.count(), 1, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(dialogSpy.count(), 2, 2000);

    clientA.disconnectFromServer();
    QTRY_COMPARE_WITH_TIMEOUT(closedSpy.count(), 2, 2000);

    QStringList closedIds;
    for (int i = 0; i < closedSpy.count(); ++i) {
        closedIds.push_back(closedSpy.at(i).at(0).toString());
    }
    QVERIFY(closedIds.contains(QStringLiteral("orphan-a1")));
    QVERIFY(closedIds.contains(QStringLiteral("orphan-a2")));
    QVERIFY(!closedIds.contains(QStringLiteral("alive-b1")));

    // clientB's pending request must still be routable.
    QVERIFY(bridge.sendDialogResult(QStringLiteral("alive-b1"), QStringLiteral("yes")));
    QJsonObject replyB;
    QVERIFY(readJsonLine(clientB, bufB, replyB));
    QCOMPARE(replyB.value(QStringLiteral("requestId")).toString(), QStringLiteral("alive-b1"));
    QCOMPARE(replyB.value(QStringLiteral("button")).toString(), QStringLiteral("yes"));
}

void TestPortalBridgeAndPrivacy::privacyParsePwDump() {
    const QJsonArray dump{
        // Hardware mic source
        makePwNode(10,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Audio/Source")},
                       {QStringLiteral("node.name"), QStringLiteral("alsa_input.usb-mic")},
                   }),
        // Hardware audio sink (monitor source — must be ignored)
        makePwNode(11,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Audio/Sink")},
                       {QStringLiteral("node.name"), QStringLiteral("alsa_output.speakers")},
                   }),
        // Discord mic capture stream (Stream/Input/Audio)
        makePwNode(20,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Stream/Input/Audio")},
                       {QStringLiteral("application.name"), QStringLiteral("Discord input")},
                   }),
        // Voice app mic capture stream (Audio/Input)
        makePwNode(21,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Audio/Input")},
                       {QStringLiteral("application.name"), QStringLiteral("Mumble")},
                   }),
        // Sink monitor capture (OBS desktop audio — must be ignored)
        makePwNode(22,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Stream/Input/Audio")},
                       {QStringLiteral("application.name"), QStringLiteral("OBS Desktop")},
                   }),
        // Peak detect meter (must be ignored)
        makePwNode(23,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Stream/Input/Audio")},
                       {QStringLiteral("application.name"), QStringLiteral("AudioMeter")},
                       {QStringLiteral("media.name"), QStringLiteral("Peak detect")},
                   }),
        // pavucontrol mixer (must be ignored)
        makePwNode(24,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Stream/Input/Audio")},
                       {QStringLiteral("application.name"), QStringLiteral("Volume Control")},
                       {QStringLiteral("application.id"), QStringLiteral("org.pulseaudio.pavucontrol")},
                   }),
        // v4l2 webcam source
        makePwNode(30,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Video/Source")},
                       {QStringLiteral("node.name"), QStringLiteral("v4l2_input.pci-0000")},
                       {QStringLiteral("device.api"), QStringLiteral("v4l2")},
                   }),
        // Browser camera consumer
        makePwNode(31,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Stream/Input/Video")},
                       {QStringLiteral("application.name"), QStringLiteral("Firefox")},
                   }),
        // Screen share portal source (no device.api, not v4l2/libcamera/Camera)
        makePwNode(40,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Video/Source")},
                       {QStringLiteral("node.name"), QStringLiteral("xdph-streaming")},
                   }),
        // Screen share consumer
        makePwNode(41,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Stream/Input/Video")},
                       {QStringLiteral("application.name"), QStringLiteral("Chromium")},
                   }),
        // Paused camera consumer (inactive link — must be ignored)
        makePwNode(42,
                   QJsonObject{
                       {QStringLiteral("media.class"), QStringLiteral("Stream/Input/Video")},
                       {QStringLiteral("application.name"), QStringLiteral("PausedApp")},
                   }),

        // Links
        makePwLink(100, 10, 20),                                  // Mic: Discord
        makePwLink(101, 10, 21),                                  // Mic: Mumble
        makePwLink(102, 11, 22),                                  // Sink monitor: ignored
        makePwLink(103, 10, 23),                                  // Peak detect: ignored
        makePwLink(104, 10, 24),                                  // pavucontrol: ignored
        makePwLink(105, 30, 31),                                  // Cam: Firefox
        makePwLink(106, 40, 41),                                  // Share: Chromium
        makePwLink(107, 30, 42, QStringLiteral("paused")),        // Paused: ignored
    };

    const PrivacyMonitor::Snapshot snap =
        PrivacyMonitor::parsePwDump(QJsonDocument(dump).toJson(QJsonDocument::Compact));

    QCOMPARE(snap.micApps, QStringList({QStringLiteral("Discord"), QStringLiteral("Mumble")}));
    QCOMPARE(snap.camApps, QStringList({QStringLiteral("Firefox")}));
    QCOMPARE(snap.shareApps, QStringList({QStringLiteral("Chromium")}));

    // Malformed JSON yields empty snapshot
    const PrivacyMonitor::Snapshot empty = PrivacyMonitor::parsePwDump(QByteArrayLiteral("{bad"));
    QVERIFY(empty.micApps.isEmpty());
    QVERIFY(empty.camApps.isEmpty());
    QVERIFY(empty.shareApps.isEmpty());
}

void TestPortalBridgeAndPrivacy::privacyRecordingAndDots() {
    PrivacyMonitor monitor;
    QVERIFY(!monitor.anyActive());
    QVERIFY(!monitor.recording());
    QCOMPARE(monitor.recordingSeconds(), 0);
    QCOMPARE(monitor.formattedRecordingTime(), QStringLiteral("0:00"));
    QVERIFY(monitor.indicatorDots().isEmpty());

    QSignalSpy changedSpy(&monitor, &PrivacyMonitor::changed);
    monitor.setRecording(true);

    QCOMPARE(changedSpy.count(), 1);
    QVERIFY(monitor.recording());
    QVERIFY(monitor.anyActive());
    QCOMPARE(monitor.indicatorDots(), QVector<QColor>({PrivacyMonitor::kShareColor}));

    // Wait for at least one 1-second timer tick
    QTRY_VERIFY_WITH_TIMEOUT(monitor.recordingSeconds() >= 1, 2500);
    QVERIFY(monitor.formattedRecordingTime() != QStringLiteral("0:00"));

    monitor.setRecording(false);
    QVERIFY(!monitor.recording());
    QCOMPARE(monitor.recordingSeconds(), 0);
    QCOMPARE(monitor.formattedRecordingTime(), QStringLiteral("0:00"));
    QVERIFY(!monitor.anyActive());
    QVERIFY(monitor.indicatorDots().isEmpty());
}

QTEST_MAIN(TestPortalBridgeAndPrivacy)
#include "tst_portal_bridge.moc"

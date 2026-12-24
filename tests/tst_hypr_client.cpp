#include "platform/HyprClient.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace lerp::shell;

class TestHyprClient : public QObject {
    Q_OBJECT

private slots:
    void parseActiveWindowAndLifecycleEvents();
    void hydrateJsonAndMonitorFullscreenAccuracy();
    void fullscreenEventUpdatesFocusedMonitorOnly();
    void requestJsonOverLocalSocket();
    void maximizedTiledWindowNotMisclassifiedAsFullscreen();
    void stalledRequestTimesOutWithoutFreezingRefresh();
    void authoritativeActiveWindowAndNamedSparseWorkspaces();
    void activeWindowMruRotationAndSessionLockEvents();
};

void TestHyprClient::parseActiveWindowAndLifecycleEvents() {
    HyprClient client;
    QSignalSpy activeSpy(&client, &HyprClient::activeWindowChanged);
    QSignalSpy windowsSpy(&client, &HyprClient::windowsChanged);

    client.parseEventLine("openwindow>>55a1bc,2,firefox,Home, News & More\n");
    QCOMPARE(windowsSpy.count(), 1);
    QCOMPARE(client.windows().size(), 1);
    QCOMPARE(client.windows()[0].address, QStringLiteral("0x55a1bc"));
    QCOMPARE(client.windows()[0].workspaceId, 2);
    QCOMPARE(client.windows()[0].appClass, QStringLiteral("firefox"));
    QCOMPARE(client.windows()[0].title, QStringLiteral("Home, News & More"));

    client.parseEventLine("activewindow>>firefox,Home, News & More");
    QCOMPARE(activeSpy.count(), 1);
    QCOMPARE(client.activeWindow().appClass, QStringLiteral("firefox"));
    QCOMPARE(client.activeWindow().title, QStringLiteral("Home, News & More"));

    client.parseEventLine("activewindowv2>>55a1bc");
    QCOMPARE(activeSpy.count(), 2);
    QCOMPARE(client.activeWindow().address, QStringLiteral("0x55a1bc"));
    QCOMPARE(client.activeWindow().workspaceId, 2);

    client.parseEventLine("windowtitlev2>>55a1bc,Updated, Title");
    QCOMPARE(client.windows()[0].title, QStringLiteral("Updated, Title"));
    QCOMPARE(client.activeWindow().title, QStringLiteral("Updated, Title"));

    client.parseEventLine("movewindowv2>>55a1bc,4,4");
    QCOMPARE(client.windows()[0].workspaceId, 4);

    client.parseEventLine("closewindow>>55a1bc");
    QVERIFY(client.windows().isEmpty());
    QVERIFY(client.activeWindow().address.isEmpty());
}

void TestHyprClient::hydrateJsonAndMonitorFullscreenAccuracy() {
    HyprClient client;
    QSignalSpy monitorsSpy(&client, &HyprClient::monitorsChanged);
    QSignalSpy windowsSpy(&client, &HyprClient::windowsChanged);
    QSignalSpy fsSpy(&client, &HyprClient::fullscreenChanged);

    const QJsonArray monitors = QJsonDocument::fromJson(R"([
        {
            "id": 0, "name": "DP-1", "x": 0, "y": 0, "width": 2560, "height": 1440,
            "scale": 1.25, "focused": true, "activeWorkspace": { "id": 1, "name": "1" }
        },
        {
            "id": 1, "name": "HDMI-A-1", "x": 2560, "y": 0, "width": 1920, "height": 1080,
            "scale": 1.0, "focused": false, "activeWorkspace": { "id": 2, "name": "2" }
        }
    ])").array();

    const QJsonArray workspaces = QJsonDocument::fromJson(R"([
        { "id": 1, "name": "1", "monitor": "DP-1", "hasfullscreen": false },
        { "id": 2, "name": "2", "monitor": "HDMI-A-1", "hasfullscreen": true }
    ])").array();

    const QJsonArray clients = QJsonDocument::fromJson(R"([
        {
            "address": "0x100", "class": "kitty", "initialClass": "kitty", "title": "shell",
            "pid": 4242, "workspace": { "id": 1, "name": "1" }, "monitor": 0,
            "floating": false, "fullscreen": 0
        },
        {
            "address": "0x200", "class": "mpv", "initialClass": "mpv", "title": "movie.mkv",
            "pid": 5151, "workspace": { "id": 2, "name": "2" }, "monitor": 1,
            "floating": false, "fullscreen": 2
        }
    ])").array();

    client.hydrateFromJson(monitors, workspaces, clients);

    QCOMPARE(monitorsSpy.count(), 1);
    QCOMPARE(windowsSpy.count(), 1);
    QCOMPARE(client.monitors().size(), 2);
    QCOMPARE(client.windows().size(), 2);

    const auto* dp1 = client.monitorByName(u"DP-1");
    const auto* hdmi = client.monitorByName(u"HDMI-A-1");
    QVERIFY(dp1 != nullptr);
    QVERIFY(hdmi != nullptr);
    QVERIFY(dp1->focused);
    QVERIFY(!dp1->activeWorkspaceHasFullscreen);
    QCOMPARE(dp1->scale, 1.25);
    QVERIFY(!hdmi->focused);
    QVERIFY(hdmi->activeWorkspaceHasFullscreen);

    QCOMPARE(client.windows()[0].monitorName, QStringLiteral("DP-1"));
    QVERIFY(!client.windows()[0].fullscreen);
    QCOMPARE(client.windows()[1].monitorName, QStringLiteral("HDMI-A-1"));
    QVERIFY(client.windows()[1].fullscreen);

    // Only HDMI-A-1 transitioned from false -> true.
    QCOMPARE(fsSpy.count(), 1);
    QCOMPARE(fsSpy.at(0).at(0).toString(), QStringLiteral("HDMI-A-1"));
    QCOMPARE(fsSpy.at(0).at(1).toBool(), true);

    // Re-hydrating identical state emits zero spurious fullscreen signals.
    client.hydrateFromJson(monitors, workspaces, clients);
    QCOMPARE(fsSpy.count(), 1);

    // Exit fullscreen on HDMI-A-1.
    const QJsonArray workspacesOff = QJsonDocument::fromJson(R"([
        { "id": 1, "name": "1", "monitor": "DP-1", "hasfullscreen": false },
        { "id": 2, "name": "2", "monitor": "HDMI-A-1", "hasfullscreen": false }
    ])").array();
    const QJsonArray clientsOff = QJsonDocument::fromJson(R"([
        {
            "address": "0x100", "class": "kitty", "initialClass": "kitty", "title": "shell",
            "pid": 4242, "workspace": { "id": 1, "name": "1" }, "monitor": 0,
            "floating": false, "fullscreen": 0
        },
        {
            "address": "0x200", "class": "mpv", "initialClass": "mpv", "title": "movie.mkv",
            "pid": 5151, "workspace": { "id": 2, "name": "2" }, "monitor": 1,
            "floating": false, "fullscreen": 0
        }
    ])").array();

    client.hydrateFromJson(monitors, workspacesOff, clientsOff);
    QCOMPARE(fsSpy.count(), 2);
    QCOMPARE(fsSpy.at(1).at(0).toString(), QStringLiteral("HDMI-A-1"));
    QCOMPARE(fsSpy.at(1).at(1).toBool(), false);
}

void TestHyprClient::fullscreenEventUpdatesFocusedMonitorOnly() {
    HyprClient client;
    const QJsonArray monitors = QJsonDocument::fromJson(R"([
        {
            "id": 0, "name": "DP-1", "x": 0, "y": 0, "width": 1920, "height": 1080,
            "scale": 1.0, "focused": true, "activeWorkspace": { "id": 1, "name": "1" }
        },
        {
            "id": 1, "name": "DP-2", "x": 1920, "y": 0, "width": 1920, "height": 1080,
            "scale": 1.0, "focused": false, "activeWorkspace": { "id": 2, "name": "2" }
        }
    ])").array();
    const QJsonArray clients = QJsonDocument::fromJson(R"([
        {
            "address": "0x501", "class": "mpv", "initialClass": "mpv", "title": "Clip",
            "pid": 2001, "workspace": { "id": 1, "name": "1" }, "monitor": 0,
            "floating": false, "fullscreen": 2, "minimized": false, "focusHistoryID": 0
        }
    ])").array();
    // Hydrate with authoritative j/activewindow.
    const QJsonObject activeObj = QJsonDocument::fromJson(R"({"address":"0x501"})").object();
    client.hydrateFromJson(monitors, {}, clients, activeObj);
    QCOMPARE(client.activeWindow().address, QStringLiteral("0x501"));
    QVERIFY(client.monitorByName(u"DP-1")->activeWorkspaceHasFullscreen);
    QVERIFY(!client.monitorByName(u"DP-2")->activeWorkspaceHasFullscreen);

    QSignalSpy fsSpy(&client, &HyprClient::fullscreenChanged);
    // Ambiguous fullscreen>>1 (also emitted on maximize) does not falsely flip DP-2.
    client.parseEventLine("focusedmonv2>>DP-2,2");
    QVERIFY(!client.monitorByName(u"DP-1")->focused);
    QVERIFY(client.monitorByName(u"DP-2")->focused);
    client.parseEventLine("fullscreen>>1");
    QVERIFY(!client.monitorByName(u"DP-2")->activeWorkspaceHasFullscreen);

    // Switching focused DP-1 from fullscreen workspace 1 to normal workspace 3 clears fullscreen.
    client.parseEventLine("focusedmonv2>>DP-1,1");
    QVERIFY(client.monitorByName(u"DP-1")->activeWorkspaceHasFullscreen);
    client.parseEventLine("workspacev2>>3,3");
    QVERIFY(!client.monitorByName(u"DP-1")->activeWorkspaceHasFullscreen);
    QVERIFY(fsSpy.count() >= 1);

    // Switching back to fullscreen workspace 1 restores fullscreen; fullscreen>>0 does not
    // speculatively clear the focused monitor (it waits for authoritative refresh because the
    // event carries no monitor id).
    client.parseEventLine("workspacev2>>1,1");
    QVERIFY(client.monitorByName(u"DP-1")->activeWorkspaceHasFullscreen);
    client.parseEventLine("fullscreen>>0");
    QVERIFY(client.monitorByName(u"DP-1")->activeWorkspaceHasFullscreen);
}

void TestHyprClient::requestJsonOverLocalSocket() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString reqSock = tempDir.filePath(QStringLiteral("hypr.sock"));
    const QString evtSock = tempDir.filePath(QStringLiteral("hypr2.sock"));

    QLocalServer mockHypr;
    QVERIFY(mockHypr.listen(reqSock));

    QByteArray receivedCmd;
    QObject::connect(&mockHypr, &QLocalServer::newConnection, &mockHypr, [&]() {
        while (QLocalSocket* s = mockHypr.nextPendingConnection()) {
            QObject::connect(s, &QLocalSocket::readyRead, s, [s, &receivedCmd]() {
                receivedCmd = s->readAll();
                if (receivedCmd == "j/monitors") {
                    s->write(R"([{"id":0,"name":"eDP-1","width":1920,"height":1080,"focused":true,"activeWorkspace":{"id":1}}])");
                } else {
                    s->write("ok");
                }
                s->flush();
                s->disconnectFromServer();
            });
            QObject::connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater);
        }
    });

    HyprClient client;
    client.setSocketPaths(evtSock, reqSock);

    // Async request exercises event loop cleanly within the same thread.
    QJsonDocument asyncDoc;
    bool asyncOk = false;
    bool finished = false;
    client.requestJsonAsync(QStringLiteral("j/monitors"), [&](QJsonDocument doc, bool ok) {
        asyncDoc = std::move(doc);
        asyncOk = ok;
        finished = true;
    });
    QTRY_VERIFY_WITH_TIMEOUT(finished, 2000);
    QVERIFY(asyncOk);
    QVERIFY(asyncDoc.isArray());
    QCOMPARE(asyncDoc.array().size(), 1);
    QCOMPARE(asyncDoc.array().first().toObject().value("name").toString(), QStringLiteral("eDP-1"));
    QCOMPARE(receivedCmd, QByteArrayLiteral("j/monitors"));

    receivedCmd.clear();
    client.dispatch(QStringLiteral("workspace 3"));
    QTRY_COMPARE_WITH_TIMEOUT(receivedCmd, QByteArrayLiteral("dispatch workspace 3"), 2000);

    receivedCmd.clear();
    client.evalLua(QStringLiteral("hl.config({ general = { border_size = 2 } })"), false);
    QTRY_COMPARE_WITH_TIMEOUT(receivedCmd,
                              QByteArrayLiteral("eval hl.config({ general = { border_size = 2 } })"),
                              2000);
}

void TestHyprClient::maximizedTiledWindowNotMisclassifiedAsFullscreen() {
    HyprClient client;
    const QJsonArray monitors = QJsonDocument::fromJson(R"([
        {
            "id": 0, "name": "DP-1", "x": 0, "y": 0, "width": 1920, "height": 1080,
            "scale": 1.0, "focused": true, "activeWorkspace": { "id": 1, "name": "1" }
        }
    ])").array();
    // Hyprlerp sets workspace.hasfullscreen=true even when only a tiled maximized client exists.
    const QJsonArray workspaces = QJsonDocument::fromJson(R"([
        { "id": 1, "name": "1", "monitor": "DP-1", "hasfullscreen": true }
    ])").array();
    const QJsonArray clients = QJsonDocument::fromJson(R"([
        {
            "address": "0x300", "class": "firefox", "initialClass": "firefox", "title": "Browser",
            "pid": 1001, "workspace": { "id": 1, "name": "1" }, "monitor": 0,
            "floating": false, "fullscreen": 1, "minimized": false
        }
    ])").array();

    client.hydrateFromJson(monitors, workspaces, clients);
    const auto* dp1 = client.monitorByName(u"DP-1");
    QVERIFY(dp1 != nullptr);
    QVERIFY(dp1->activeWorkspaceHasMaximized);
    QVERIFY(!dp1->activeWorkspaceHasFullscreen);

    // Minimized mode-2 client must also not occlude the workspace.
    const QJsonArray minFsClients = QJsonDocument::fromJson(R"([
        {
            "address": "0x301", "class": "mpv", "initialClass": "mpv", "title": "Video",
            "pid": 1002, "workspace": { "id": 1, "name": "1" }, "monitor": 0,
            "floating": false, "fullscreen": 2, "minimized": true
        }
    ])").array();
    client.hydrateFromJson(monitors, workspaces, minFsClients);
    QVERIFY(!client.monitorByName(u"DP-1")->activeWorkspaceHasFullscreen);
}

void TestHyprClient::stalledRequestTimesOutWithoutFreezingRefresh() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString reqSock = tempDir.filePath(QStringLiteral("stall.sock"));
    const QString evtSock = tempDir.filePath(QStringLiteral("stall2.sock"));

    QLocalServer mockHypr;
    QVERIFY(mockHypr.listen(reqSock));

    bool stallRequests = true;
    QObject::connect(&mockHypr, &QLocalServer::newConnection, &mockHypr, [&]() {
        while (QLocalSocket* s = mockHypr.nextPendingConnection()) {
            QObject::connect(s, &QLocalSocket::readyRead, s, [s, &stallRequests]() {
                const QByteArray cmd = s->readAll();
                if (stallRequests) {
                    // Deliberately remain silent until client deadline aborts.
                    return;
                }
                if (cmd == "j/monitors") {
                    s->write(R"([{"id":0,"name":"DP-9","width":1920,"height":1080,"focused":true,"activeWorkspace":{"id":1}}])");
                } else if (cmd == "j/devices") {
                    s->write(R"({"keyboards":[]})");
                } else if (cmd == "j/activewindow") {
                    s->write(R"({})");
                } else {
                    s->write("[]");
                }
                s->flush();
                s->disconnectFromServer();
            });
            QObject::connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater);
        }
    });

    HyprClient client;
    client.setSocketPaths(evtSock, reqSock);
    client.setRequestTimeoutMs(120);

    client.refreshNow();
    QTest::qWait(250);

    // After the stalled batch times out, a new refresh must succeed instead of hanging forever.
    stallRequests = false;
    client.refreshNow();
    QTRY_VERIFY_WITH_TIMEOUT(client.monitorByName(u"DP-9") != nullptr, 2000);
}

void TestHyprClient::authoritativeActiveWindowAndNamedSparseWorkspaces() {
    HyprClient client;
    const QJsonArray monitors = QJsonDocument::fromJson(R"([
        {
            "id": 0, "name": "DP-1", "x": 0, "y": 0, "width": 1920, "height": 1080,
            "scale": 1.0, "focused": true,
            "activeWorkspace": { "address": "name:work", "name": "work" }
        },
        {
            "id": 1, "name": "DP-2", "x": 1920, "y": 0, "width": 1920, "height": 1080,
            "scale": 1.0, "focused": false,
            "activeWorkspace": { "address": "name:chat", "name": "chat" }
        }
    ])").array();
    const QJsonArray workspaces = QJsonDocument::fromJson(R"([
        { "id": 1, "name": "1", "address": "1", "monitor": "DP-1" },
        { "id": 10000, "name": "10000", "address": "10000", "monitor": "DP-1" },
        { "name": "work", "address": "name:work", "monitor": "DP-1" },
        { "name": "chat", "address": "name:chat", "monitor": "DP-2" }
    ])").array();
    const QJsonArray clients = QJsonDocument::fromJson(R"([
        {
            "address": "0x700", "class": "mpv", "initialClass": "mpv", "title": "Full",
            "pid": 3001, "workspace": { "address": "name:chat", "name": "chat" }, "monitor": 1,
            "floating": false, "fullscreen": 2, "minimized": false, "focusHistoryID": 0
        }
    ])").array();

    // Empty j/activewindow must clear active window even when a client has focusHistoryID==0.
    client.hydrateFromJson(monitors, workspaces, clients, QJsonObject{});
    QVERIFY(client.activeWindow().address.isEmpty());
    // Sparse workspaces keep only the 4 real workspaces (never 10,000 entries).
    QCOMPARE(client.workspaces().size(), 4);
    // Named workspaces must not collide on -1: only DP-2 (name:chat) is fullscreen.
    QVERIFY(!client.monitorByName(u"DP-1")->activeWorkspaceHasFullscreen);
    QVERIFY(client.monitorByName(u"DP-2")->activeWorkspaceHasFullscreen);
    // focusHistoryID is preserved for MRU Alt+Tab ordering.
    QCOMPARE(client.windows().size(), 1);
    QCOMPARE(client.windows()[0].focusHistoryId, 0);
}

void TestHyprClient::activeWindowMruRotationAndSessionLockEvents() {
    HyprClient client;
    const QJsonArray monitors = QJsonDocument::fromJson(R"([
        {
            "id": 0, "name": "DP-1", "x": 0, "y": 0, "width": 1920, "height": 1080,
            "scale": 1.0, "focused": true, "activeWorkspace": { "id": 1, "name": "1", "address": "1" }
        }
    ])").array();
    const QJsonArray clients = QJsonDocument::fromJson(R"([
        { "address": "0x1", "class": "a", "title": "A", "pid": 1, "workspace": { "id": 1, "name": "1" }, "monitor": 0, "focusHistoryID": 0 },
        { "address": "0x2", "class": "b", "title": "B", "pid": 2, "workspace": { "id": 1, "name": "1" }, "monitor": 0, "focusHistoryID": 1 },
        { "address": "0x3", "class": "c", "title": "C", "pid": 3, "workspace": { "id": 1, "name": "1" }, "monitor": 0, "focusHistoryID": 2 }
    ])").array();
    client.hydrateFromJson(monitors, {}, clients, QJsonDocument::fromJson(R"({"address":"0x1"})").object());

    QSignalSpy winSpy(&client, &HyprClient::windowsChanged);
    // Focus B then C: expected MRU is C=0, B=1, A=2 with zero windowsChanged churn.
    client.parseEventLine("activewindowv2>>2");
    client.parseEventLine("activewindowv2>>3");
    QCOMPARE(winSpy.count(), 0);
    QCOMPARE(client.activeWindow().address, QStringLiteral("0x3"));
    QCOMPARE(client.windows()[0].focusHistoryId, 2); // A
    QCOMPARE(client.windows()[1].focusHistoryId, 1); // B
    QCOMPARE(client.windows()[2].focusHistoryId, 0); // C

    // Workspace event updates activeWorkspaceAddress immediately.
    client.parseEventLine("workspacev2>>4,4");
    QCOMPARE(client.monitorByName(u"DP-1")->activeWorkspaceAddress, QStringLiteral("4"));

    // Compositor sessionlock>>1 / 0 emits sessionLockChanged accurately.
    QSignalSpy lockSpy(&client, &HyprClient::sessionLockChanged);
    client.parseEventLine("sessionlock>>1");
    client.parseEventLine("sessionlock>>0");
    QCOMPARE(lockSpy.count(), 2);
    QCOMPARE(lockSpy.at(0).at(0).toBool(), true);
    QCOMPARE(lockSpy.at(1).at(0).toBool(), false);
}

QTEST_MAIN(TestHyprClient)
#include "tst_hypr_client.moc"

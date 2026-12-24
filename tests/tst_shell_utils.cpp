#include "platform/EdgeVisibility.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "platform/WatchedJsonFile.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace lerp::shell;

class TstShellUtils final : public QObject {
    Q_OBJECT

private slots:
    void glyphLevelsAreConsistent() {
        QCOMPARE(sys::speakerGlyphLevel(0.8, true), 0.0);
        QCOMPARE(sys::speakerGlyphLevel(0.0, false), 0.0);
        QCOMPARE(sys::speakerGlyphLevel(0.2, false), 1.0);
        QCOMPARE(sys::speakerGlyphLevel(0.5, false), 2.0);
        QCOMPARE(sys::speakerGlyphLevel(0.9, false), 3.0);

        QCOMPARE(sys::wifiSignalLevel(90, false), 0.0);
        QCOMPARE(sys::wifiSignalLevel(20, true), 1.0);
        QCOMPARE(sys::wifiSignalLevel(50, true), 2.0);
        QCOMPARE(sys::wifiSignalLevel(80, true), 3.0);
    }

    void homePathExpandAndCompact() {
        const QString home = QDir::homePath();
        QCOMPARE(sys::expandHomePath(QStringLiteral("~")), home);
        QCOMPARE(sys::expandHomePath(QStringLiteral("~/Pictures/wall.jpg")), home + QStringLiteral("/Pictures/wall.jpg"));
        QCOMPARE(sys::compactHomePath(home + QStringLiteral("/Pictures/wall.jpg")), QStringLiteral("~/Pictures/wall.jpg"));
        QCOMPARE(sys::compactHomePath(QStringLiteral("/usr/share/foo")), QStringLiteral("/usr/share/foo"));
    }

    void wallpaperSiblingDetection() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString lightPath = dir.filePath(QStringLiteral("Tahoe-Light.jpg"));
        const QString darkPath = dir.filePath(QStringLiteral("Tahoe-Dark.jpg"));
        {
            QFile f1(lightPath);
            QVERIFY(f1.open(QIODevice::WriteOnly));
            f1.write("a");
            QFile f2(darkPath);
            QVERIFY(f2.open(QIODevice::WriteOnly));
            f2.write("b");
        }
        QCOMPARE(sys::findOppositeWallpaperSibling(lightPath, true), darkPath);
        QCOMPARE(sys::findOppositeWallpaperSibling(darkPath, false), lightPath);
        QCOMPARE(sys::findOppositeWallpaperSibling(darkPath, true), QString());
    }

    void watchedJsonAtomicRoundTripAndSelfWriteGuard() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("sub/state.json"));

        WatchedJsonFile store;
        store.setPath(path, 120);
        QSignalSpy spy(&store, &WatchedJsonFile::externalChanged);

        QJsonObject obj;
        obj.insert(QStringLiteral("version"), 2);
        obj.insert(QStringLiteral("edge"), QStringLiteral("right"));
        QVERIFY(store.write(QJsonDocument(obj), QJsonDocument::Compact, /*ownerOnly=*/true));
        QVERIFY(store.exists());

        bool ok = false;
        const QJsonObject readBack = store.readObject(&ok);
        QVERIFY(ok);
        QCOMPARE(readBack.value(QStringLiteral("version")).toInt(), 2);
        QCOMPARE(readBack.value(QStringLiteral("edge")).toString(), QStringLiteral("right"));

        const auto perms = QFileInfo(path).permissions();
        QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
        QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
        QVERIFY(!perms.testFlag(QFileDevice::ReadOther));

        QTest::qWait(180);
        QCOMPARE(spy.count(), 0);

        // Two missing parent directory levels should still wake watcher on external creation.
        const QString deepPath = dir.filePath(QStringLiteral("nested/deep/ext.json"));
        WatchedJsonFile deepStore;
        deepStore.setPath(deepPath, 60);
        QSignalSpy deepSpy(&deepStore, &WatchedJsonFile::externalChanged);
        QVERIFY(writeJsonAtomic(deepPath, QJsonDocument(QJsonObject{{QStringLiteral("ok"), true}})));
        QTRY_VERIFY_WITH_TIMEOUT(deepSpy.count() >= 1, 2000);
    }

    void edgeVisibilityGeometryAllFourEdges() {
        const QRectF mon(100.0, 50.0, 1920.0, 1080.0);
        QCOMPARE(edge_vis::edgeBandGlobalRect(mon, PanelEdge::Top, 32), QRectF(100.0, 50.0, 1920.0, 32.0));
        QCOMPARE(edge_vis::edgeBandGlobalRect(mon, PanelEdge::Bottom, 64, std::pair{200, 600}),
                 QRectF(300.0, 50.0 + 1080.0 - 64.0, 600.0, 64.0));
        QCOMPARE(edge_vis::edgeBandGlobalRect(mon, PanelEdge::Left, 48), QRectF(100.0, 50.0, 48.0, 1080.0));
        QCOMPARE(edge_vis::edgeBandGlobalRect(mon, PanelEdge::Right, 48, std::pair{120, 400}),
                 QRectF(100.0 + 1920.0 - 48.0, 170.0, 48.0, 400.0));

        const QSize sz(1000, 80);
        QCOMPARE(edge_vis::edgeRevealStripRect(sz, PanelEdge::Bottom, 4, QRect(200, 10, 500, 60)),
                 QRect(200, 76, 500, 4));
        QCOMPARE(edge_vis::edgeRevealStripRect(sz, PanelEdge::Top, 4), QRect(0, 0, 1000, 4));
        const QSize vsz(80, 900);
        QCOMPARE(edge_vis::edgeRevealStripRect(vsz, PanelEdge::Left, 6, QRect(10, 100, 60, 400)),
                 QRect(0, 100, 6, 400));
        QCOMPARE(edge_vis::edgeRevealStripRect(vsz, PanelEdge::Right, 6, QRect(10, 100, 60, 400)),
                 QRect(74, 100, 6, 400));
    }
};

QTEST_MAIN(TstShellUtils)
#include "tst_shell_utils.moc"

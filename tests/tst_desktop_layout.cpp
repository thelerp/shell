#include "surfaces/DesktopLayout.hpp"

#include <QtTest/QtTest>

using namespace lerp::shell::desktop;

class DesktopLayoutTest : public QObject {
    Q_OBJECT

private slots:
    void metricsAndCells() {
        const Metrics m = computeMetrics(64, true);
        QCOMPARE(m.iconSize, 64);
        QCOMPARE(m.cellW, 112);
        QCOMPARE(m.cellH, 116);
        QVERIFY(m.enabled);

        const Metrics clampedLo = computeMetrics(12, true);
        QCOMPARE(clampedLo.iconSize, 32);
        QCOMPARE(clampedLo.cellW, 108);

        const Metrics clampedHi = computeMetrics(240, false);
        QCOMPARE(clampedHi.iconSize, 128);
        QCOMPARE(clampedHi.cellW, 176);
        QVERIFY(!clampedHi.enabled);

        const QVector<QPointF> cells = gridCells(1920, 1080, m);
        QVERIFY(!cells.isEmpty());
        // Right-to-left column-major: first cell is top-right.
        QCOMPARE(cells[0].y(), static_cast<qreal>(kGridTop));
        QVERIFY(cells[0].x() > 1700.0);
        QCOMPARE(cells[1].x(), cells[0].x());
        QCOMPARE(cells[1].y(), cells[0].y() + m.cellH);
    }

    void layoutAvoidsDockAndPreservesPlaces() {
        LayoutContext ctx;
        ctx.dockEnabled = true;
        ctx.dockWidth = 600.0;
        ctx.dockHeight = 88.0;
        ctx.barEnabled = true;
        ctx.barHeight = 28.0;

        const Metrics m = computeMetrics(64, true);
        QHash<QString, QPointF> places;
        places.insert(positionKey(QStringLiteral("DP-1"), QStringLiteral("Pinned")),
                      QPointF(-200.0, 44.0));

        const auto layout = computeLayout(
            ctx, m, {QStringLiteral("Pinned"), QStringLiteral("Auto")},
            places, QStringLiteral("DP-1"), 1920.0, 1080.0);
        QVERIFY(layout.contains(QStringLiteral("Pinned")));
        QVERIFY(layout.contains(QStringLiteral("Auto")));
        QVERIFY(layout[QStringLiteral("Pinned")] != layout[QStringLiteral("Auto")]);

        const auto d = dockRect(ctx, QStringLiteral("DP-1"), 1920.0, 1080.0);
        QVERIFY(d.has_value());
        for (const auto& pt : layout) {
            QVERIFY(!rectanglesOverlap(pt.x(), pt.y(), m.cellW, m.cellH, *d, kGapDock));
        }

        const auto moved = nearestFreePlace(
            ctx, m, QStringLiteral("Auto"), QStringLiteral("DP-1"),
            layout[QStringLiteral("Pinned")].x(), layout[QStringLiteral("Pinned")].y(),
            1920.0, 1080.0, layout);
        QVERIFY(moved.has_value());
        QVERIFY(*moved != layout[QStringLiteral("Pinned")]);
    }

    void placeNearAvoidsDockAndBar() {
        LayoutContext ctx;
        ctx.dockEnabled = true;
        ctx.dockWidth = 600.0;
        ctx.dockHeight = 88.0;
        ctx.barEnabled = true;
        ctx.barHeight = 28.0;

        const auto top = placeNear(300.0, 200.0, 400.0, 0.0, ctx, QStringLiteral("DP-1"), 1920.0, 1080.0);
        QVERIFY(top.y >= 36.0);

        const auto overDock = placeNear(300.0, 200.0, 810.0, 900.0, ctx, QStringLiteral("DP-1"), 1920.0, 1080.0);
        const auto d = dockRect(ctx, QStringLiteral("DP-1"), 1920.0, 1080.0);
        QVERIFY(d.has_value());
        QVERIFY(!rectanglesOverlap(overDock.x, overDock.y, 300.0, 200.0, *d, 0.0));
    }

    void formattingAndFolderTheme() {
        QCOMPARE(itemDisplayName(QStringLiteral("Code.desktop"), true), QStringLiteral("Code"));
        QCOMPARE(itemDisplayName(QStringLiteral("Notes.txt"), false), QStringLiteral("Notes.txt"));
        QCOMPARE(dirCountText(0), QStringLiteral("0 items"));
        QCOMPARE(dirCountText(1), QStringLiteral("1 item"));
        QCOMPARE(dirCountText(12), QStringLiteral("12 items"));
        QCOMPARE(humanSize(-1), QStringLiteral("\u2014"));
        QCOMPARE(humanSize(512), QStringLiteral("512 bytes"));
        QCOMPARE(humanSize(1500), QStringLiteral("1.5 KB"));
        QCOMPARE(folderPackColor(QStringLiteral("blue")), QStringLiteral("default"));
        QCOMPARE(folderPackColor(QStringLiteral("gray")), QStringLiteral("grey"));
        QCOMPARE(folderPackColor(QStringLiteral("red")), QStringLiteral("red"));
        QVERIFY(findFolderSwatch(QStringLiteral("purple")) != nullptr);
        QVERIFY(findFolderSwatch(QStringLiteral("pink")) != nullptr);
        QVERIFY(findFolderPalette(QStringLiteral("none")) == nullptr);

        const QImage folderImg = renderFolderIcon(QStringLiteral("red"), 96);
        QCOMPARE(folderImg.size(), QSize(96, 96));
        QVERIFY(folderImg.pixelColor(48, 60).alpha() > 200);
        QVERIFY(folderImg.pixelColor(0, 0).alpha() == 0);
    }
};

QTEST_MAIN(DesktopLayoutTest)
#include "tst_desktop_layout.moc"

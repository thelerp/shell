#include "platform/ForeignToplevelClient.hpp"
#include "surfaces/DockModel.hpp"

#include <QTest>
#include <cmath>
#include <unordered_map>

using namespace lerp::shell;

class TestDockMath : public QObject {
    Q_OBJECT

private slots:
    void reconcileOrderingDedupeAndWindows();
    void magnifiedLayoutRestSymmetryAndPeak();
    void magnifiedLayoutFalloffAndZeroAllocReuse();
    void hitTestSlotPrecision();
    void dockMinimizeRectOwnershipAndPlanning();
    void foreignToplevelAddressParsing();
    void pinnedReorderingAndToggle();
    void adaptiveDefaultTerminalPinResolution();
    void dragTargetComputation();
};

void TestDockMath::reconcileOrderingDedupeAndWindows() {
    const std::unordered_map<QString, AppMetadata> desktopDb{
        {QStringLiteral("firefox"),
         {QStringLiteral("org.mozilla.firefox"), QStringLiteral("Firefox"),
          QStringLiteral("firefox"), QStringLiteral("firefox %u")}},
        {QStringLiteral("org.mozilla.firefox"),
         {QStringLiteral("org.mozilla.firefox"), QStringLiteral("Firefox"),
          QStringLiteral("firefox"), QStringLiteral("firefox %u")}},
        {QStringLiteral("kitty"),
         {QStringLiteral("kitty"), QStringLiteral("Kitty"), QStringLiteral("kitty"),
          QStringLiteral("kitty")}},
        {QStringLiteral("code"),
         {QStringLiteral("code"), QStringLiteral("VS Code"), QStringLiteral("visual-studio-code"),
          QStringLiteral("code")}},
    };

    const AppLookup lookup = [&](const QString& id) -> std::optional<AppMetadata> {
        if (const auto it = desktopDb.find(normalizeAppId(id)); it != desktopDb.end()) {
            return it->second;
        }
        return std::nullopt;
    };

    // Duplicate firefox pin (via .desktop suffix & canonical id) must be deduplicated in order.
    const QStringList pinned{
        QStringLiteral("kitty.desktop"),
        QStringLiteral("firefox.desktop"),
        QStringLiteral("org.mozilla.firefox"),
        QStringLiteral("code"),
    };

    const QVector<WindowState> windows{
        WindowState{.address = QStringLiteral("0x1"), .appClass = QStringLiteral("firefox"), .title = QStringLiteral("Tab 1")},
        WindowState{.address = QStringLiteral("0x2"), .appClass = QStringLiteral("Firefox"), .title = QStringLiteral("Tab 2")},
        WindowState{.address = QStringLiteral("0x3"), .appClass = QStringLiteral("spotify"), .title = QStringLiteral("Track A")},
        WindowState{.address = QStringLiteral("0x4"), .appClass = QStringLiteral("spotify"), .title = QStringLiteral("Track B")},
        WindowState{.address = QStringLiteral("0x5"), .appClass = QStringLiteral("mpv"), .title = QStringLiteral("Clip")},
    };

    const QVector<DockEntry> entries = reconcile(pinned, windows, lookup);

    QCOMPARE(entries.size(), 5);

    // Pinned order preserved: kitty, firefox, code
    QCOMPARE(entries[0].appId, QStringLiteral("kitty"));
    QVERIFY(entries[0].pinned);
    QVERIFY(!entries[0].running);
    QCOMPARE(entries[0].windowCount, 0);

    QCOMPARE(entries[1].appId, QStringLiteral("org.mozilla.firefox"));
    QCOMPARE(entries[1].title, QStringLiteral("Firefox"));
    QVERIFY(entries[1].pinned);
    QVERIFY(entries[1].running);
    QCOMPARE(entries[1].windowCount, 2);
    QCOMPARE(entries[1].windowAddresses, (QStringList{QStringLiteral("0x1"), QStringLiteral("0x2")}));

    QCOMPARE(entries[2].appId, QStringLiteral("code"));
    QVERIFY(entries[2].pinned);
    QVERIFY(!entries[2].running);

    // Unpinned running apps appended in first-seen order: spotify (2 windows), mpv (1 window)
    QCOMPARE(entries[3].appId, QStringLiteral("spotify"));
    QVERIFY(!entries[3].pinned);
    QVERIFY(entries[3].running);
    QCOMPARE(entries[3].windowCount, 2);
    QCOMPARE(entries[3].windowAddresses, (QStringList{QStringLiteral("0x3"), QStringLiteral("0x4")}));

    QCOMPARE(entries[4].appId, QStringLiteral("mpv"));
    QCOMPARE(entries[4].title, QStringLiteral("Clip"));
    QVERIFY(!entries[4].pinned);
    QVERIFY(entries[4].running);
    QCOMPARE(entries[4].windowCount, 1);
}

void TestDockMath::magnifiedLayoutRestSymmetryAndPeak() {
    const DockLayoutMetrics m{
        .iconSize = 52.0,
        .maxScale = 1.7,
        .spacing = 6.0,
        .padX = 10.0,
        .magRange = 150.8,
    };

    constexpr int kCount = 7;
    const double expectedRestWidth = 2.0 * m.padX + kCount * m.iconSize + (kCount - 1) * m.spacing;

    // Rest layout (not hovering)
    const DockLayoutResult rest = computeMagnifiedLayout(kCount, 0.0, false, m);
    QCOMPARE(rest.geometries.size(), kCount);
    QVERIFY(std::abs(rest.capsuleWidth - expectedRestWidth) < 1e-9);
    for (int i = 0; i < kCount; ++i) {
        QCOMPARE(rest.geometries[i].scale, 1.0);
        QCOMPARE(rest.geometries[i].size, m.iconSize);
        QCOMPARE(rest.geometries[i].liftY, 0.0);
    }

    // Hover at exact center of the middle slot (index 3) -> exact symmetry & peak at slot 3
    const double centerHoverX = rest.geometries[3].centerX;
    const DockLayoutResult mag = computeMagnifiedLayout(kCount, centerHoverX, true, m);
    QCOMPARE(mag.geometries.size(), kCount);
    QVERIFY(mag.capsuleWidth > rest.capsuleWidth);

    QVERIFY(std::abs(mag.geometries[3].scale - m.maxScale) < 1e-9);
    QVERIFY(std::abs(mag.geometries[3].size - m.iconSize * m.maxScale) < 1e-9);
    QVERIFY(mag.geometries[3].liftY > 0.0);

    // Exact bilateral symmetry around center
    for (int i = 0; i < kCount / 2; ++i) {
        const int j = kCount - 1 - i;
        QVERIFY(std::abs(mag.geometries[i].scale - mag.geometries[j].scale) < 1e-9);
        QVERIFY(std::abs(mag.geometries[i].size - mag.geometries[j].size) < 1e-9);
        QVERIFY(std::abs(mag.geometries[i].liftY - mag.geometries[j].liftY) < 1e-9);
        QVERIFY(std::abs((mag.geometries[i].centerX + mag.geometries[j].centerX) - mag.capsuleWidth) < 1e-9);
    }

    // Monotonic falloff away from cursor
    QVERIFY(mag.geometries[3].scale > mag.geometries[2].scale);
    QVERIFY(mag.geometries[2].scale > mag.geometries[1].scale);
    QVERIFY(mag.geometries[1].scale > mag.geometries[0].scale);
}

void TestDockMath::magnifiedLayoutFalloffAndZeroAllocReuse() {
    const DockLayoutMetrics m{
        .iconSize = 50.0,
        .maxScale = 1.6,
        .spacing = 6.0,
        .padX = 8.0,
        .magRange = 120.0,
    };

    // 10 icons: hovering over icon 0 leaves far icons (> 120px away) at exact scale 1.0
    QVector<SlotGeometry> buffer;
    buffer.reserve(16);
    const SlotGeometry* initialDataPtr = buffer.constData();

    const double hoverSlot0 = m.padX + 0.5 * m.iconSize;
    const double width = computeMagnifiedLayout(10, hoverSlot0, true, m, buffer);

    QVERIFY(width > 0.0);
    QCOMPARE(buffer.size(), 10);
    QCOMPARE(buffer.constData(), initialDataPtr); // Zero heap reallocation on reuse

    QVERIFY(std::abs(buffer[0].scale - m.maxScale) < 1e-9);
    QVERIFY(buffer[1].scale > 1.0 && buffer[1].scale < m.maxScale);
    QVERIFY(buffer[2].scale > 1.0 && buffer[2].scale < buffer[1].scale);
    // Slot 3 rest center is 3 * 56 = 168px > magRange(120) away from slot 0
    for (int i = 3; i < 10; ++i) {
        QCOMPARE(buffer[i].scale, 1.0);
        QCOMPARE(buffer[i].size, m.iconSize);
        QCOMPARE(buffer[i].liftY, 0.0);
    }

    // Empty count
    QCOMPARE(computeMagnifiedLayout(0, 0.0, true, m, buffer), 0.0);
    QVERIFY(buffer.isEmpty());
}

void TestDockMath::hitTestSlotPrecision() {
    const DockLayoutMetrics m{
        .iconSize = 52.0,
        .maxScale = 1.7,
        .spacing = 6.0,
        .padX = 10.0,
        .magRange = 150.8,
    };

    const DockLayoutResult rest = computeMagnifiedLayout(5, 0.0, false, m);
    for (int i = 0; i < 5; ++i) {
        QCOMPARE(hitTestSlot(rest.geometries, rest.geometries[i].centerX), i);
    }

    // Outside left/right capsule padding
    QCOMPARE(hitTestSlot(rest.geometries, 0.0), -1);
    QCOMPARE(hitTestSlot(rest.geometries, rest.capsuleWidth), -1);

    // Inside spacing gap between slot 0 and slot 1
    const double gapMid = 0.5 * (rest.geometries[0].centerX + 0.5 * rest.geometries[0].size
                                 + rest.geometries[1].centerX - 0.5 * rest.geometries[1].size);
    QCOMPARE(hitTestSlot(rest.geometries, gapMid), -1);

    // Magnified layout hit testing matches magnified slot centers
    const DockLayoutResult mag = computeMagnifiedLayout(5, rest.geometries[2].centerX, true, m);
    for (int i = 0; i < 5; ++i) {
        QCOMPARE(hitTestSlot(mag.geometries, mag.geometries[i].centerX), i);
    }

    // Empty slots
    QCOMPARE(hitTestSlot({}, 25.0), -1);
}

void TestDockMath::dockMinimizeRectOwnershipAndPlanning() {
    // Ownership rules match DockRects.owns
    QVERIFY(dockOwnsWindow(u"DP-1", u"DP-1", u"", false));
    QVERIFY(!dockOwnsWindow(u"DP-1", u"DP-2", u"", false));
    QVERIFY(dockOwnsWindow(u"DP-1", u"DP-2", u"DP-1", false));
    QVERIFY(!dockOwnsWindow(u"DP-2", u"DP-1", u"DP-1", false));
    QVERIFY(dockOwnsWindow(u"DP-1", u"", u"", true));
    QVERIFY(!dockOwnsWindow(u"DP-1", u"", u"", false));

    // Initial planning: later entries override earlier entries for the same window address.
    const QVector<DockMinimizeRectEntry> entries{
        {{QStringLiteral("0x10"), QStringLiteral("0x20")}, QRect(100, 120, 56, 56)},
        {{QStringLiteral("0x20")}, QRect(400, 120, 56, 56)}, // later entry wins for 0x20
        {{QStringLiteral("0x30")}, QRect(200, 120, 0, 56)},  // invalid width ignored
        {{QStringLiteral("0x40")}, QRect(260, 120, 56, 56)}, // filtered out by owns
    };

    const auto owns = [](const QString& addr) { return addr != QLatin1String("0x40"); };
    const DockMinimizeRectPlan p1 = planDockMinimizeRects(entries, owns, {});
    QCOMPARE(p1.wanted.size(), 2);
    QCOMPARE(p1.wanted[0], (DockMinimizeRectTarget{QStringLiteral("0x10"), QRect(100, 120, 56, 56)}));
    QCOMPARE(p1.wanted[1], (DockMinimizeRectTarget{QStringLiteral("0x20"), QRect(400, 120, 56, 56)}));
    QCOMPARE(p1.toSet, p1.wanted);
    QVERIFY(p1.toClear.isEmpty());

    // Diffing: unchanged address is skipped, moved address is updated, removed address is cleared.
    const QVector<DockMinimizeRectEntry> entries2{
        {{QStringLiteral("0x10")}, QRect(100, 120, 56, 56)}, // unchanged
        {{QStringLiteral("0x50")}, QRect(320, 110, 72, 72)}, // new
    };
    const DockMinimizeRectPlan p2 = planDockMinimizeRects(entries2, owns, p1.wanted);
    QCOMPARE(p2.toSet.size(), 1);
    QCOMPARE(p2.toSet[0], (DockMinimizeRectTarget{QStringLiteral("0x50"), QRect(320, 110, 72, 72)}));
    QCOMPARE(p2.toClear, (QStringList{QStringLiteral("0x20")}));
    QCOMPARE(p2.wanted.size(), 2);
}

void TestDockMath::foreignToplevelAddressParsing() {
    QCOMPARE(ForeignToplevelClient::parseWindowAddress(u"0x5654ab12c340"), 0x5654ab12c340ULL);
    QCOMPARE(ForeignToplevelClient::parseWindowAddress(u"0X5654AB12C340"), 0x5654ab12c340ULL);
    QCOMPARE(ForeignToplevelClient::parseWindowAddress(u"  5654ab12c340  "), 0x5654ab12c340ULL);
    QCOMPARE(ForeignToplevelClient::parseWindowAddress(u"0x0"), 0ULL);
    QCOMPARE(ForeignToplevelClient::parseWindowAddress(u""), 0ULL);
    QCOMPARE(ForeignToplevelClient::parseWindowAddress(u"0xzzzz"), 0ULL);
    QCOMPARE(ForeignToplevelClient::parseWindowAddress(u"0x123456789abcdef01"), 0ULL);
}

void TestDockMath::pinnedReorderingAndToggle() {
    const QStringList order{
        QStringLiteral("org.lerp.Files"),
        QStringLiteral("firefox"),
        QStringLiteral("kitty"),
        QStringLiteral("uninstalled.app"),
    };
    const QStringList visible{
        QStringLiteral("org.lerp.Files"),
        QStringLiteral("firefox"),
        QStringLiteral("kitty"),
    };

    // Move first pinned icon to end of visible prefix; unseen entry preserved at tail.
    QCOMPARE(reorderPinnedIds(order, visible, 0, 2, false),
             (QStringList{QStringLiteral("firefox"), QStringLiteral("kitty"),
                          QStringLiteral("org.lerp.Files"), QStringLiteral("uninstalled.app")}));

    // Move last pinned icon to front.
    QCOMPARE(reorderPinnedIds(order, visible, 2, 0, false),
             (QStringList{QStringLiteral("kitty"), QStringLiteral("org.lerp.Files"),
                          QStringLiteral("firefox"), QStringLiteral("uninstalled.app")}));

    // Drag Apps slot from tail into index 1 of pinned prefix.
    const QStringList withApps = reorderPinnedIds(order, visible, 5, 1, true);
    QCOMPARE(withApps,
             (QStringList{QStringLiteral("org.lerp.Files"), QStringLiteral("__apps"),
                          QStringLiteral("firefox"), QStringLiteral("kitty"),
                          QStringLiteral("uninstalled.app")}));

    // Reset Apps slot removes "__apps".
    QCOMPARE(removeAppsSlotPin(withApps), order);

    // Toggle pin removes existing (ignoring .desktop suffix / case) and appends new.
    QCOMPARE(togglePinnedId(order, QStringLiteral("FIREFOX.desktop")),
             (QStringList{QStringLiteral("org.lerp.Files"), QStringLiteral("kitty"),
                          QStringLiteral("uninstalled.app")}));
    QCOMPARE(togglePinnedId(order, QStringLiteral("code")),
             (QStringList{QStringLiteral("org.lerp.Files"), QStringLiteral("firefox"),
                          QStringLiteral("kitty"), QStringLiteral("uninstalled.app"),
                          QStringLiteral("code")}));
}

void TestDockMath::adaptiveDefaultTerminalPinResolution() {
    auto makeLookup = [](std::initializer_list<QString> installedIds) -> AppLookup {
        std::unordered_map<QString, AppMetadata> db;
        for (const QString& id : installedIds) {
            db.emplace(normalizeAppId(id), AppMetadata{id, id, id, id});
        }
        return [db = std::move(db)](const QString& rawId) -> std::optional<AppMetadata> {
            if (const auto it = db.find(normalizeAppId(rawId)); it != db.end()) {
                return it->second;
            }
            return std::nullopt;
        };
    };

    const QStringList defaultPins{
        QStringLiteral("org.lerp.Files"),
        QStringLiteral("com.mitchellh.ghostty"),
        QStringLiteral("firefox"),
        QStringLiteral("org.lerp.Settings"),
    };

    // Ghostty installed alongside another terminal: keeps Ghostty without duplicates.
    const auto archLookup = makeLookup({
        QStringLiteral("org.lerp.Files"),
        QStringLiteral("com.mitchellh.ghostty"),
        QStringLiteral("firefox"),
        QStringLiteral("kitty"),
        QStringLiteral("org.lerp.Settings"),
    });
    QCOMPARE(resolveInstalledPinnedIds(defaultPins, archLookup),
             (QStringList{QStringLiteral("org.lerp.Files"), QStringLiteral("com.mitchellh.ghostty"),
                          QStringLiteral("firefox"), QStringLiteral("org.lerp.Settings")}));

    // Ghostty absent: falls back to GNOME Console before GNOME Terminal.
    const auto ubuntuLookup = makeLookup({
        QStringLiteral("org.lerp.Files"),
        QStringLiteral("org.gnome.Console"),
        QStringLiteral("org.gnome.Terminal"),
        QStringLiteral("firefox"),
        QStringLiteral("org.lerp.Settings"),
    });
    QCOMPARE(resolveInstalledPinnedIds(defaultPins, ubuntuLookup),
             (QStringList{QStringLiteral("org.lerp.Files"), QStringLiteral("org.gnome.Console"),
                          QStringLiteral("firefox"), QStringLiteral("org.lerp.Settings")}));

    // Minimal system: respects fallback precedence (Alacritty before xfce4-terminal).
    const auto alacrittyLookup = makeLookup({
        QStringLiteral("org.lerp.Files"),
        QStringLiteral("Alacritty"),
        QStringLiteral("xfce4-terminal"),
    });
    QCOMPARE(resolveInstalledPinnedIds(defaultPins, alacrittyLookup),
             (QStringList{QStringLiteral("org.lerp.Files"), QStringLiteral("Alacritty")}));

    // Short "ghostty" pin also triggers fallback when missing.
    const auto footLookup = makeLookup({
        QStringLiteral("org.codeberg.dnkl.foot"),
        QStringLiteral("firefox"),
    });
    QCOMPARE(resolveInstalledPinnedIds(
                 {QStringLiteral("ghostty"), QStringLiteral("__apps"), QStringLiteral("firefox")},
                 footLookup),
             (QStringList{QStringLiteral("org.codeberg.dnkl.foot"), QStringLiteral("__apps"),
                          QStringLiteral("firefox")}));

    // Custom pins without Ghostty never inject an unwanted terminal.
    QCOMPARE(resolveInstalledPinnedIds(
                 {QStringLiteral("org.lerp.Files"), QStringLiteral("firefox")},
                 ubuntuLookup),
             (QStringList{QStringLiteral("org.lerp.Files"), QStringLiteral("firefox")}));

    // Explicit installed terminal alongside missing Ghostty suppresses fallback injection.
    const auto multiTermLookup = makeLookup({
        QStringLiteral("org.lerp.Files"),
        QStringLiteral("org.gnome.Console"),
        QStringLiteral("wezterm"),
    });
    QCOMPARE(resolveInstalledPinnedIds(
                 {QStringLiteral("org.lerp.Files"), QStringLiteral("com.mitchellh.ghostty"), QStringLiteral("wezterm")},
                 multiTermLookup),
             (QStringList{QStringLiteral("org.lerp.Files"), QStringLiteral("wezterm")}));
}

void TestDockMath::dragTargetComputation() {
    const QVector<double> centers{50.0, 110.0, 170.0, 230.0};

    // Pinned-to-pinned uses midpoints between adjacent visual centers.
    QCOMPARE(computeDockDragTarget(centers, 40.0, 2, false), 0);
    QCOMPARE(computeDockDragTarget(centers, 85.0, 0, false), 1);
    QCOMPARE(computeDockDragTarget(centers, 145.0, 0, false), 2);
    QCOMPARE(computeDockDragTarget(centers, 250.0, 0, false), 3);

    // Dragging Apps from tail keeps tail index when dropped past all pinned centers.
    QCOMPARE(computeDockDragTarget(centers, 45.0, 6, true), 0);
    QCOMPARE(computeDockDragTarget(centers, 120.0, 6, true), 2);
    QCOMPARE(computeDockDragTarget(centers, 260.0, 6, true), 6);

    // Empty pinned list keeps current index.
    QCOMPARE(computeDockDragTarget({}, 100.0, 4, false), 4);
}

QTEST_MAIN(TestDockMath)
#include "tst_dock_math.moc"

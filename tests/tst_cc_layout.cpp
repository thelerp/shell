#include "overlays/ControlCenterLayout.hpp"

#include <QtTest>

using namespace lerp::shell;
using namespace lerp::shell::cc_layout;

class TstControlCenterLayout final : public QObject {
    Q_OBJECT

private slots:
    void parseAndFormatRoundTrip() {
        const auto p1 = parseEntry(QStringLiteral("nowplaying:2x2@0,0"));
        QVERIFY(p1.has_value());
        QCOMPARE(p1->id, QStringLiteral("nowplaying"));
        QCOMPARE(p1->w, 2);
        QCOMPARE(p1->h, 2);
        QVERIFY(p1->hasPos);
        QCOMPARE(p1->col, 0);
        QCOMPARE(p1->row, 0);
        QCOMPARE(formatEntry(p1->id, p1->w, p1->h, p1->col, p1->row, true),
                 QStringLiteral("nowplaying:2x2@0,0"));

        // Invalid size snaps back to default size
        const auto p2 = parseEntry(QStringLiteral("sound:3x3@1,2"));
        QVERIFY(p2.has_value());
        QCOMPARE(p2->w, 4);
        QCOMPARE(p2->h, 1);
        QCOMPARE(p2->col, 0); // clamped to 4 - 4 = 0
        QCOMPARE(p2->row, 2);

        // Tall 1x2 sound slider is allowed
        const auto p3 = parseEntry(QStringLiteral("sound:1x2@3,1"));
        QVERIFY(p3.has_value());
        QCOMPARE(p3->w, 1);
        QCOMPARE(p3->h, 2);
        QCOMPARE(p3->col, 3);
        QCOMPARE(p3->row, 1);
    }

    void moveSwapAndDisplace() {
        const QStringList base = {
            QStringLiteral("airplane:1x1@0,0"),
            QStringLiteral("keepawake:1x1@1,0"),
            QStringLiteral("darkmode:1x1@2,0"),
            QStringLiteral("nightshift:1x1@3,0"),
        };

        // Dragging airplane onto keepawake should cleanly swap them.
        const auto moved = moveTo(base, QStringLiteral("airplane"), 1, 0);
        QVERIFY(moved.has_value());
        const auto plan = layout(*moved);
        QCOMPARE(plan.items.size(), 4);

        auto findItem = [&](const QString& id) -> PlacedControl {
            for (const auto& it : plan.items) {
                if (it.id == id) return it;
            }
            return {};
        };
        QCOMPARE(findItem(QStringLiteral("airplane")).col, 1);
        QCOMPARE(findItem(QStringLiteral("airplane")).row, 0);
        QCOMPARE(findItem(QStringLiteral("keepawake")).col, 0);
        QCOMPARE(findItem(QStringLiteral("keepawake")).row, 0);
    }

    void resizeCycleAndSetSize() {
        QStringList list = {
            QStringLiteral("sound:4x1@0,0"),
            QStringLiteral("display:4x1@0,1"),
        };
        // Cycle sound: 4x1 -> 2x1 -> 1x2 -> 4x1
        auto r1 = resize(list, QStringLiteral("sound"));
        QVERIFY(r1.has_value());
        QCOMPARE(parseEntry((*r1)[0])->w, 2);
        QCOMPARE(parseEntry((*r1)[0])->h, 1);

        auto r2 = resize(*r1, QStringLiteral("sound"));
        QVERIFY(r2.has_value());
        QCOMPARE(parseEntry((*r2)[0])->w, 1);
        QCOMPARE(parseEntry((*r2)[0])->h, 2);

        auto r3 = resize(*r2, QStringLiteral("sound"));
        QVERIFY(r3.has_value());
        QCOMPARE(parseEntry((*r3)[0])->w, 4);
        QCOMPARE(parseEntry((*r3)[0])->h, 1);

        QCOMPARE(nearestSize(QStringLiteral("sound"), 1.1, 1.9), (ControlSize{1, 2}));
        QCOMPARE(nearestSize(QStringLiteral("nowplaying"), 3.8, 1.1), (ControlSize{4, 1}));
    }

    void addRemoveAndCompactPreservesHidden() {
        auto filter = [](const QString& id) { return id != QLatin1String("wifi"); };
        const QStringList base = {
            QStringLiteral("airplane:1x1@0,0"),
            QStringLiteral("keepawake:1x1@0,2"),
            QStringLiteral("wifi"),
        };
        const QStringList compacted = compactEmptyRows(base, filter);
        QCOMPARE(indexOfControl(compacted, QStringLiteral("wifi")), 2);
        const auto ka = parseEntry(compacted[1]);
        QVERIFY(ka.has_value());
        QCOMPARE(ka->row, 1); // empty row 1 removed!

        // Add gaming at (1, 0)
        const auto added = addAt(compacted, QStringLiteral("gaming"), 1, 0, filter);
        QVERIFY(added.has_value());
        QVERIFY(indexOfControl(*added, QStringLiteral("gaming")) >= 0);
        QVERIFY(indexOfControl(*added, QStringLiteral("wifi")) >= 0);

        // Remove gaming
        const QStringList removed = remove(*added, QStringLiteral("gaming"), filter);
        QCOMPARE(indexOfControl(removed, QStringLiteral("gaming")), -1);
        QVERIFY(indexOfControl(removed, QStringLiteral("wifi")) >= 0);
    }

    void radiiAndLabels() {
        QCOMPARE(sizeLabel(1, 1), QStringLiteral("Small"));
        QCOMPARE(sizeLabel(2, 1), QStringLiteral("Medium"));
        QCOMPARE(sizeLabel(2, 2), QStringLiteral("Large"));
        QCOMPARE(sizeLabel(4, 1), QStringLiteral("Wide"));
        QCOMPARE(sizeLabel(4, 2), QStringLiteral("Extra Large"));
        QCOMPARE(sizeLabel(1, 2), QStringLiteral("Tall"));

        QCOMPARE(cornerRadiusFor(QStringLiteral("sound"), 4, 1), 26.0);
        QCOMPARE(cornerRadiusFor(QStringLiteral("sound"), 1, 2), 32.0);
        QCOMPARE(cornerRadiusFor(QStringLiteral("nowplaying"), 2, 2), 28.0);
        QCOMPARE(cornerRadiusFor(QStringLiteral("nowplaying"), 4, 1), 26.0);
        QCOMPARE(cornerRadiusFor(QStringLiteral("focus"), 2, 1), 32.0);
        QCOMPARE(cornerRadiusFor(QStringLiteral("focus"), 2, 2), 28.0);
    }

    void pluginsCategoryAndIdHelpers() {
        bool foundPlugins = false;
        for (const ControlCategory& cat : categories()) {
            if (cat.id == QLatin1String("plugins")) {
                foundPlugins = true;
                QCOMPARE(cat.label, QStringLiteral("Plugins"));
                QCOMPARE(cat.glyph, QStringLiteral("bolt"));
                QCOMPARE(cat.c1, QColor(0xC7, 0x7D, 0xFF));
                QCOMPARE(cat.c2, QColor(0xAF, 0x52, 0xDE));
            }
        }
        QVERIFY(foundPlugins);

        QCOMPARE(pluginControlId(QStringLiteral("acme.toggle")), QStringLiteral("plugin/acme.toggle"));
        QVERIFY(isPluginControlId(u"plugin/acme.toggle"));
        QVERIFY(isPluginControlId(u"plugin/acme.toggle:2x1@0,0"));
        QVERIFY(!isPluginControlId(u"wifi"));
        QVERIFY(!isPluginControlId(u"sound:4x1@0,2"));
        QCOMPARE(pluginIdOf(u"plugin/acme.toggle"), QStringLiteral("acme.toggle"));
        QCOMPARE(pluginIdOf(u"plugin/acme.toggle:2x2@1,0"), QStringLiteral("acme.toggle"));
        QCOMPARE(pluginIdOf(u"wifi"), QString());
    }

    void makePluginSpecToggleAndSlider() {
        plugin::ControlTileState toggle1x1;
        toggle1x1.pluginId = QStringLiteral("demo.caffeine");
        toggle1x1.title = QStringLiteral("Caffeine");
        toggle1x1.icon = QStringLiteral("coffee");
        toggle1x1.kind = QStringLiteral("toggle");
        toggle1x1.size = QStringLiteral("1x1");

        const ControlSpec s1 = makePluginSpec(toggle1x1);
        QCOMPARE(s1.id, QStringLiteral("plugin/demo.caffeine"));
        QCOMPARE(s1.label, QStringLiteral("Caffeine"));
        QCOMPARE(s1.glyph, QStringLiteral("coffee"));
        QCOMPARE(s1.category, QStringLiteral("plugins"));
        QVERIFY(!s1.isSlider);
        QCOMPARE(s1.defaultW, 1);
        QCOMPARE(s1.defaultH, 1);
        QCOMPARE(s1.sizes, (QVector<ControlSize>{{1, 1}, {2, 1}, {2, 2}}));

        plugin::ControlTileState toggleFallback;
        toggleFallback.pluginId = QStringLiteral("demo.fallback");
        toggleFallback.size = QStringLiteral("4x1"); // not allowed for toggle -> fallback 2x1
        const ControlSpec s2 = makePluginSpec(toggleFallback);
        QCOMPARE(s2.label, QStringLiteral("demo.fallback"));
        QCOMPARE(s2.glyph, QStringLiteral("bolt"));
        QCOMPARE(s2.defaultW, 2);
        QCOMPARE(s2.defaultH, 1);

        plugin::ControlTileState sliderTile;
        sliderTile.pluginId = QStringLiteral("demo.gamma");
        sliderTile.title = QStringLiteral("Gamma");
        sliderTile.icon = QStringLiteral("sun");
        sliderTile.kind = QStringLiteral("slider");
        const ControlSpec s3 = makePluginSpec(sliderTile);
        QCOMPARE(s3.id, QStringLiteral("plugin/demo.gamma"));
        QCOMPARE(s3.label, QStringLiteral("Gamma"));
        QCOMPARE(s3.glyph, QStringLiteral("sun"));
        QCOMPARE(s3.category, QStringLiteral("plugins"));
        QVERIFY(s3.isSlider);
        QCOMPARE(s3.defaultW, 4);
        QCOMPARE(s3.defaultH, 1);
        QCOMPARE(s3.sizes, (QVector<ControlSize>{{4, 1}, {2, 1}, {1, 2}}));
    }

    void dynamicPluginExtraSpecsOperations() {
        plugin::ControlTileState toggleTile;
        toggleTile.pluginId = QStringLiteral("demo.toggle");
        toggleTile.title = QStringLiteral("Demo Toggle");
        toggleTile.kind = QStringLiteral("toggle");
        toggleTile.size = QStringLiteral("2x1");

        plugin::ControlTileState sliderTile;
        sliderTile.pluginId = QStringLiteral("demo.slider");
        sliderTile.title = QStringLiteral("Demo Slider");
        sliderTile.kind = QStringLiteral("slider");

        const QVector<ControlSpec> extraSpecs = {
            makePluginSpec(toggleTile),
            makePluginSpec(sliderTile),
        };
        const QString toggleId = pluginControlId(toggleTile.pluginId);
        const QString sliderId = pluginControlId(sliderTile.pluginId);

        QCOMPARE(findDef(toggleId), nullptr);
        QVERIFY(findDef(toggleId, extraSpecs) != nullptr);
        QVERIFY(findDef(sliderId, extraSpecs) != nullptr);

        QCOMPARE(cornerRadiusFor(sliderId, 4, 1, extraSpecs), 26.0);
        QCOMPARE(cornerRadiusFor(sliderId, 1, 2, extraSpecs), 32.0);
        QCOMPARE(cornerRadiusFor(toggleId, 2, 2, extraSpecs), 28.0);
        QCOMPARE(nearestSize(sliderId, 1.1, 1.9, extraSpecs), (ControlSize{1, 2}));

        const QStringList base = {
            QStringLiteral("airplane:1x1@0,0"),
            QStringLiteral("keepawake:1x1@1,0"),
        };
        const auto withToggle = add(base, toggleId, {}, extraSpecs);
        QVERIFY(withToggle.has_value());
        const auto withBoth = add(*withToggle, sliderId, {}, extraSpecs);
        QVERIFY(withBoth.has_value());

        const ControlLayoutPlan plan = layout(*withBoth, kCell, kGap, 18.0, extraSpecs);
        QCOMPARE(plan.items.size(), 4);

        auto findPlaced = [&](const ControlLayoutPlan& p, const QString& id) -> PlacedControl {
            for (const PlacedControl& it : p.items) {
                if (it.id == id) return it;
            }
            return {};
        };
        const PlacedControl placedToggle = findPlaced(plan, toggleId);
        const PlacedControl placedSlider = findPlaced(plan, sliderId);
        QCOMPARE(placedToggle.col, 2);
        QCOMPARE(placedToggle.row, 0);
        QCOMPARE(placedToggle.w, 2);
        QCOMPARE(placedToggle.h, 1);
        QCOMPARE(placedSlider.col, 0);
        QCOMPARE(placedSlider.row, 1);
        QCOMPARE(placedSlider.w, 4);
        QCOMPARE(placedSlider.h, 1);
        QCOMPARE(placedSlider.y, kCell + 18.0); // plugin slider row respects sliderGap

        // Cycle resize on plugin toggle (2x1 -> 2x2) and plugin slider (4x1 -> 2x1 -> 1x2)
        const auto resizedToggle = resize(*withBoth, toggleId, {}, extraSpecs);
        QVERIFY(resizedToggle.has_value());
        const auto parsedToggle = parseEntry((*resizedToggle)[indexOfControl(*resizedToggle, toggleId)], extraSpecs);
        QVERIFY(parsedToggle.has_value());
        QCOMPARE(parsedToggle->w, 2);
        QCOMPARE(parsedToggle->h, 2);

        const auto resizedSlider1 = resize(*withBoth, sliderId, {}, extraSpecs);
        QVERIFY(resizedSlider1.has_value());
        const auto parsedSlider1 = parseEntry((*resizedSlider1)[indexOfControl(*resizedSlider1, sliderId)], extraSpecs);
        QVERIFY(parsedSlider1.has_value());
        QCOMPARE(parsedSlider1->w, 2);
        QCOMPARE(parsedSlider1->h, 1);

        const auto resizedSlider2 = resize(*resizedSlider1, sliderId, {}, extraSpecs);
        QVERIFY(resizedSlider2.has_value());
        const auto parsedSlider2 = parseEntry((*resizedSlider2)[indexOfControl(*resizedSlider2, sliderId)], extraSpecs);
        QVERIFY(parsedSlider2.has_value());
        QCOMPARE(parsedSlider2->w, 1);
        QCOMPARE(parsedSlider2->h, 2);

        // Move plugin toggle to (0, 0), displacing airplane & keepawake
        const auto moved = moveTo(*withBoth, toggleId, 0, 0, {}, extraSpecs);
        QVERIFY(moved.has_value());
        const ControlLayoutPlan movedPlan = layout(*moved, kCell, kGap, kGap, extraSpecs);
        const PlacedControl movedToggle = findPlaced(movedPlan, toggleId);
        QCOMPARE(movedToggle.col, 0);
        QCOMPARE(movedToggle.row, 0);

        // Remove plugin toggle while keeping plugin slider intact
        const QStringList afterRemove = remove(*moved, toggleId, {}, extraSpecs);
        QCOMPARE(indexOfControl(afterRemove, toggleId), -1);
        QVERIFY(indexOfControl(afterRemove, sliderId) >= 0);
    }
};

QTEST_MAIN(TstControlCenterLayout)
#include "tst_cc_layout.moc"

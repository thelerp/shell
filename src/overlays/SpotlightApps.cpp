#include "overlays/SpotlightWindow.hpp"

#include "overlays/SpotlightInternal.hpp"
#include "platform/AppCatalog.hpp"
#include "surfaces/DockModel.hpp"

#include <lerp/core/TypedSettings.h>
#include <lerp/kit/Declarative.hpp>
#include <lerp/kit/Glyphs.hpp>
#include <lerp/kit/LerpKit.hpp>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <unordered_set>
#include <utility>
#include <vector>

namespace lerp::shell {

namespace {

constexpr std::array<const char*, 9> kCategoryDisplayOrder = {{
    "Games",
    "Productivity & Finance",
    "Internet & Social",
    "Developer Tools",
    "Graphics & Design",
    "Music & Video",
    "Education & Science",
    "Utilities",
    "System",
}};

[[nodiscard]] QString classifyDesktopCategories(const QStringList& categories) {
    auto hasAny = [&](std::initializer_list<const char*> tokens) -> bool {
        for (const char* tok : tokens) {
            if (categories.contains(QLatin1String(tok), Qt::CaseInsensitive)) return true;
        }
        return false;
    };

    if (hasAny({"Game"})) return QStringLiteral("Games");
    if (hasAny({"Office", "Finance"})) return QStringLiteral("Productivity & Finance");
    if (hasAny({"Network", "WebBrowser"})) return QStringLiteral("Internet & Social");
    if (hasAny({"Development"})) return QStringLiteral("Developer Tools");
    if (hasAny({"Graphics"})) return QStringLiteral("Graphics & Design");
    if (hasAny({"AudioVideo", "Audio", "Video"})) return QStringLiteral("Music & Video");
    if (hasAny({"Education", "Science"})) return QStringLiteral("Education & Science");
    if (hasAny({"Settings", "System"})) return QStringLiteral("System");
    return QStringLiteral("Utilities");
}

template <typename TileArray>
void clearTileStates(TileArray& tiles) {
    for (auto& t : tiles) {
        t.appIndex = -1;
        t.filteredIdx = -1;
        t.hovered = false;
    }
}

} // namespace

void SpotlightWindow::buildAppsCard() {
    using namespace lerp::kit;
    using namespace spotlight_detail;

    m_appsHeader = new QQuickItem();
    m_appsHeader->setImplicitWidth(static_cast<qreal>(kAppsWindowWidth));
    m_appsHeader->setImplicitHeight(kAppsHeaderH);
    m_appsHeader->setHeight(kAppsHeaderH);

    ui::Glyph(QStringLiteral("appstore"), kHeaderGlyphSize, m_appsHeader)
        .ref(m_appsHeaderGlyph)
        .pos(Tokens::Space::Xl, (kAppsHeaderH - kHeaderGlyphSize) * 0.5);

    ui::HitArea(m_appsHeader)
        .ref(m_appsBackHit)
        .rect(Tokens::Space::Sm, Tokens::Space::Sm,
              Tokens::ControlSize::Lg, kAppsHeaderH - Tokens::Space::Lg)
        .z(2.0)
        .onClick([this]() {
            setMode(Mode::All, true);
            if (m_searchField) m_searchField->focusInput();
        });

    ui::Box(m_appsHeader)
        .ref(m_appsDotsBg)
        .curve(CornerCurve::Circular)
        .size(Tokens::ControlSize::Sm, Tokens::ControlSize::Sm)
        .bg(Qt::transparent, kCatPillRadius)
        .children(
            ui::ZStack()
                .fixedSize(Tokens::ControlSize::Sm, Tokens::ControlSize::Sm)
                .children(
                    ui::Glyph(QStringLiteral("dots"), kHeaderGlyphSize)
                        .ref(m_appsDotsGlyph)
                        .zAlign(ZAlign::Center),
                    ui::HitArea()
                        .ref(m_appsDotsHit)
                        .z(2.0)
                        .zAlign(ZAlign::Fill)
                        .onHover([this](bool hovered) {
                            m_appsDotsHovered = hovered;
                            updateAppsDotsVisuals();
                        })
                        .onClick([this]() {
                            toggleAppsViewMode();
                            if (m_searchField) m_searchField->focusInput();
                        })));

    m_appsCatClip = new QQuickItem();
    m_appsCatClip->setClip(true);
    m_appsCatClip->setImplicitHeight(kAppsCatRowH);
    m_appsCatClip->setHeight(kAppsCatRowH);

    ui::HitArea(m_appsCatClip)
        .ref(m_appsCatWheelHit)
        .z(0.0)
        .onWheel([this](int deltaY) { scrollCategoryStrip(deltaY); });

    ui::HStack(m_appsCatClip)
        .ref(m_appsCatRow)
        .z(1.0)
        .fixedHeight(kCatPillH)
        .align(FlexAlign::Center)
        .spacing(Tokens::Space::Sm)
        .padding(Tokens::Space::None, Tokens::Space::Lg);

    for (int i = 0; i < kMaxCategories; ++i) {
        CategoryPillUi& ui = m_appsCatPills[static_cast<size_t>(i)];
        ui::ZStack()
            .ref(ui.root)
            .fixedHeight(kCatPillH)
            .visible(false)
            .children(
                ui::HStack()
                    .ref(ui.pill)
                    .fixedHeight(kCatPillH)
                    .align(FlexAlign::Center)
                    .padding(Tokens::Space::None, Tokens::Space::Md)
                    .curve(CornerCurve::Circular)
                    .zAlign(ZAlign::Fill)
                    .children(
                        ui::Text()
                            .ref(ui.label)
                            .font(Tokens::Type::Label, QFont::Normal)),
                ui::HitArea()
                    .ref(ui.hit)
                    .z(2.0)
                    .zAlign(ZAlign::Fill)
                    .onHover([this, i](bool hovered) {
                        m_appsCatPills[static_cast<size_t>(i)].hovered = hovered;
                        updateCategoryPillVisuals();
                    })
                    .onWheel([this](int deltaY) { scrollCategoryStrip(deltaY); })
                    .onClick([this, i]() {
                        const QString cat = m_appsCatPills[static_cast<size_t>(i)].category;
                        if (cat.isEmpty()) return;
                        m_selectedCategory = (m_selectedCategory == cat) ? QString() : cat;
                        m_appsSelectedIndex = -1;
                        updateCategoryPillVisuals();
                        refreshAppsGrid();
                        if (m_searchField) m_searchField->focusInput();
                    }));
        m_appsCatRow->addChild(ui.root, 0.0);
    }

    m_appsScroll = new lerp::kit::ScrollView();
    m_appsScroll->setContentPadding(Tokens::Space::Xs, Tokens::Space::Lg);
    m_appsScroll->setContentSpacing(kAppTileGap);

    ui::HStack()
        .ref(m_appsSuggestedRow.row)
        .fixedHeight(kAppTileH)
        .spacing(kAppTileGap)
        .justify(FlexJustify::Start)
        .align(FlexAlign::Start);

    for (int col = 0; col < kAppsColumns; ++col) {
        AppTileUi& t = m_appsSuggestedRow.tiles[static_cast<size_t>(col)];
        t = makeAppTile(
            [this, col](bool hovered) {
                m_appsSuggestedRow.tiles[static_cast<size_t>(col)].hovered = hovered;
                updateAppTileVisuals();
            },
            [this, col]() {
                const int appIdx = m_appsSuggestedRow.tiles[static_cast<size_t>(col)].appIndex;
                if (appIdx >= 0) launchAppIndex(appIdx);
            });
        m_appsSuggestedRow.row->addChild(t.root, 0.0);
    }

    ui::VStack()
        .ref(m_appsSuggestedWrap)
        .spacing(Tokens::Space::None)
        .visible(false)
        .children(
            ui::Child(m_appsSuggestedRow.row),
            ui::HStack()
                .ref(m_appsSuggestedSep)
                .fixedHeight(kSuggestedSepH)
                .align(FlexAlign::Center)
                .children(
                    ui::Box()
                        .ref(m_appsSuggestedSepLine)
                        .fixedHeight(Tokens::Border::Hairline)
                        .grow(1.0)));

    m_appsScroll->content()->addChild(m_appsSuggestedWrap, 0.0);

    ui::Text(QStringLiteral("No Results"))
        .ref(m_appsEmptyLabel)
        .fontSize(Tokens::Type::Body)
        .align(TextAlign::Center)
        .visible(false);
    m_appsScroll->content()->addChild(m_appsEmptyLabel, 0.0);

    ui::VStack(m_panelGroup)
        .ref(m_appsCard)
        .z(1.0)
        .spacing(Tokens::Space::None)
        .padding(Tokens::Space::None)
        .clip(true)
        .visible(false)
        .children(
            ui::Child(m_appsHeader),
            ui::Box().ref(m_appsDivider).fixedHeight(Tokens::Border::Hairline),
            ui::Child(m_appsCatClip),
            ui::Child(m_appsScroll));
}

SpotlightWindow::AppTileUi SpotlightWindow::makeAppTile(
    std::function<void(bool hovered)> onHover,
    std::function<void()> onClick) {
    using namespace lerp::kit;
    using namespace spotlight_detail;

    AppTileUi t;
    ui::ZStack()
        .ref(t.root)
        .fixedSize(kAppTileW, kAppTileH)
        .clip(true)
        .children(
            ui::VStack()
                .ref(t.bg)
                .fixedSize(kAppTileW, kAppTileH)
                .padding(kAppTileTopPad, Tokens::Space::Xs, Tokens::Space::Xs, Tokens::Space::Xs)
                .spacing(kAppTileIconGap)
                .align(FlexAlign::Center)
                .radius(kAppTileRadius)
                .bg(Qt::transparent, kAppTileRadius)
                .zAlign(ZAlign::Fill)
                .children(
                    ui::ZStack()
                        .fixedSize(kAppIconSize, kAppIconSize)
                        .children(
                            ui::Img()
                                .ref(t.icon)
                                .size(kAppIconSize, kAppIconSize)
                                .fillMode(ImageItem::FillMode::PreserveAspectFit)
                                .radius(Tokens::Radius::None)
                                .zAlign(ZAlign::Fill),
                            ui::HStack()
                                .ref(t.fallbackBox)
                                .fixedSize(kAppIconSize, kAppIconSize)
                                .align(FlexAlign::Center)
                                .justify(FlexJustify::Center)
                                .radius(kAppTileRadius)
                                .visible(false)
                                .zAlign(ZAlign::Fill)
                                .children(
                                    ui::Text()
                                        .ref(t.fallbackInitial)
                                        .font(Tokens::Type::Metric, QFont::Bold)
                                        .align(TextAlign::Center))),
                    ui::Text()
                        .ref(t.nameLabel)
                        .fixedWidth(kAppTileW - Tokens::Space::Sm)
                        .font(Tokens::Type::Caption, QFont::Normal)
                        .align(TextAlign::Center)
                        .elide(TextElide::Right)
                        .maxLines(1)),
            ui::HitArea()
                .ref(t.hit)
                .z(2.0)
                .zAlign(ZAlign::Fill)
                .onHover(std::move(onHover))
                .onClick(std::move(onClick)));
    return t;
}

void SpotlightWindow::ensureAppsLoaded() {
    using namespace spotlight_detail;

    if (m_appsLoaded && m_appsScanTimer.isValid() && m_appsScanTimer.elapsed() < kAppsCacheTtlMs) {
        return;
    }
    m_apps = m_ctx.apps ? m_ctx.apps->launchableApps() : scanInstalledApps();
    m_appsLoaded = true;
    m_appsScanTimer.start();
    m_iconCache.clear();
    categorizeInstalledApps();
    rebuildAppCategories();
    rebuildSuggestedApps();
}

void SpotlightWindow::categorizeInstalledApps() {
    m_appCategories.clear();
    m_appCategories.reserve(m_apps.size());
    QHash<QString, int> counts;
    for (const InstalledApp& app : m_apps) {
        const QString cat = classifyDesktopCategories(app.categories);
        m_appCategories.push_back(cat);
        counts[cat] = counts.value(cat, 0) + 1;
    }

    m_availableCategories.clear();
    for (const char* name : kCategoryDisplayOrder) {
        const QString cat = QString::fromLatin1(name);
        if (counts.value(cat, 0) > 0) {
            m_availableCategories.push_back(cat);
        }
    }
}

void SpotlightWindow::rebuildAppCategories() {
    using namespace spotlight_detail;

    const int count = std::min<int>(static_cast<int>(m_availableCategories.size()), kMaxCategories);
    for (int i = 0; i < kMaxCategories; ++i) {
        CategoryPillUi& ui = m_appsCatPills[static_cast<size_t>(i)];
        ui.hovered = false;
        if (i < count) {
            ui.category = m_availableCategories[i];
            ui.label->setText(ui.category);
            setVisibleInLayout(ui.root, true);
            if (ui.pill) ui.pill->markLayoutDirty();
            if (ui.root) ui.root->markLayoutDirty();
        } else {
            ui.category.clear();
            setVisibleInLayout(ui.root, false);
        }
    }
    if (m_appsCatRow) {
        m_appsCatRow->relayout(true);
        const qreal rowW = m_appsCatRow->implicitWidth();
        m_appsCatRow->setSize(QSizeF(rowW, kCatPillH));
        m_appsCatRow->relayout(true);
    }
    updateCategoryPillVisuals();
}

void SpotlightWindow::rebuildSuggestedApps() {
    using namespace spotlight_detail;

    m_suggestedApps.clear();
    if (m_apps.isEmpty()) return;

    QHash<QString, int> byId;
    QHash<QString, int> byTail;
    byId.reserve(m_apps.size());
    for (qsizetype i = 0; i < m_apps.size(); ++i) {
        const QString idLower = m_apps[i].id.toLower();
        byId.insert(idLower, static_cast<int>(i));
        if (const qsizetype dot = idLower.lastIndexOf(u'.'); dot > 0 && dot + 1 < idLower.size()) {
            const QString tail = idLower.mid(dot + 1);
            if (!byTail.contains(tail)) byTail.insert(tail, static_cast<int>(i));
        }
    }

    std::unordered_set<int> used;
    const QStringList pinned = m_ctx.apps ? m_ctx.apps->pinnedIds() : QStringList{};
    for (const QString& rawId : pinned) {
        if (static_cast<int>(m_suggestedApps.size()) >= kAppsColumns) break;
        const QString key = normalizeAppId(rawId);
        if (key.isEmpty() || key == kDockAppsPinToken) continue;
        int idx = byId.value(key, -1);
        if (idx < 0) {
            if (const qsizetype dot = key.lastIndexOf(u'.'); dot > 0 && dot + 1 < key.size()) {
                idx = byTail.value(key.mid(dot + 1), -1);
            } else {
                idx = byTail.value(key, -1);
            }
        }
        if (idx >= 0 && used.insert(idx).second) {
            m_suggestedApps.push_back(idx);
        }
    }

    if (static_cast<int>(m_suggestedApps.size()) < kMinSuggestedFallback) {
        const int targetCount = std::min<int>(static_cast<int>(m_apps.size()), kAppsColumns);
        for (qsizetype i = 0; i < m_apps.size() && static_cast<int>(m_suggestedApps.size()) < targetCount; ++i) {
            const int idx = static_cast<int>(i);
            if (used.insert(idx).second) {
                m_suggestedApps.push_back(idx);
            }
        }
    }
}

bool SpotlightWindow::shouldShowSuggestedRow() const noexcept {
    if (m_mode != Mode::Apps || m_appsListView || !m_selectedCategory.isEmpty() || m_suggestedApps.empty()) {
        return false;
    }
    const QString q = m_searchField ? m_searchField->text().trimmed() : QString();
    return q.isEmpty();
}

void SpotlightWindow::toggleAppsViewMode() {
    using namespace spotlight_detail;

    m_appsListView = !m_appsListView;
    updateAppsDotsVisuals();
    if (m_mode == Mode::Apps) {
        refreshAppsGrid();
        syncLayout(false);
        const qreal targetW = m_appsListView
            ? static_cast<qreal>(m_homeW)
            : static_cast<qreal>(m_appsGridW);
        startPanelSizeAnim(targetW, static_cast<qreal>(m_contentHeight),
                           kAppsCardRadius, m_open && !isReduceMotion());
    }
}

void SpotlightWindow::refreshAppsGrid() {
    using namespace spotlight_detail;

    const QString query = m_searchField ? m_searchField->text().trimmed() : QString();
    m_filteredApps.clear();

    struct ScoredApp {
        int index;
        int score;
    };
    std::vector<ScoredApp> scored;
    scored.reserve(static_cast<size_t>(m_apps.size()));

    for (qsizetype i = 0; i < m_apps.size(); ++i) {
        if (!m_selectedCategory.isEmpty() && i < m_appCategories.size()
            && m_appCategories[i] != m_selectedCategory) {
            continue;
        }
        const InstalledApp& app = m_apps[i];
        const int best = scoreWeightedFields(query, {
            {app.name, 1, 1},
            {app.genericName, 3, 4},
            {app.comment, 1, 2},
            {app.id, 2, 3},
        });
        if (best < 0) continue;
        scored.push_back({static_cast<int>(i), best});
    }

    if (!query.isEmpty()) {
        std::stable_sort(scored.begin(), scored.end(), [](const ScoredApp& a, const ScoredApp& b) {
            return a.score > b.score;
        });
    }

    m_filteredApps.reserve(scored.size());
    for (const ScoredApp& s : scored) m_filteredApps.push_back(s.index);

    if (m_filteredApps.empty()) {
        m_appsSelectedIndex = -1;
    } else if (!query.isEmpty()) {
        m_appsSelectedIndex = 0;
    } else if (m_appsSelectedIndex >= static_cast<int>(m_filteredApps.size())) {
        m_appsSelectedIndex = static_cast<int>(m_filteredApps.size()) - 1;
    }

    if (m_appsListView) {
        rebuildAppsList();
        updateAppListVisuals();
    } else {
        rebuildAppsGrid();
        updateAppTileVisuals();
    }
    if (m_appsScroll) m_appsScroll->scrollToTop();
}

void SpotlightWindow::populateAppTile(AppTileUi& t, int appIndex, int filteredIdx) {
    using namespace spotlight_detail;

    t.hovered = false;
    if (appIndex >= 0 && appIndex < m_apps.size()) {
        const InstalledApp& app = m_apps[appIndex];
        t.appIndex = appIndex;
        t.filteredIdx = filteredIdx;
        setVisibleInLayout(t.root, true);
        t.nameLabel->setText(app.name);
        t.nameLabel->setCustomColor(m_pal.fg);

        const QImage img = cachedAppIcon(app, kAppIconSize);
        if (!img.isNull()) {
            t.icon->setImage(img);
            setVisibleInLayout(t.icon, true);
            setVisibleInLayout(t.fallbackBox, false);
        } else {
            t.icon->setImage(QImage());
            setVisibleInLayout(t.icon, false);
            t.fallbackBox->setCustomBackground(m_pal.tile, kAppTileRadius);
            t.fallbackInitial->setText(app.name.isEmpty() ? QStringLiteral("?") : app.name.left(1).toUpper());
            t.fallbackInitial->setCustomColor(m_pal.fg);
            setVisibleInLayout(t.fallbackBox, true);
            t.fallbackBox->relayout(true);
        }
        t.bg->markLayoutDirty();
        t.root->markLayoutDirty();
    } else {
        t.appIndex = -1;
        t.filteredIdx = -1;
        setVisibleInLayout(t.root, false);
    }
}

SpotlightWindow::AppGridRowUi& SpotlightWindow::ensureAppsRowPool(size_t rowIndex) {
    using namespace lerp::kit;
    using namespace spotlight_detail;

    while (m_appsRowPool.size() <= rowIndex) {
        const size_t rIdx = m_appsRowPool.size();
        AppGridRowUi rowUi;
        ui::HStack()
            .ref(rowUi.row)
            .fixedHeight(kAppTileH)
            .spacing(kAppTileGap)
            .justify(FlexJustify::Start)
            .align(FlexAlign::Start);

        for (int col = 0; col < kAppsColumns; ++col) {
            AppTileUi& t = rowUi.tiles[static_cast<size_t>(col)];
            t = makeAppTile(
                [this, rIdx, col](bool hovered) {
                    if (rIdx >= m_appsRowPool.size()) return;
                    AppTileUi& tile = m_appsRowPool[rIdx].tiles[static_cast<size_t>(col)];
                    tile.hovered = hovered;
                    if (hovered && tile.filteredIdx >= 0) {
                        m_appsSelectedIndex = tile.filteredIdx;
                    }
                    updateAppTileVisuals();
                },
                [this, rIdx, col]() {
                    if (rIdx >= m_appsRowPool.size()) return;
                    const int idx = m_appsRowPool[rIdx].tiles[static_cast<size_t>(col)].filteredIdx;
                    if (idx >= 0) launchFilteredApp(idx);
                });
            rowUi.row->addChild(t.root, 0.0);
        }

        m_appsScroll->content()->addChild(rowUi.row, 0.0);
        m_appsRowPool.push_back(rowUi);
    }
    return m_appsRowPool[rowIndex];
}

void SpotlightWindow::rebuildAppsGrid() {
    using namespace lerp::kit;
    using namespace spotlight_detail;

    for (AppListRowUi& row : m_appsListPool) {
        setVisibleInLayout(row.root, false);
        row.filteredIdx = -1;
        row.hovered = false;
    }

    if (m_appsScroll) {
        m_appsScroll->setContentPadding(Tokens::Space::Xs, Tokens::Space::Lg);
        m_appsScroll->setContentSpacing(kAppTileGap);
    }

    const bool showSuggested = shouldShowSuggestedRow();
    if (m_appsSuggestedWrap) {
        m_appsSuggestedWrap->setVisibleInLayout(showSuggested);
        if (showSuggested) {
            for (int col = 0; col < kAppsColumns; ++col) {
                const int appIdx = (col < static_cast<int>(m_suggestedApps.size()))
                    ? m_suggestedApps[static_cast<size_t>(col)]
                    : -1;
                populateAppTile(m_appsSuggestedRow.tiles[static_cast<size_t>(col)], appIdx, -1);
            }
            if (m_appsSuggestedSepLine) m_appsSuggestedSepLine->setCustomBackground(m_pal.sep, 0.0);
            m_appsSuggestedRow.row->markLayoutDirty();
            m_appsSuggestedWrap->markLayoutDirty();
        } else {
            clearTileStates(m_appsSuggestedRow.tiles);
        }
    }

    const size_t total = m_filteredApps.size();
    const size_t rowCount = (total + static_cast<size_t>(kAppsColumns) - 1) / static_cast<size_t>(kAppsColumns);

    for (size_t r = 0; r < rowCount; ++r) {
        AppGridRowUi& rowUi = ensureAppsRowPool(r);
        rowUi.row->setVisibleInLayout(true);

        for (int col = 0; col < kAppsColumns; ++col) {
            const size_t idx = r * static_cast<size_t>(kAppsColumns) + static_cast<size_t>(col);
            AppTileUi& t = rowUi.tiles[static_cast<size_t>(col)];
            if (idx < total) {
                populateAppTile(t, m_filteredApps[idx], static_cast<int>(idx));
            } else {
                populateAppTile(t, -1, -1);
            }
        }
        rowUi.row->markLayoutDirty();
    }

    for (size_t r = rowCount; r < m_appsRowPool.size(); ++r) {
        m_appsRowPool[r].row->setVisibleInLayout(false);
        clearTileStates(m_appsRowPool[r].tiles);
    }

    if (m_appsEmptyLabel) {
        m_appsEmptyLabel->setVisibleInLayout(total == 0);
    }
    if (m_appsScroll) {
        m_appsScroll->content()->relayout(true);
        m_appsScroll->syncContentGeometry();
    }
}

SpotlightWindow::AppListRowUi& SpotlightWindow::ensureAppsListRowPool(size_t rowIndex) {
    using namespace lerp::kit;
    using namespace spotlight_detail;

    while (m_appsListPool.size() <= rowIndex) {
        const int rIdx = static_cast<int>(m_appsListPool.size());
        AppListRowUi ui;

        ui::ZStack()
            .ref(ui.root)
            .fixedHeight(kAppListRowH)
            .children(
                ui::HStack()
                    .ref(ui.bg)
                    .fixedHeight(kAppListRowH)
                    .align(FlexAlign::Center)
                    .spacing(Tokens::Space::Md)
                    .padding(Tokens::Space::None, Tokens::Space::Md)
                    .radius(kAppListRowRadius)
                    .zAlign(ZAlign::Fill)
                    .children(
                        ui::ZStack()
                            .fixedSize(kAppListIconSize, kAppListIconSize)
                            .children(
                                ui::Img()
                                    .ref(ui.icon)
                                    .size(kAppListIconSize, kAppListIconSize)
                                    .fillMode(ImageItem::FillMode::PreserveAspectFit)
                                    .radius(Tokens::Radius::Sm)
                                    .zAlign(ZAlign::Fill),
                                ui::HStack()
                                    .ref(ui.fallbackBox)
                                    .fixedSize(kAppListIconSize, kAppListIconSize)
                                    .align(FlexAlign::Center)
                                    .justify(FlexJustify::Center)
                                    .radius(Tokens::Radius::Sm)
                                    .visible(false)
                                    .zAlign(ZAlign::Fill)
                                    .children(
                                        ui::Text()
                                            .ref(ui.fallbackInitial)
                                            .font(Tokens::Type::Label, QFont::Bold)
                                            .align(TextAlign::Center))),
                        ui::Text()
                            .ref(ui.nameLabel)
                            .font(Tokens::Type::Body, QFont::Medium)
                            .elide(TextElide::Right)
                            .maxLines(1)
                            .grow(1.0),
                        ui::Text()
                            .ref(ui.categoryLabel)
                            .font(Tokens::Type::Caption, QFont::Normal)
                            .align(TextAlign::End)),
                ui::HitArea()
                    .ref(ui.hit)
                    .z(2.0)
                    .zAlign(ZAlign::Fill)
                    .onHover([this, rIdx](bool hovered) {
                        if (rIdx < 0 || static_cast<size_t>(rIdx) >= m_appsListPool.size()) return;
                        AppListRowUi& row = m_appsListPool[static_cast<size_t>(rIdx)];
                        row.hovered = hovered;
                        if (hovered && row.filteredIdx >= 0 && m_appsSelectedIndex != row.filteredIdx) {
                            m_appsSelectedIndex = row.filteredIdx;
                        }
                        updateAppListVisuals();
                    })
                    .onClick([this, rIdx]() {
                        if (rIdx < 0 || static_cast<size_t>(rIdx) >= m_appsListPool.size()) return;
                        const int idx = m_appsListPool[static_cast<size_t>(rIdx)].filteredIdx;
                        if (idx >= 0) launchFilteredApp(idx);
                    }));

        m_appsScroll->content()->addChild(ui.root, 0.0);
        m_appsListPool.push_back(ui);
    }
    return m_appsListPool[rowIndex];
}

void SpotlightWindow::rebuildAppsList() {
    using namespace lerp::kit;
    using namespace spotlight_detail;

    if (m_appsSuggestedWrap) {
        m_appsSuggestedWrap->setVisibleInLayout(false);
        clearTileStates(m_appsSuggestedRow.tiles);
    }
    for (AppGridRowUi& rowUi : m_appsRowPool) {
        rowUi.row->setVisibleInLayout(false);
        clearTileStates(rowUi.tiles);
    }

    if (m_appsScroll) {
        m_appsScroll->setContentPadding(Tokens::Space::Xs, Tokens::Space::Sm);
        m_appsScroll->setContentSpacing(kRowGap);
    }

    const size_t total = m_filteredApps.size();
    for (size_t i = 0; i < total; ++i) {
        const int appIdx = m_filteredApps[i];
        const InstalledApp& app = m_apps[appIdx];
        AppListRowUi& ui = ensureAppsListRowPool(i);
        ui.filteredIdx = static_cast<int>(i);
        ui.hovered = false;
        setVisibleInLayout(ui.root, true);
        ui.nameLabel->setText(app.name);
        const QString cat = (appIdx >= 0 && appIdx < m_appCategories.size()) ? m_appCategories[appIdx] : QString();
        ui.categoryLabel->setText(cat);
        ui.categoryLabel->setVisibleInLayout(!cat.isEmpty());

        const QImage img = cachedAppIcon(app, kAppListIconSize);
        if (!img.isNull()) {
            ui.icon->setImage(img);
            setVisibleInLayout(ui.icon, true);
            setVisibleInLayout(ui.fallbackBox, false);
        } else {
            ui.icon->setImage(QImage());
            setVisibleInLayout(ui.icon, false);
            ui.fallbackInitial->setText(app.name.isEmpty() ? QStringLiteral("?") : app.name.left(1).toUpper());
            setVisibleInLayout(ui.fallbackBox, true);
            ui.fallbackBox->markLayoutDirty();
        }
        ui.bg->markLayoutDirty();
        ui.root->markLayoutDirty();
    }

    for (size_t i = total; i < m_appsListPool.size(); ++i) {
        setVisibleInLayout(m_appsListPool[i].root, false);
        m_appsListPool[i].filteredIdx = -1;
        m_appsListPool[i].hovered = false;
    }

    if (m_appsEmptyLabel) {
        m_appsEmptyLabel->setVisibleInLayout(total == 0);
    }
    if (m_appsScroll) {
        m_appsScroll->content()->relayout(true);
        m_appsScroll->syncContentGeometry();
    }
}

void SpotlightWindow::updateCategoryPillVisuals() {
    using namespace spotlight_detail;

    const QColor inactiveBg = withAlpha(m_pal.fg, m_pal.dark ? 31 : 18);
    const QColor hoverBg = withAlpha(m_pal.fg, m_pal.dark ? 48 : 30);
    const QColor activeFg = lerp::kit::Theme::readableOn(m_pal.accent);

    for (CategoryPillUi& ui : m_appsCatPills) {
        if (ui.category.isEmpty() || !ui.pill || !ui.label) continue;
        const bool active = (m_selectedCategory == ui.category);
        const QColor bg = active ? m_pal.accent : (ui.hovered ? hoverBg : inactiveBg);
        ui.pill->setCustomBackground(bg, kCatPillRadius);
        ui.label->setCustomColor(active ? activeFg : m_pal.fg);
        ui.label->setFontWeight(active ? QFont::Medium : QFont::Normal);
    }
}

void SpotlightWindow::updateAppsDotsVisuals() {
    using namespace spotlight_detail;

    if (!m_appsDotsBg) return;
    const QColor bg = m_appsDotsHovered ? m_pal.hover : (m_appsListView ? m_pal.tile : Qt::transparent);
    m_appsDotsBg->setCustomBackground(bg, kCatPillRadius);
}

void SpotlightWindow::updateAppTileVisuals() {
    using namespace spotlight_detail;

    const QColor tileHighlight = withAlpha(m_pal.fg, m_pal.dark ? 36 : 22);
    auto styleTile = [&](AppTileUi& t, bool active) {
        if (t.appIndex < 0 || !t.bg) return;
        t.bg->setCustomBackground(active ? tileHighlight : Qt::transparent, kAppTileRadius);
        if (t.nameLabel) t.nameLabel->setCustomColor(m_pal.fg);
        if (t.fallbackBox) {
            t.fallbackBox->setCustomBackground(m_pal.tile, kAppTileRadius);
        }
        if (t.fallbackInitial) t.fallbackInitial->setCustomColor(m_pal.fg);
    };

    if (shouldShowSuggestedRow()) {
        for (AppTileUi& t : m_appsSuggestedRow.tiles) {
            styleTile(t, t.hovered);
        }
    }

    for (AppGridRowUi& rowUi : m_appsRowPool) {
        for (AppTileUi& t : rowUi.tiles) {
            if (t.filteredIdx < 0) continue;
            styleTile(t, t.hovered || (t.filteredIdx == m_appsSelectedIndex));
        }
    }
}

void SpotlightWindow::updateAppListVisuals() {
    using namespace spotlight_detail;

    const QColor selFg = lerp::kit::Theme::readableOn(m_pal.accent);
    QColor selCat = selFg;
    selCat.setAlpha(200);
    const QColor selBadge(255, 255, 255, 42);

    for (AppListRowUi& ui : m_appsListPool) {
        if (ui.filteredIdx < 0 || !ui.bg) continue;
        const bool sel = ui.hovered || (ui.filteredIdx == m_appsSelectedIndex);
        ui.bg->setCustomBackground(sel ? m_pal.accent : Qt::transparent, kAppListRowRadius);
        ui.nameLabel->setCustomColor(sel ? selFg : m_pal.fg);
        ui.categoryLabel->setCustomColor(sel ? selCat : m_pal.fg3);
        if (ui.fallbackBox) {
            ui.fallbackBox->setCustomBackground(sel ? selBadge : m_pal.tile, lerp::kit::Tokens::Radius::Sm);
            ui.fallbackInitial->setCustomColor(sel ? selFg : m_pal.fg);
        }
    }
}

void SpotlightWindow::scrollCategoryStrip(int wheelDeltaY) {
    if (!m_appsCatClip || !m_appsCatRow) return;
    const qreal viewW = m_appsCatClip->width();
    const qreal contentW = m_appsCatRow->implicitWidth();
    const qreal maxScroll = std::max<qreal>(0.0, contentW - viewW);
    if (maxScroll <= 0.0) {
        m_catScrollX = 0.0;
    } else {
        const qreal step = (wheelDeltaY > 0 ? -48.0 : 48.0);
        m_catScrollX = std::clamp(m_catScrollX + step, 0.0, maxScroll);
    }
    m_appsCatRow->setX(-m_catScrollX);
}

void SpotlightWindow::ensureSelectedAppVisible() {
    using namespace spotlight_detail;

    if (!m_appsScroll || m_appsSelectedIndex < 0) return;
    qreal itemTop = 0.0;
    qreal itemBot = 0.0;
    if (m_appsListView) {
        const qreal pitch = kAppListRowH + kRowGap;
        itemTop = lerp::kit::Tokens::Space::Xs + static_cast<qreal>(m_appsSelectedIndex) * pitch;
        itemBot = itemTop + kAppListRowH;
    } else {
        const qreal headerOffset = shouldShowSuggestedRow()
            ? (kAppTileH + kSuggestedSepH + kAppTileGap)
            : 0.0;
        const int row = m_appsSelectedIndex / kAppsColumns;
        const qreal pitch = kAppTileH + kAppTileGap;
        itemTop = lerp::kit::Tokens::Space::Xs + headerOffset + static_cast<qreal>(row) * pitch;
        itemBot = itemTop + kAppTileH;
    }
    m_appsScroll->ensureRangeVisible(itemTop, itemBot, lerp::kit::Tokens::Space::Xs);
}

void SpotlightWindow::moveAppSelection(int delta) {
    if (m_filteredApps.empty()) return;
    const int n = static_cast<int>(m_filteredApps.size());
    if (m_appsSelectedIndex < 0) {
        m_appsSelectedIndex = (delta >= 0) ? 0 : (n - 1);
    } else {
        m_appsSelectedIndex = std::clamp(m_appsSelectedIndex + delta, 0, n - 1);
    }
    if (m_appsListView) {
        updateAppListVisuals();
    } else {
        updateAppTileVisuals();
    }
    ensureSelectedAppVisible();
}

void SpotlightWindow::launchAppIndex(int appIndex) {
    if (!m_open || appIndex < 0 || appIndex >= m_apps.size()) return;
    const InstalledApp app = m_apps[appIndex];
    closeOverlay();
    if (m_ctx.actions) m_ctx.actions->launchDesktopApp(app);
}

void SpotlightWindow::launchFilteredApp(int filteredIdx) {
    if (!m_open || filteredIdx < 0 || filteredIdx >= static_cast<int>(m_filteredApps.size())) return;
    launchAppIndex(m_filteredApps[static_cast<size_t>(filteredIdx)]);
}

} // namespace lerp::shell

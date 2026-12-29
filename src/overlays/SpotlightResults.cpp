#include "overlays/SpotlightWindow.hpp"

#include "overlays/SpotlightInternal.hpp"
#include "overlays/SpotlightSearch.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "plugins/PluginHost.hpp"

#include <lerp/core/ClipboardBridge.h>
#include <lerp/core/EmojiData.h>
#include <lerp/core/TypedSettings.h>
#include <lerp/kit/Components.hpp>
#include <lerp/kit/Declarative.hpp>
#include <lerp/kit/Glyphs.hpp>
#include <lerp/kit/LerpKit.hpp>

#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QPainter>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QSet>
#include <QStandardPaths>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace lerp::shell {

class EmojiGlyphItem final : public QQuickPaintedItem {
public:
    explicit EmojiGlyphItem(QQuickItem* parent = nullptr)
        : QQuickPaintedItem(parent) {
        setOpaquePainting(false);
        setAntialiasing(true);
    }

    void setGlyph(const QString& glyph, const QString& fontFamily, int pixelSize) {
        if (m_glyph == glyph && m_fontFamily == fontFamily && m_pixelSize == pixelSize) return;
        m_glyph = glyph;
        m_fontFamily = fontFamily;
        m_pixelSize = pixelSize;
        update();
    }

    void setColor(const QColor& color) {
        if (m_color == color) return;
        m_color = color;
        update();
    }

    void paint(QPainter* painter) override {
        if (!painter || m_glyph.isEmpty()) return;
        painter->setRenderHint(QPainter::TextAntialiasing, true);
        QFont font = m_fontFamily.isEmpty()
            ? lerp::kit::Theme::instance().uiFont(m_pixelSize, QFont::Normal)
            : QFont(m_fontFamily);
        font.setPixelSize(m_pixelSize);
        painter->setFont(font);
        painter->setPen(m_color);
        painter->drawText(QRectF(0.0, 0.0, width(), height()), Qt::AlignCenter, m_glyph);
    }

protected:
    void itemChange(ItemChange change, const ItemChangeData& value) override {
        QQuickPaintedItem::itemChange(change, value);
        if (change == ItemDevicePixelRatioHasChanged) update();
    }

private:
    QString m_glyph;
    QString m_fontFamily;
    int m_pixelSize = lerp::kit::Tokens::Type::TitleLg;
    QColor m_color = Qt::white;
};

namespace {

struct SystemActionSpec {
    const char* id;
    const char* title;
    const char* subtitle;
    const char* glyph;
};

constexpr SystemActionSpec kSystemActions[] = {
    {"settings",      "Settings",        "Open Lerp Settings",               "gear"},
    {"wallpaper",     "Wallpaper",       "Choose desktop wallpaper",         "photo"},
    {"darkmode",      "Dark Mode",       "Toggle light and dark appearance", "contrast"},
    {"gaming",        "Gaming Mode",     "Toggle reduced shell overhead",    "gamepad"},
    {"forcequit",     "Force Quit",      "Force quit an unresponsive app",   "close"},
    {"overview",      "Mission Control", "Show workspace overview",          "layers"},
    {"controlcenter", "Control Center",  "Open quick settings",              "cc"},
    {"notifications", "Notifications",   "Open Notification Center",         "bell"},
    {"lock",          "Lock",            "Lock screen",                      "lock"},
    {"sleep",         "Sleep",           "Suspend system",                   "moon"},
    {"restart",       "Restart",         "Reboot system",                    "restart"},
    {"shutdown",      "Shut Down",       "Power off system",                 "power"},
};

[[nodiscard]] bool isImageExtension(const QString& suffixLower) {
    return suffixLower == QLatin1String("png") || suffixLower == QLatin1String("jpg")
        || suffixLower == QLatin1String("jpeg") || suffixLower == QLatin1String("webp")
        || suffixLower == QLatin1String("gif") || suffixLower == QLatin1String("svg")
        || suffixLower == QLatin1String("bmp") || suffixLower == QLatin1String("avif");
}

template <typename Vec>
void appendRankedResults(Vec& dest, Vec& items, bool sortByScore, int maxResults = -1) {
    if (sortByScore) {
        std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
            return a.score > b.score;
        });
    }
    if (maxResults >= 0 && static_cast<int>(items.size()) > maxResults) {
        items.resize(static_cast<size_t>(maxResults));
    }
    for (auto& item : items) dest.push_back(std::move(item));
}

} // namespace

void SpotlightWindow::buildResultsCard() {
    using namespace lerp::kit;
    using namespace spotlight_detail;

    m_resultsHeader = new QQuickItem();
    m_resultsHeader->setImplicitWidth(static_cast<qreal>(kHomeTotalWidth));
    m_resultsHeader->setImplicitHeight(kResultsHeaderH);
    m_resultsHeader->setHeight(kResultsHeaderH);

    ui::Glyph(QStringLiteral("search"), kHeaderGlyphSize, m_resultsHeader)
        .ref(m_resultsHeaderGlyph)
        .pos(Tokens::Space::Xl, (kResultsHeaderH - kHeaderGlyphSize) * 0.5);

    ui::HitArea(m_resultsHeader)
        .ref(m_resultsBackHit)
        .rect(Tokens::Space::Sm, Tokens::Space::Sm,
              Tokens::ControlSize::Lg, kResultsHeaderH - Tokens::Space::Lg)
        .z(2.0)
        .onClick([this]() {
            if (m_mode != Mode::All) {
                setMode(Mode::All, true);
                if (m_searchField) m_searchField->focusInput();
            }
        });

    m_resultsScroll = new lerp::kit::ScrollView();
    m_resultsScroll->setContentPadding(Tokens::Space::Xs, Tokens::Space::Sm);
    m_resultsScroll->setContentSpacing(kRowGap);

    ui::Text()
        .ref(m_resultsEmptyLabel)
        .fontSize(Tokens::Type::BodySm)
        .align(TextAlign::Center)
        .visible(false);
    m_resultsScroll->content()->addChild(m_resultsEmptyLabel, 0.0);

    ui::VStack(m_panelGroup)
        .ref(m_resultsCard)
        .z(1.0)
        .fixedWidth(static_cast<qreal>(kHomeTotalWidth))
        .spacing(Tokens::Space::None)
        .padding(Tokens::Space::None)
        .clip(true)
        .visible(false)
        .children(
            ui::Child(m_resultsHeader),
            ui::Box().ref(m_resultsDivider).fixedHeight(Tokens::Border::Hairline),
            ui::Child(m_resultsScroll));
}

void SpotlightWindow::refreshResults() {
    using namespace spotlight_detail;

    m_results.clear();
    if (m_ctx.settings && !m_ctx.settings->spotlight().spotlightEnabled.get()) {
        m_selectedIndex = -1;
        rebuildResultRows();
        updateSelectionVisuals();
        return;
    }

    const QString rawQuery = m_searchField ? m_searchField->text() : QString();
    const QString trimmed = rawQuery.trimmed();

    QString headerGlyph = QStringLiteral("search");
    switch (m_mode) {
    case Mode::All:
        if (rawQuery.startsWith(QLatin1String("cb "), Qt::CaseInsensitive)) {
            headerGlyph = QStringLiteral("clipboard");
            populateClipboardResults(rawQuery.mid(3).trimmed());
        } else if (rawQuery.startsWith(u':')) {
            headerGlyph = QStringLiteral("smile");
            populateEmojiResults(rawQuery.mid(1).trimmed());
        } else if (rawQuery.startsWith(QLatin1String("file "), Qt::CaseInsensitive)
                   || rawQuery.startsWith(QLatin1String("find "), Qt::CaseInsensitive)) {
            headerGlyph = QStringLiteral("folder");
            populateFileResults(rawQuery.mid(5).trimmed(), kMaxModeResults);
        } else if (!trimmed.isEmpty()) {
            populateAllResults(trimmed);
        }
        break;
    case Mode::Files:
        headerGlyph = QStringLiteral("folder");
        populateFileResults(trimmed, kMaxModeResults);
        break;
    case Mode::Actions:
        headerGlyph = QStringLiteral("layers");
        populateActionResults(trimmed);
        break;
    case Mode::Clipboard:
        headerGlyph = QStringLiteral("clipboard");
        populateClipboardResults(trimmed);
        break;
    case Mode::Emoji:
        headerGlyph = QStringLiteral("smile");
        populateEmojiResults(trimmed);
        break;
    case Mode::Apps:
        break;
    }

    if (m_resultsHeaderGlyph) m_resultsHeaderGlyph->setKind(headerGlyph);
    m_selectedIndex = m_results.empty() ? -1 : 0;
    rebuildResultRows();
    updateSelectionVisuals();
    if (m_resultsScroll) m_resultsScroll->scrollToTop();
}

void SpotlightWindow::populateAllResults(const QString& query) {
    using namespace spotlight_detail;

    const auto* sp = m_ctx.settings ? &m_ctx.settings->spotlight() : nullptr;
    if (sp && !sp->spotlightEnabled.get()) return;

    const QStringList order = normalizeProviderOrder(
        sp ? sp->providerOrder.get() : QStringList{});

    for (const QString& provider : order) {
        if (provider == QLatin1String("apps")) {
            if (!sp || sp->spotlightApps.get()) {
                populateAppResults(query, kMaxAllApps);
            }
        } else if (provider == QLatin1String("files")) {
            if ((!sp || sp->spotlightFiles.get()) && query.size() >= 2) {
                populateFileResults(query, kMaxAllFiles);
            }
        } else if (provider == QLatin1String("calc")) {
            if (!sp || sp->spotlightCalc.get()) {
                populateMathResult(query);
            }
        } else if (provider == QLatin1String("actions")) {
            if (!sp || sp->spotlightActions.get()) {
                populateActionResults(query);
            }
        }
    }

    populatePluginSearchResults(query);
}

void SpotlightWindow::populateMathResult(const QString& query) {
    if (m_ctx.settings && !m_ctx.settings->spotlight().spotlightCalc.get()) return;
    const std::optional<double> mathVal = evaluateMath(query);
    if (!mathVal) return;
    const QString formatted = formatMathResult(*mathVal);
    if (formatted.isEmpty()) return;

    ResultItem item;
    item.kind = ResultKind::Math;
    item.title = QStringLiteral("= ") + formatted;
    item.subtitle = query;
    item.trailing = QStringLiteral("Copy ↵");
    item.payload = formatted;
    item.score = 100000;
    m_results.push_back(std::move(item));
}

void SpotlightWindow::populateAppResults(const QString& query, int maxResults) {
    using namespace spotlight_detail;

    if (m_ctx.settings && !m_ctx.settings->spotlight().spotlightApps.get()) return;

    std::vector<ResultItem> apps;
    apps.reserve(static_cast<size_t>(std::min<qsizetype>(m_apps.size(), 64)));

    for (qsizetype i = 0; i < m_apps.size(); ++i) {
        const InstalledApp& app = m_apps[i];
        const int best = scoreWeightedFields(query, {
            {app.name, 1, 1},
            {app.genericName, 3, 4},
            {app.comment, 1, 2},
            {app.id, 2, 3},
        });
        if (best < 0) continue;
        ResultItem item;
        item.kind = ResultKind::App;
        item.title = app.name;
        item.subtitle = !app.genericName.isEmpty() ? app.genericName : app.comment;
        item.trailing = QStringLiteral("App");
        item.appIndex = static_cast<int>(i);
        item.score = best;
        apps.push_back(std::move(item));
    }

    appendRankedResults(m_results, apps, !query.isEmpty(), maxResults);
}

void SpotlightWindow::ensureFilesScanned() {
    using namespace spotlight_detail;

    if (m_filesScanned) return;
    m_filesScanned = true;
    m_files.clear();

    const QStringList configured = m_ctx.settings
        ? m_ctx.settings->spotlight().searchLocations.get()
        : QStringList{};
    const bool hasCustomLocations = std::any_of(
        configured.cbegin(), configured.cend(),
        [](const QString& entry) { return !entry.trimmed().isEmpty(); });

    const QStringList roots = normalizeSearchLocations(configured);
    if (roots.isEmpty()) return;

    QSet<QString> seenPaths;
    auto addInfo = [&](const QFileInfo& fi) {
        const QString name = fi.fileName();
        if (name.isEmpty() || name.startsWith(u'.')) return;
        const QString absPath = fi.absoluteFilePath();
        const QString canonPath = fi.canonicalFilePath();
        const QString dedupKey = canonPath.isEmpty() ? absPath : canonPath;
        if (seenPaths.contains(dedupKey)) return;
        seenPaths.insert(dedupKey);

        FileEntry entry;
        entry.name = name;
        entry.fullPath = absPath;
        entry.displayPath = sys::compactHomePath(fi.absolutePath());
        entry.modifiedMs = fi.lastModified().toMSecsSinceEpoch();
        entry.isDir = fi.isDir();
        entry.isImage = !entry.isDir && isImageExtension(fi.suffix().toLower());
        m_files.push_back(std::move(entry));
    };

    auto scanLevel1 = [&](const QString& dirPath, QStringList* subdirsOut) {
        const QDir dir(dirPath);
        if (!dir.exists()) return;
        const QFileInfoList entries = dir.entryInfoList(
            QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Readable, QDir::Time);
        for (const QFileInfo& fi : entries) {
            if (m_files.size() >= kMaxScannedFiles) break;
            if (fi.fileName().startsWith(u'.')) continue;
            addInfo(fi);
            if (subdirsOut && fi.isDir() && !fi.isSymLink()) {
                subdirsOut->push_back(fi.absoluteFilePath());
            }
        }
    };

    auto scanLevel2 = [&](const QStringList& subdirs) {
        for (const QString& subPath : subdirs) {
            if (m_files.size() >= kMaxScannedFiles) break;
            const QDir sub(subPath);
            const QFileInfoList lvl2 = sub.entryInfoList(
                QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Readable, QDir::Time);
            int subCount = 0;
            for (const QFileInfo& sfi : lvl2) {
                if (m_files.size() >= kMaxScannedFiles || subCount >= 32) break;
                if (sfi.fileName().startsWith(u'.')) continue;
                addInfo(sfi);
                ++subCount;
            }
        }
    };

    if (!hasCustomLocations) {
        const QString home = roots.first();
        scanLevel1(home, nullptr);

        const QStringList subRoots = {
            QStandardPaths::writableLocation(QStandardPaths::DesktopLocation),
            QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
            QStandardPaths::writableLocation(QStandardPaths::DownloadLocation),
            QStandardPaths::writableLocation(QStandardPaths::PicturesLocation),
            QStandardPaths::writableLocation(QStandardPaths::MoviesLocation),
            QStandardPaths::writableLocation(QStandardPaths::MusicLocation),
        };

        QSet<QString> visitedRoots;
        visitedRoots.insert(home);
        QStringList subdirs;
        for (const QString& rootPath : subRoots) {
            if (m_files.size() >= kMaxScannedFiles) break;
            if (rootPath.isEmpty()) continue;
            const QFileInfo rfi(rootPath);
            if (!rfi.exists() || !rfi.isDir()) continue;
            const QString canon = rfi.canonicalFilePath();
            const QString key = canon.isEmpty() ? QDir::cleanPath(rootPath) : canon;
            if (visitedRoots.contains(key)) continue;
            visitedRoots.insert(key);
            scanLevel1(key, &subdirs);
        }
        scanLevel2(subdirs);
    } else {
        QStringList subdirs;
        for (const QString& rootPath : roots) {
            if (m_files.size() >= kMaxScannedFiles) break;
            scanLevel1(rootPath, &subdirs);
        }
        scanLevel2(subdirs);
    }

    std::sort(m_files.begin(), m_files.end(), [](const FileEntry& a, const FileEntry& b) {
        return a.modifiedMs > b.modifiedMs;
    });
}

void SpotlightWindow::populateFileResults(const QString& query, int maxResults) {
    using namespace spotlight_detail;

    if (m_ctx.settings && !m_ctx.settings->spotlight().spotlightFiles.get()) return;

    ensureFilesScanned();
    std::vector<ResultItem> matches;
    matches.reserve(static_cast<size_t>(std::min<qsizetype>(m_files.size(), maxResults)));

    for (const FileEntry& f : m_files) {
        const int best = scoreWeightedFields(query, {{f.name, 1, 1}, {f.displayPath, 1, 2}});
        if (best < 0) continue;
        ResultItem item;
        item.kind = ResultKind::File;
        item.title = f.name;
        item.subtitle = f.displayPath;
        item.trailing = f.isDir ? QStringLiteral("Folder") : QStringLiteral("Open ↵");
        item.glyphKind = f.isDir ? QStringLiteral("folder")
                                 : (f.isImage ? QStringLiteral("photo") : QStringLiteral("doc"));
        item.payload = f.fullPath;
        item.score = best;
        matches.push_back(std::move(item));
        if (query.isEmpty() && static_cast<int>(matches.size()) >= maxResults) break;
    }

    appendRankedResults(m_results, matches, !query.isEmpty(), maxResults);
}

void SpotlightWindow::populateActionResults(const QString& query) {
    using namespace spotlight_detail;

    if (m_ctx.settings && !m_ctx.settings->spotlight().spotlightActions.get()) return;

    std::vector<ResultItem> actions;
    auto appendAction = [&](ResultKind kind,
                            const QString& title,
                            const QString& subtitle,
                            const QString& glyph,
                            const QString& payload,
                            const QString& pluginId,
                            const QString& pluginItemId) {
        const int best = scoreWeightedFields(query, {
            {title, 1, 1},
            {subtitle, 1, 2},
            {pluginItemId, 2, 3},
            {pluginId, 1, 2},
        });
        if (best < 0) return;

        ResultItem item;
        item.kind = kind;
        item.title = title;
        item.subtitle = subtitle;
        item.trailing = QStringLiteral("Run ↵");
        item.glyphKind = glyph;
        item.payload = payload;
        item.pluginId = pluginId;
        item.pluginItemId = pluginItemId;
        item.score = best;
        actions.push_back(std::move(item));
    };

    for (const SystemActionSpec& act : kSystemActions) {
        appendAction(ResultKind::Action,
                     QString::fromLatin1(act.title),
                     QString::fromLatin1(act.subtitle),
                     QString::fromLatin1(act.glyph),
                     QString::fromLatin1(act.id),
                     {},
                     {});
    }
    if (m_ctx.plugins) {
        for (const plugin::PluginCommandItem& cmd : m_ctx.plugins->commands()) {
            appendAction(ResultKind::PluginCommand,
                         cmd.title.isEmpty() ? cmd.id : cmd.title,
                         cmd.subtitle,
                         cmd.icon.isEmpty() ? QStringLiteral("bolt") : cmd.icon,
                         {},
                         cmd.pluginId,
                         cmd.id);
        }
    }
    appendRankedResults(m_results, actions, !query.isEmpty());
}

void SpotlightWindow::populatePluginSearchResults(const QString& query) {
    if (!m_ctx.plugins || query.isEmpty()) return;
    const QVector<plugin::PluginSearchResult> hits = m_ctx.plugins->search(query);
    for (const plugin::PluginSearchResult& hit : hits) {
        ResultItem item;
        item.kind = ResultKind::PluginSearch;
        item.title = hit.title.isEmpty() ? hit.id : hit.title;
        item.subtitle = hit.subtitle;
        item.trailing = hit.kind.isEmpty() ? QStringLiteral("Open ↵") : hit.kind;
        item.glyphKind = hit.icon.isEmpty() ? QStringLiteral("search") : hit.icon;
        item.pluginId = hit.pluginId;
        item.pluginItemId = hit.id;
        item.score = static_cast<int>(std::lround(hit.score));
        m_results.push_back(std::move(item));
    }
}

void SpotlightWindow::populateClipboardResults(const QString& query) {
    using namespace spotlight_detail;

    if (m_ctx.settings && !m_ctx.settings->spotlight().clipHistory.get()) return;
    if (!m_ctx.clipboard) return;

    const QVariantList entries = m_ctx.clipboard->entries();
    std::vector<ResultItem> matches;
    matches.reserve(static_cast<size_t>(entries.size()));

    for (const QVariant& v : entries) {
        const QVariantMap map = v.toMap();
        const qint64 id = map.value(QStringLiteral("id")).toLongLong();
        const QString kind = map.value(QStringLiteral("kind")).toString();
        const QString preview = map.value(QStringLiteral("preview")).toString();
        const QString text = map.value(QStringLiteral("text")).toString();
        const QString dims = map.value(QStringLiteral("dims")).toString();
        const QString mime = map.value(QStringLiteral("mime")).toString();
        const QString path = map.value(QStringLiteral("path")).toString();

        QString title = preview;
        if (title.isEmpty() && !text.isEmpty()) title = ClipboardBridge::makeTextPreview(text);
        if (title.isEmpty()) {
            title = (kind == QLatin1String("image") && !dims.isEmpty())
                ? QStringLiteral("Image (%1)").arg(dims)
                : (mime.isEmpty() ? QStringLiteral("Clipboard Item") : mime);
        }

        const int best = scoreWeightedFields(query, {
            {title, 1, 1},
            {QStringView(text).left(512), 3, 4},
        });
        if (best < 0) continue;

        ResultItem item;
        item.kind = ResultKind::Clipboard;
        item.title = title;
        item.subtitle = (kind == QLatin1String("image"))
            ? (dims.isEmpty() ? QStringLiteral("Image") : QStringLiteral("Image · ") + dims)
            : (mime.isEmpty() ? QStringLiteral("Text") : mime);
        item.trailing = QStringLiteral("Copy ↵");
        if (kind == QLatin1String("image")) {
            item.glyphKind = QStringLiteral("photo");
            item.imagePath = path;
        } else if (kind == QLatin1String("url")) {
            item.glyphKind = QStringLiteral("link");
        } else {
            item.glyphKind = QStringLiteral("clipboard");
        }
        item.payload = text;
        item.clipId = id;
        item.score = best;
        matches.push_back(std::move(item));
    }

    appendRankedResults(m_results, matches, !query.isEmpty(), kMaxModeResults);
}

void SpotlightWindow::ensureEmojisLoaded() {
    if (m_emojisLoaded) return;
    m_emojisLoaded = true;
    m_emojiFontFamily = EmojiData::fontInfo().value(QStringLiteral("family")).toString();
    const QVariantList raw = EmojiData::load();
    m_emojis.reserve(raw.size());
    for (const QVariant& item : raw) {
        const QVariantList row = item.toList();
        if (row.size() < 2) continue;
        EmojiEntry e;
        e.glyph = row[0].toString();
        e.name = row[1].toString();
        if (row.size() >= 3) e.keywords = row[2].toString();
        if (!e.glyph.isEmpty()) m_emojis.push_back(std::move(e));
    }
}

void SpotlightWindow::populateEmojiResults(const QString& query) {
    using namespace spotlight_detail;

    ensureEmojisLoaded();
    std::vector<ResultItem> matches;
    matches.reserve(kMaxModeResults);

    for (const EmojiEntry& e : m_emojis) {
        const int best = scoreWeightedFields(query, {{e.name, 1, 1}, {e.keywords, 3, 4}});
        if (best < 0) continue;
        ResultItem item;
        item.kind = ResultKind::Emoji;
        item.title = e.name;
        item.subtitle = e.keywords;
        item.trailing = QStringLiteral("Copy ↵");
        item.payload = e.glyph;
        item.score = best;
        matches.push_back(std::move(item));
        if (query.isEmpty() && static_cast<int>(matches.size()) >= kMaxModeResults) break;
    }

    appendRankedResults(m_results, matches, !query.isEmpty(), kMaxModeResults);
}

SpotlightWindow::ResultRowUi& SpotlightWindow::ensureRowPool(size_t index) {
    using namespace lerp::kit;
    using namespace spotlight_detail;

    while (m_rowPool.size() <= index) {
        const int rowIdx = static_cast<int>(m_rowPool.size());
        ResultRowUi ui;

        auto* emojiGlyph = new EmojiGlyphItem();
        emojiGlyph->setImplicitWidth(kIconBoxSize);
        emojiGlyph->setImplicitHeight(kIconBoxSize);
        emojiGlyph->setSize(QSizeF(kIconBoxSize, kIconBoxSize));
        emojiGlyph->setVisible(false);
        ui.emojiGlyph = emojiGlyph;

        ui::ZStack()
            .ref(ui.root)
            .fixedHeight(kRowHeight)
            .children(
                ui::HStack()
                    .ref(ui.bg)
                    .fixedHeight(kRowHeight)
                    .align(FlexAlign::Center)
                    .spacing(Tokens::Space::Md)
                    .padding(Tokens::Space::None, Tokens::Space::Md)
                    .radius(kRowRadius)
                    .zAlign(ZAlign::Fill)
                    .children(
                        ui::ZStack()
                            .fixedSize(kIconBoxSize, kIconBoxSize)
                            .children(
                                ui::Img()
                                    .ref(ui.appIcon)
                                    .size(kIconBoxSize, kIconBoxSize)
                                    .fillMode(ImageItem::FillMode::PreserveAspectFit)
                                    .radius(Tokens::Radius::Sm)
                                    .zAlign(ZAlign::Fill),
                                ui::HStack()
                                    .ref(ui.badgeBox)
                                    .fixedSize(kIconBoxSize, kIconBoxSize)
                                    .align(FlexAlign::Center)
                                    .justify(FlexJustify::Center)
                                    .radius(Tokens::Radius::Md)
                                    .zAlign(ZAlign::Fill)
                                    .children(
                                        ui::Glyph(QString(), kHeaderGlyphSize)
                                            .ref(ui.glyph),
                                        ui::Text()
                                            .ref(ui.glyphText)
                                            .font(Tokens::Type::TitleLg, QFont::DemiBold)
                                            .align(TextAlign::Center),
                                        ui::Child(emojiGlyph))),
                        ui::VStack()
                            .spacing(Tokens::Space::None)
                            .grow(1.0)
                            .children(
                                ui::Text()
                                    .ref(ui.title)
                                    .font(Tokens::Type::Body, QFont::DemiBold)
                                    .elide(TextElide::Right),
                                ui::Text()
                                    .ref(ui.subtitle)
                                    .font(Tokens::Type::Caption)
                                    .elide(TextElide::Right)),
                        ui::Text()
                            .ref(ui.trailing)
                            .font(Tokens::Type::Caption, QFont::Medium)
                            .align(TextAlign::End)),
                ui::HitArea()
                    .ref(ui.hit)
                    .z(2.0)
                    .zAlign(ZAlign::Fill)
                    .onHover([this, rowIdx](bool hovered) {
                        if (hovered && rowIdx < static_cast<int>(m_results.size()) && m_selectedIndex != rowIdx) {
                            m_selectedIndex = rowIdx;
                            updateSelectionVisuals();
                        }
                    })
                    .onClick([this, rowIdx]() { activateIndex(rowIdx); }));

        m_resultsScroll->content()->addChild(ui.root, 0.0);
        m_rowPool.push_back(ui);
    }
    return m_rowPool[index];
}

void SpotlightWindow::rebuildResultRows() {
    using namespace spotlight_detail;

    ++m_clipThumbGen;
    lerp::kit::ThumbnailPool::instance().cancelFor(this);
    const quint64 thumbGen = m_clipThumbGen;
    const int thumbDim = clipThumbnailDim();

    for (size_t i = 0; i < m_results.size(); ++i) {
        const ResultItem& item = m_results[i];
        ResultRowUi& ui = ensureRowPool(i);
        setVisibleInLayout(ui.root, true);
        ui.title->setText(item.title);
        ui.subtitle->setText(item.subtitle);
        ui.subtitle->setVisibleInLayout(!item.subtitle.isEmpty());
        ui.trailing->setText(item.trailing);
        ui.trailing->setVisibleInLayout(!item.trailing.isEmpty());

        const bool isApp = (item.kind == ResultKind::App && item.appIndex >= 0
                            && item.appIndex < m_apps.size());
        const bool isClipImage = (item.kind == ResultKind::Clipboard && !item.imagePath.isEmpty());

        QImage iconImg;
        bool cropImage = false;
        if (isApp) {
            iconImg = cachedAppIcon(m_apps[item.appIndex], kIconBoxSize);
        } else if (isClipImage) {
            cropImage = true;
            QImage cached;
            if (lerp::kit::ThumbnailPool::instance().tryGet(item.imagePath, thumbDim, cached) && !cached.isNull()) {
                iconImg = cached;
            } else {
                QPointer<SpotlightWindow> self(this);
                const QString path = item.imagePath;
                const bool priority = (static_cast<int>(i) < kMaxVisibleRows);
                lerp::kit::ThumbnailPool::instance().request(
                    this, path, thumbDim, priority,
                    [self, rowIdx = i, path, thumbGen](const QImage& img) {
                        auto* s = self.data();
                        if (!s || !s->m_open || s->m_clipThumbGen != thumbGen) return;
                        if (rowIdx >= s->m_results.size() || rowIdx >= s->m_rowPool.size()) return;
                        if (s->m_results[rowIdx].imagePath != path) return;
                        if (img.isNull()) return;

                        ResultRowUi& rowUi = s->m_rowPool[rowIdx];
                        rowUi.appIcon->setFillMode(lerp::kit::ImageItem::FillMode::PreserveAspectCrop);
                        rowUi.appIcon->setCornerRadius(lerp::kit::Tokens::Radius::Md);
                        rowUi.appIcon->setImage(img, true);
                        setVisibleInLayout(rowUi.appIcon, true);
                        setVisibleInLayout(rowUi.badgeBox, false);
                        rowUi.bg->markLayoutDirty();
                        rowUi.root->markLayoutDirty();
                    });
            }
        }

        if (!iconImg.isNull()) {
            ui.appIcon->setFillMode(cropImage
                ? lerp::kit::ImageItem::FillMode::PreserveAspectCrop
                : lerp::kit::ImageItem::FillMode::PreserveAspectFit);
            ui.appIcon->setCornerRadius(cropImage
                ? lerp::kit::Tokens::Radius::Md
                : lerp::kit::Tokens::Radius::Sm);
            ui.appIcon->setImage(iconImg, cropImage);
            setVisibleInLayout(ui.appIcon, true);
            setVisibleInLayout(ui.badgeBox, false);
        } else {
            ui.appIcon->setImage(QImage());
            setVisibleInLayout(ui.appIcon, false);
            setVisibleInLayout(ui.badgeBox, true);
            if (item.kind == ResultKind::Math) {
                setVisibleInLayout(ui.glyph, false);
                setVisibleInLayout(ui.emojiGlyph, false);
                ui.glyphText->setVisibleInLayout(true);
                ui.glyphText->setText(QStringLiteral("="));
            } else if (item.kind == ResultKind::Emoji) {
                setVisibleInLayout(ui.glyph, false);
                ui.glyphText->setVisibleInLayout(false);
                setVisibleInLayout(ui.emojiGlyph, true);
                ui.emojiGlyph->setGlyph(item.payload, m_emojiFontFamily, lerp::kit::Tokens::Type::TitleLg);
            } else {
                ui.glyphText->setVisibleInLayout(false);
                setVisibleInLayout(ui.emojiGlyph, false);
                setVisibleInLayout(ui.glyph, true);
                ui.glyph->setKind(!item.glyphKind.isEmpty() ? item.glyphKind : QStringLiteral("appstore"));
            }
        }
        ui.badgeBox->markLayoutDirty();
        ui.bg->markLayoutDirty();
        ui.root->markLayoutDirty();
    }

    for (size_t i = m_results.size(); i < m_rowPool.size(); ++i) {
        setVisibleInLayout(m_rowPool[i].root, false);
    }

    const QString rawQuery = m_searchField ? m_searchField->text() : QString();
    const QString query = rawQuery.trimmed();
    const bool showEmpty = m_results.empty() && !isHomeSplitState();
    if (m_resultsEmptyLabel) {
        if (showEmpty) {
            const auto* sp = m_ctx.settings ? &m_ctx.settings->spotlight() : nullptr;
            const bool clipDisabled = sp && !sp->clipHistory.get();
            const bool filesDisabled = sp && !sp->spotlightFiles.get();
            const bool isClipQuery = (m_mode == Mode::Clipboard)
                || (m_mode == Mode::All && rawQuery.startsWith(QLatin1String("cb "), Qt::CaseInsensitive));
            const bool isFileQuery = (m_mode == Mode::Files)
                || (m_mode == Mode::All
                    && (rawQuery.startsWith(QLatin1String("file "), Qt::CaseInsensitive)
                        || rawQuery.startsWith(QLatin1String("find "), Qt::CaseInsensitive)));

            if (isClipQuery && clipDisabled) {
                m_resultsEmptyLabel->setText(QStringLiteral("Clipboard history is disabled in Settings"));
            } else if (isFileQuery && filesDisabled) {
                m_resultsEmptyLabel->setText(QStringLiteral("File search is disabled in Settings"));
            } else if (m_mode == Mode::Clipboard && query.isEmpty()) {
                m_resultsEmptyLabel->setText(QStringLiteral("No clipboard history yet"));
            } else if (m_mode == Mode::Emoji && m_emojis.isEmpty()) {
                m_resultsEmptyLabel->setText(QStringLiteral("No emoji dataset found"));
            } else if (m_mode == Mode::Files && query.isEmpty()) {
                m_resultsEmptyLabel->setText(QStringLiteral("No files found"));
            } else {
                m_resultsEmptyLabel->setText(QStringLiteral("No results"));
            }
        }
        m_resultsEmptyLabel->setVisibleInLayout(showEmpty);
    }
    if (m_resultsScroll) {
        m_resultsScroll->content()->relayout(true);
        m_resultsScroll->syncContentGeometry();
    }
}

void SpotlightWindow::updateSelectionVisuals() {
    using namespace spotlight_detail;

    const QColor selFg = lerp::kit::Theme::readableOn(m_pal.accent);
    QColor selSub = selFg;
    selSub.setAlpha(200);
    const QColor selBadge(255, 255, 255, 42);

    for (size_t i = 0; i < m_results.size() && i < m_rowPool.size(); ++i) {
        const bool sel = (static_cast<int>(i) == m_selectedIndex);
        ResultRowUi& ui = m_rowPool[i];
        ui.bg->setCustomBackground(sel ? m_pal.accent : Qt::transparent, kRowRadius);
        ui.title->setCustomColor(sel ? selFg : m_pal.fg);
        ui.subtitle->setCustomColor(sel ? selSub : m_pal.fg2);
        ui.trailing->setCustomColor(sel ? selSub : m_pal.fg3);
        ui.badgeBox->setCustomBackground(sel ? selBadge : m_pal.tile, lerp::kit::Tokens::Radius::Md);
        ui.glyph->setColor(sel ? selFg : m_pal.fg);
        ui.glyphText->setCustomColor(sel ? selFg : m_pal.fg);
        if (ui.emojiGlyph) ui.emojiGlyph->setColor(sel ? selFg : m_pal.fg);
    }
}

int SpotlightWindow::clipThumbnailDim() const noexcept {
    const qreal dpr = std::max<qreal>(1.0, displayDpr());
    return std::clamp(static_cast<int>(std::lround(spotlight_detail::kIconBoxSize * 2.0 * dpr)), 64, 160);
}

void SpotlightWindow::ensureSelectedVisible() {
    using namespace spotlight_detail;

    if (!m_resultsScroll || m_selectedIndex < 0) return;
    const qreal pitch = kRowHeight + kRowGap;
    const qreal itemTop = lerp::kit::Tokens::Space::Xs + static_cast<qreal>(m_selectedIndex) * pitch;
    const qreal itemBot = itemTop + kRowHeight;
    m_resultsScroll->ensureRangeVisible(itemTop, itemBot, lerp::kit::Tokens::Space::Xs);
}

void SpotlightWindow::moveSelection(int delta) {
    if (m_results.empty()) return;
    const int n = static_cast<int>(m_results.size());
    m_selectedIndex = (m_selectedIndex < 0) ? 0 : ((m_selectedIndex + delta + n) % n);
    updateSelectionVisuals();
    ensureSelectedVisible();
}

void SpotlightWindow::activateIndex(int index) {
    if (!m_open || index < 0 || index >= static_cast<int>(m_results.size())) return;
    const ResultItem item = m_results[static_cast<size_t>(index)];

    switch (item.kind) {
    case ResultKind::Math:
    case ResultKind::Emoji:
        copyTextToClipboard(item.payload);
        closeOverlay();
        break;
    case ResultKind::App:
        if (item.appIndex >= 0 && item.appIndex < m_apps.size()) {
            launchAppIndex(item.appIndex);
        } else {
            closeOverlay();
        }
        break;
    case ResultKind::File:
        closeOverlay();
        if (m_ctx.actions) m_ctx.actions->openFileInEditorOrDefault(item.payload);
        break;
    case ResultKind::Clipboard:
        if (m_ctx.clipboard) {
            if (!m_ctx.clipboard->copyEntry(item.clipId) && !item.payload.isEmpty()) {
                copyTextToClipboard(item.payload);
            }
        } else if (!item.payload.isEmpty()) {
            copyTextToClipboard(item.payload);
        }
        closeOverlay();
        break;
    case ResultKind::Action:
        closeOverlay();
        executeSystemAction(item.payload);
        break;
    case ResultKind::PluginCommand:
        closeOverlay();
        if (m_ctx.plugins) {
            (void)m_ctx.plugins->runCommand(item.pluginId, item.pluginItemId);
        }
        break;
    case ResultKind::PluginSearch:
        closeOverlay();
        if (m_ctx.plugins) {
            (void)m_ctx.plugins->activateSearchResult(item.pluginId, item.pluginItemId);
        }
        break;
    }
}

void SpotlightWindow::executeSystemAction(const QString& actionId) {
    if (actionId == QLatin1String("darkmode")) {
        const bool cur = isDark();
        if (m_ctx.settings) {
            m_ctx.settings->set(QStringLiteral("bar.darkMode"), !cur);
        } else {
            lerp::kit::Theme::instance().setDark(!cur);
        }
        return;
    }
    if (actionId == QLatin1String("gaming")) {
        const bool cur = m_ctx.gamingActive ? m_ctx.gamingActive()
            : (m_ctx.settings ? m_ctx.settings->system().gamingMode.get() : false);
        if (m_ctx.setGaming) {
            m_ctx.setGaming(!cur);
        } else if (m_ctx.settings) {
            m_ctx.settings->set(QStringLiteral("system.gamingMode"), !cur);
        }
        return;
    }
    if (actionId == QLatin1String("restart") || actionId == QLatin1String("shutdown")
        || actionId == QLatin1String("logout")) {
        emit actionTriggered(QStringLiteral("confirm:") + actionId);
        return;
    }
    if (actionId == QLatin1String("wallpaper") || actionId == QLatin1String("forcequit")
        || actionId == QLatin1String("overview") || actionId == QLatin1String("controlcenter")
        || actionId == QLatin1String("notifications")) {
        emit actionTriggered(actionId);
        return;
    }
    if (m_ctx.actions) m_ctx.actions->runSessionAction(actionId);
}

void SpotlightWindow::copyTextToClipboard(const QString& text) {
    if (m_ctx.clipboard && m_ctx.clipboard->active()) {
        if (m_ctx.clipboard->copyText(text)) return;
    }
    if (QClipboard* cb = QGuiApplication::clipboard()) {
        cb->setText(text);
    }
}

} // namespace lerp::shell

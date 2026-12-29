#include "overlays/WallpaperWindow.hpp"

#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"
#include "ui/ShellMotion.hpp"
#include "ui/ShellWidgets.hpp"

#include <lerp/core/TypedSettings.h>
#include <lerp/kit/LerpKit.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QCollator>
#include <QColor>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEasingCurve>
#include <QFileInfo>
#include <QImageReader>
#include <QKeyEvent>
#include <QMetaObject>
#include <QPointer>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScreen>
#include <QUrl>
#include <QVariantList>

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

namespace lerp::shell {

namespace {

constexpr int kMaxPanelWidth = 1060;
constexpr int kMinPanelWidth = 480;
constexpr int kMaxPanelHeight = 680;
constexpr int kMinPanelHeight = 320;
constexpr int kScreenMarginX = 80;
constexpr int kScreenMarginY = 120;

constexpr int kOpenAnimMs = 220;
constexpr int kCloseAnimMs = 130;
constexpr qreal kStageMinScale = 0.96;

constexpr qreal kCornerRadius = lerp::kit::Tokens::Radius::Window;
constexpr qreal kPadTop = lerp::kit::Tokens::Space::Lg;
constexpr qreal kPadH = lerp::kit::Tokens::Space::Xl;
constexpr qreal kRow1BottomGap = lerp::kit::Tokens::Space::Sm;
constexpr qreal kRow2BottomGap = lerp::kit::Tokens::Space::Md;
constexpr qreal kControlHeight = 30.0;
constexpr qreal kControlRadius = lerp::kit::Tokens::Radius::Md;
constexpr qreal kSearchWidth = 240.0;
constexpr qreal kCardRadius = lerp::kit::Tokens::Radius::Xl;
constexpr qreal kCardGap = lerp::kit::Tokens::Space::Md;
constexpr qreal kCardAspect = 0.61;
constexpr qreal kCaptionHeight = 28.0;
constexpr qreal kFavBadgeSize = 26.0;
constexpr qreal kFavBadgeInset = lerp::kit::Tokens::Space::Sm;
constexpr qreal kBottomBreath = lerp::kit::Tokens::Space::Lg;
constexpr int kTitleFontPx = 17;
constexpr int kThumbMaxDim = 480;
constexpr int kThumbMinCachedDim = 320;
constexpr int kPriorityCards = 12;
constexpr int kMaxScanDepth = 3;

[[nodiscard]] QString cleanExpandedPath(const QString& raw) {
    QString t = sys::expandHomePath(raw);
    while (t.size() > 1 && t.endsWith(u'/')) t.chop(1);
    return t;
}

[[nodiscard]] QString canonicalOrAbs(const QString& path) {
    if (path.isEmpty()) return {};
    const QFileInfo fi(path);
    const QString canon = fi.canonicalFilePath();
    return canon.isEmpty() ? fi.absoluteFilePath() : canon;
}

[[nodiscard]] QString stripExtension(const QString& fileName) {
    const qsizetype dot = fileName.lastIndexOf(u'.');
    return dot > 0 ? fileName.left(dot) : fileName;
}

[[nodiscard]] bool isSupportedImage(const QFileInfo& fi) {
    const QString ext = fi.suffix().toLower();
    return ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
           ext == QLatin1String("jpeg") || ext == QLatin1String("webp") ||
           ext == QLatin1String("avif") || ext == QLatin1String("bmp") ||
           ext == QLatin1String("gif");
}

[[nodiscard]] QString xdgThumbCachePath(const QString& canonicalPath) {
    if (canonicalPath.isEmpty()) return {};
    const QByteArray uri = QUrl::fromLocalFile(canonicalPath).toEncoded();
    const QString md5 = QString::fromLatin1(
        QCryptographicHash::hash(uri, QCryptographicHash::Md5).toHex());
    return QDir::homePath() + QStringLiteral("/.cache/thumbnails/normal/") +
           md5 + QStringLiteral(".png");
}

[[nodiscard]] QImage tryLoadFreshDiskThumb(const QString& srcPath, const QString& canonicalPath) {
    const QString cachePath = xdgThumbCachePath(canonicalPath);
    if (cachePath.isEmpty()) return {};
    const QFileInfo cfi(cachePath);
    if (!cfi.exists() || !cfi.isFile()) return {};
    const QFileInfo sfi(srcPath);
    if (!sfi.exists() || cfi.lastModified().toSecsSinceEpoch() < sfi.lastModified().toSecsSinceEpoch()) {
        return {};
    }
    QImageReader reader(cachePath);
    const QSize sz = reader.size();
    if (!sz.isValid() || std::max(sz.width(), sz.height()) < kThumbMinCachedDim) return {};
    return reader.read();
}

void collectImagesRecursive(const QString& dirPath,
                            int depth,
                            std::unordered_set<QString>& visitedDirs,
                            std::unordered_set<QString>& seenFiles,
                            QVector<QFileInfo>& out) {
    if (depth > kMaxScanDepth) return;
    const QDir dir(dirPath);
    if (!dir.exists()) return;
    const QString canonDir = canonicalOrAbs(dirPath);
    if (!visitedDirs.insert(canonDir).second) return;

    const QFileInfoList items = dir.entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable, QDir::NoSort);
    for (const QFileInfo& fi : items) {
        if (fi.isDir()) {
            if (depth < kMaxScanDepth) {
                collectImagesRecursive(fi.absoluteFilePath(), depth + 1, visitedDirs, seenFiles, out);
            }
            continue;
        }
        if (!fi.isFile() || !isSupportedImage(fi)) continue;
        const QString absPath = fi.absoluteFilePath();
        const QString canon = canonicalOrAbs(absPath);
        if (seenFiles.insert(canon).second) {
            out.push_back(fi);
        }
    }
}

struct WallpaperPair {
    QString light;
    QString dark;
    [[nodiscard]] bool valid() const noexcept { return !light.isEmpty() && !dark.isEmpty(); }
};

[[nodiscard]] WallpaperPair detectWallpaperPair(const QString& path, const QVector<QString>& candidates) {
    static const QRegularExpression kPairRe(
        QStringLiteral(R"(^(.*[-_ ])(light|dark|day|night)(\.[^./]+)$)"),
        QRegularExpression::CaseInsensitiveOption);

    const QFileInfo fi(path);
    const QString dirPart = fi.absolutePath();
    const QString base = fi.fileName();
    const QRegularExpressionMatch m = kPairRe.match(base);
    if (!m.hasMatch()) return {};

    const QString stem = m.captured(1);
    const QString token = m.captured(2).toLower();
    const bool isLight = (token == QLatin1String("light") || token == QLatin1String("day"));
    QString swapped;
    if (token == QLatin1String("light")) swapped = QStringLiteral("dark");
    else if (token == QLatin1String("dark")) swapped = QStringLiteral("light");
    else if (token == QLatin1String("day")) swapped = QStringLiteral("night");
    else swapped = QStringLiteral("day");

    const QString targetPrefix = (stem + swapped + QLatin1Char('.')).toLower();
    for (const QString& cand : candidates) {
        const QFileInfo cfi(cand);
        if (cfi.absolutePath() != dirPart) continue;
        const QString lowerName = cfi.fileName().toLower();
        if (lowerName.size() > targetPrefix.size() && lowerName.startsWith(targetPrefix)) {
            return isLight ? WallpaperPair{path, cand} : WallpaperPair{cand, path};
        }
    }
    return {};
}

[[nodiscard]] QColor fieldBgColor(bool dark) {
    return withAlpha(overlayPalette(dark).fg, dark ? 20 : 15);
}

[[nodiscard]] QColor fieldBorderColor(bool dark) {
    return withAlpha(overlayPalette(dark).fg, dark ? 36 : 31);
}

[[nodiscard]] QColor chooseBgColor(bool dark, bool hovered) {
    const QColor fg = overlayPalette(dark).fg;
    if (dark) return withAlpha(fg, hovered ? 46 : 31);
    return withAlpha(fg, hovered ? 34 : 20);
}

[[nodiscard]] QColor hintTextColor(bool dark) {
    return withAlpha(overlayPalette(dark).fg, dark ? 148 : 140);
}

[[nodiscard]] QColor pathTextColor(bool dark) {
    return withAlpha(overlayPalette(dark).fg, 217);
}

[[nodiscard]] QColor cardPlaceholderColor(bool dark) {
    const lerp::kit::Palette base = policy::themePalette(dark);
    return dark ? base.surface : base.surfaceActive;
}

lerp::kit::FlexItem* makeVSpacer(qreal heightPx) {
    auto* spacer = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row);
    spacer->setFixedHeight(heightPx);
    return spacer;
}

InteractiveItem* attachFillHit(lerp::kit::FlexItem* host,
                               std::function<void(bool)> onHover,
                               std::function<void()> onClick) {
    auto* hit = ui::makeHit(host, 0.0, 0.0, 0.0, 0.0, 2.0);
    hit->onHoverChanged = std::move(onHover);
    hit->onClick = std::move(onClick);
    auto syncSize = [host, hit]() {
        hit->setSize(QSizeF(host->width(), host->height()));
    };
    QObject::connect(host, &QQuickItem::widthChanged, hit, syncSize);
    QObject::connect(host, &QQuickItem::heightChanged, hit, syncSize);
    return hit;
}

} // namespace

WallpaperWindow::WallpaperWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, true, parent)
    , m_folderProc(new CoalescedProcess(this)) {
    resize(kMaxPanelWidth, kMaxPanelHeight);

    buildUi();

    m_transition->setOpenTiming(kOpenAnimMs, QEasingCurve::OutExpo);
    m_transition->setCloseTiming(kCloseAnimMs, QEasingCurve::OutCubic);
    m_transition->onStep = [this](qreal t, bool /*closing*/) {
        applyStageProgress(t);
    };

    bindAppearanceSignals();

    if (m_ctx.settings) {
        auto& bar = m_ctx.settings->bar();
        bar.wallpaperPath.observe(this, [this]() {
            m_activePath = currentWallpaperPath();
            m_activeCanonical = canonicalOrAbs(m_activePath);
            if (isOpen()) {
                const OverlayPalette pal = currentPalette();
                for (int i = 0; i < static_cast<int>(m_cards.size()); ++i) {
                    updateCardVisual(i, pal);
                }
            }
        });
        bar.wallpaperDir.observe(this, [this]() {
            m_overrideDir.clear();
            if (isOpen()) {
                scanWallpapers();
                rebuildGallery();
            }
        });
        bar.wallpaperFavs.observe(this, [this]() {
            loadFavoritesFromSettings();
            if (isOpen()) {
                scanWallpapers();
                rebuildGallery();
            }
        });
    }

    syncTheme();
}

WallpaperWindow::~WallpaperWindow() {
    m_transition->stop();
    ++m_galleryGen;
    m_pickingFolder = false;
    if (m_folderProc) m_folderProc->cancel();
    lerp::kit::ThumbnailPool::instance().cancelFor(this);
    m_glass.deactivate();
    closeDismissLayer();
}

void WallpaperWindow::onAppearanceChanged() {
    if (m_open) syncTheme();
}

void WallpaperWindow::onBeforeClose() {
    closeOverlay();
}

void WallpaperWindow::onFinishClose() {
    finishClose();
}

bool WallpaperWindow::handleEscape() {
    if (!m_open) return false;
    if (!m_filterQuery.isEmpty() && m_searchField) {
        m_searchField->clear();
    } else {
        closeOverlay();
    }
    return true;
}

void WallpaperWindow::applyStageProgress(qreal t) {
    if (!m_stage) return;
    const qreal c = motion::clamp01(t);
    m_stage->setOpacity(c);
    m_stage->setScale(motion::lerpVal(kStageMinScale, 1.0, c));
    update();
}

void WallpaperWindow::buildUi() {
    using namespace lerp::kit;

    m_stage = new QQuickItem(contentItem());
    m_stage->setTransformOrigin(QQuickItem::Center);
    ui::place(m_stage, 0.0, 0.0, static_cast<qreal>(width()), static_cast<qreal>(height()));

    m_glass.attach(m_stage,
                   QRectF(0.0, 0.0, static_cast<qreal>(width()), static_cast<qreal>(height())),
                   kCornerRadius, QStringLiteral("liquid"));
    m_glass.deactivate();

    m_root = new FlexItem(FlexDirection::Column, m_stage);
    m_root->setSize(QSizeF(static_cast<qreal>(width()), static_cast<qreal>(height())));
    m_root->setSpacing(Tokens::Space::None);
    m_root->setPadding(Tokens::Space::None);
    m_root->setClip(true);
    m_root->setZ(1.0);

    m_root->addChild(makeVSpacer(kPadTop), 0.0);

    auto* row1 = new FlexItem(FlexDirection::Row);
    row1->setFixedHeight(kControlHeight);
    row1->setAlign(FlexAlign::Center);
    row1->setSpacing(Tokens::Space::Md);
    row1->setPadding(Tokens::Space::None, kPadH);

    m_titleLabel = new Label();
    m_titleLabel->setText(QStringLiteral("Wallpapers"));
    m_titleLabel->setFontSize(kTitleFontPx);
    m_titleLabel->setFontWeight(QFont::DemiBold);
    row1->addChild(m_titleLabel, 0.0);

    m_pathBox = new FlexItem(FlexDirection::Row);
    m_pathBox->setFixedHeight(kControlHeight);
    m_pathBox->setAlign(FlexAlign::Center);
    m_pathBox->setPadding(Tokens::Space::None, Tokens::Space::Md);
    m_pathBox->setClip(true);

    m_pathLabel = new Label();
    m_pathLabel->setFontSize(Tokens::Type::BodySm);
    m_pathLabel->setElide(TextElide::Middle);
    m_pathBox->addChild(m_pathLabel, 1.0);

    m_pathHit = attachFillHit(
        m_pathBox,
        [this](bool hovered) {
            m_pathHovered = hovered;
            syncHeaderVisuals(currentPalette());
        },
        [this]() { pickFolder(); });
    row1->addChild(m_pathBox, 1.0);

    m_chooseBtn = new FlexItem(FlexDirection::Row);
    m_chooseBtn->setFixedHeight(kControlHeight);
    m_chooseBtn->setAlign(FlexAlign::Center);
    m_chooseBtn->setJustify(FlexJustify::Center);
    m_chooseBtn->setPadding(Tokens::Space::None, Tokens::Space::Md);

    m_chooseLabel = new Label();
    m_chooseLabel->setText(QStringLiteral("Choose..."));
    m_chooseLabel->setFontSize(Tokens::Type::BodySm);
    m_chooseLabel->setFontWeight(QFont::Medium);
    m_chooseBtn->addChild(m_chooseLabel, 0.0);

    m_chooseHit = attachFillHit(
        m_chooseBtn,
        [this](bool hovered) {
            m_chooseHovered = hovered;
            syncHeaderVisuals(currentPalette());
        },
        [this]() { pickFolder(); });
    row1->addChild(m_chooseBtn, 0.0);

    m_root->addChild(row1, 0.0);
    m_root->addChild(makeVSpacer(kRow1BottomGap), 0.0);

    auto* row2 = new FlexItem(FlexDirection::Row);
    row2->setFixedHeight(kControlHeight);
    row2->setAlign(FlexAlign::Center);
    row2->setSpacing(Tokens::Space::Md);
    row2->setPadding(Tokens::Space::None, kPadH);

    m_searchField = new TextField();
    m_searchField->setFixedWidth(kSearchWidth);
    m_searchField->setControlHeight(kControlHeight);
    m_searchField->setRadius(kControlRadius);
    m_searchField->setLeadingIcon(IconId::Search);
    m_searchField->setPlaceholder(QStringLiteral("Search"));
    m_searchField->setOnTextChanged([this](const QString& text) {
        if (m_suppressFilter) return;
        const QString next = text.trimmed();
        if (next == m_filterQuery) return;
        m_filterQuery = next;
        m_selectedIdx = 0;
        rebuildGallery();
        if (m_scroll) m_scroll->scrollToTop();
    });
    m_searchField->setOnAccepted([this]() { applySelected(); });
    row2->addChild(m_searchField, 0.0);

    m_hintLabel = new Label();
    m_hintLabel->setFontSize(Tokens::Type::Label);
    m_hintLabel->setTextAlign(TextAlign::End);
    m_hintLabel->setElide(TextElide::Left);
    row2->addChild(m_hintLabel, 1.0);

    m_root->addChild(row2, 0.0);
    m_root->addChild(makeVSpacer(kRow2BottomGap), 0.0);

    m_scroll = new ScrollView();
    m_scroll->setContentPadding(Tokens::Space::None, kPadH);
    m_scroll->setContentSpacing(kCardGap);
    m_root->addChild(m_scroll, 1.0);
}

void WallpaperWindow::applySurfaceConfig(QScreen* screen, const QSize& sz) {
    lerp::kit::LayerSurfaceConfig cfg;
    cfg.layer = lerp::kit::LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = QStringLiteral("lerp-wallpaper");
    cfg.screenName = screen ? screen->name() : QString();
    cfg.anchorTop = false;
    cfg.anchorBottom = false;
    cfg.anchorLeft = false;
    cfg.anchorRight = false;
    cfg.exclusiveZone = 0;
    cfg.keyboard = lerp::kit::LayerSurfaceConfig::KeyboardMode::Exclusive;
    cfg.explicitSize = sz;
    setLayerConfig(cfg);
}

QString WallpaperWindow::primaryWallpaperDir() const {
    if (!m_overrideDir.isEmpty()) return cleanExpandedPath(m_overrideDir);
    if (m_ctx.settings) {
        const QString configured = cleanExpandedPath(m_ctx.settings->bar().wallpaperDir.get());
        if (!configured.isEmpty()) return configured;
    }
    return QDir::homePath() + QStringLiteral("/Pictures/Wallpapers");
}

QString WallpaperWindow::currentWallpaperPath() const {
    return policy::resolveCurrentWallpaperPath(m_ctx);
}

void WallpaperWindow::syncGlass() {
    const QRectF bounds(0.0, 0.0, static_cast<qreal>(width()), static_cast<qreal>(height()));
    ui::place(m_stage, 0.0, 0.0, bounds.width(), bounds.height());
    m_glass.setGeometry(bounds, kCornerRadius);
    if (!m_open) {
        m_glass.deactivate();
        return;
    }
    m_glass.sync(isGlassEnabled(), isReduceTransparency(), currentPalette());
}

void WallpaperWindow::syncHeaderVisuals(const OverlayPalette& pal) {
    if (m_titleLabel) m_titleLabel->setCustomColor(pal.fg);
    if (m_pathBox) {
        const QColor bg = m_pathHovered
            ? withAlpha(pal.fg, pal.dark ? 30 : 24)
            : fieldBgColor(pal.dark);
        m_pathBox->setCustomBackground(bg, kControlRadius);
        m_pathBox->setCustomBorder(fieldBorderColor(pal.dark), 0.5);
    }
    if (m_pathLabel) {
        m_pathLabel->setCustomColor(pathTextColor(pal.dark));
        if (!m_primaryDir.isEmpty()) m_pathLabel->setText(sys::compactHomePath(m_primaryDir));
    }
    if (m_chooseBtn) {
        m_chooseBtn->setCustomBackground(chooseBgColor(pal.dark, m_chooseHovered), kControlRadius);
        m_chooseBtn->setCustomBorder(fieldBorderColor(pal.dark), 0.5);
    }
    if (m_chooseLabel) m_chooseLabel->setCustomColor(pal.fg);
}

void WallpaperWindow::updateHintLabel(int shownCount, const OverlayPalette& pal) {
    if (!m_hintLabel) return;
    if (!m_statusError.isEmpty()) {
        m_hintLabel->setText(m_statusError);
        m_hintLabel->setCustomColor(pal.danger);
        return;
    }

    QStringList parts;
    parts.push_back(shownCount == 1 ? QStringLiteral("1 image")
                                    : QStringLiteral("%1 images").arg(shownCount));
    if (!m_favorites.isEmpty()) {
        parts.push_back(QStringLiteral("★ first"));
    }
    parts.push_back(QStringLiteral("Enter apply · Space ★ · / search"));
    m_hintLabel->setText(parts.join(QStringLiteral(" · ")));
    m_hintLabel->setCustomColor(hintTextColor(pal.dark));
}

void WallpaperWindow::syncTheme() {
    const OverlayPalette pal = currentPalette();
    syncGlass();
    syncHeaderVisuals(pal);
    updateHintLabel(static_cast<int>(m_cards.size()), pal);

    for (int i = 0; i < static_cast<int>(m_cards.size()); ++i) {
        updateCardVisual(i, pal);
    }
}

void WallpaperWindow::loadFavoritesFromSettings() {
    m_favorites.clear();
    m_favCanonicalSet.clear();
    if (!m_ctx.settings) return;
    const QStringList raw = m_ctx.settings->bar().wallpaperFavs.get();
    for (const QString& entry : raw) {
        const QString p = cleanExpandedPath(entry);
        if (p.isEmpty()) continue;
        const QString canon = canonicalOrAbs(p);
        if (m_favCanonicalSet.insert(canon).second) {
            m_favorites.push_back(p);
        }
    }
}

void WallpaperWindow::scanWallpapers() {
    m_entries.clear();
    m_primaryDir = primaryWallpaperDir();
    if (m_pathLabel) m_pathLabel->setText(sys::compactHomePath(m_primaryDir));

    std::unordered_set<QString> visitedDirs;
    std::unordered_set<QString> seenFiles;
    QVector<QFileInfo> scanned;
    collectImagesRecursive(m_primaryDir, 0, visitedDirs, seenFiles, scanned);

    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseSensitive);
    std::sort(scanned.begin(), scanned.end(), [&collator](const QFileInfo& a, const QFileInfo& b) {
        const int cmp = collator.compare(a.fileName(), b.fileName());
        return cmp != 0 ? (cmp < 0) : (a.absoluteFilePath() < b.absoluteFilePath());
    });

    // Favorites first (in saved order) if present on disk, followed by remaining scanned files.
    std::unordered_set<QString> emitted;
    for (const QString& favPath : m_favorites) {
        const QFileInfo fi(favPath);
        if (!fi.exists() || !fi.isFile() || !isSupportedImage(fi)) continue;
        const QString absPath = fi.absoluteFilePath();
        const QString canon = canonicalOrAbs(absPath);
        if (!emitted.insert(canon).second) continue;
        m_entries.push_back({absPath, canon, fi.fileName(), stripExtension(fi.fileName()), true});
    }

    for (const QFileInfo& fi : scanned) {
        const QString absPath = fi.absoluteFilePath();
        const QString canon = canonicalOrAbs(absPath);
        if (!emitted.insert(canon).second) continue;
        const bool isFav = m_favCanonicalSet.contains(canon);
        m_entries.push_back({absPath, canon, fi.fileName(), stripExtension(fi.fileName()), isFav});
    }
}

int WallpaperWindow::computeColumns() const noexcept {
    const qreal availW = static_cast<qreal>(width()) - 2.0 * kPadH;
    if (availW >= 720.0) return 4;
    if (availW >= 500.0) return 3;
    return 2;
}

void WallpaperWindow::requestCardThumbnail(lerp::kit::ImageView* imgView,
                                           const QString& path,
                                           const QString& canonicalPath,
                                           bool priority,
                                           std::uint64_t gen) {
    using namespace lerp::kit;
    if (!imgView || path.isEmpty()) return;

    auto& pool = ThumbnailPool::instance();
    QImage cached;
    if (pool.tryGet(path, kThumbMinCachedDim, cached)) {
        imgView->setImage(cached);
        return;
    }

    if (QImage diskImg = tryLoadFreshDiskThumb(path, canonicalPath); !diskImg.isNull()) {
        imgView->setImage(diskImg);
        return;
    }

    QPointer<WallpaperWindow> selfGuard(this);
    QPointer<ImageView> imgGuard(imgView);
    pool.request(this, path, kThumbMaxDim, priority,
                 [selfGuard, imgGuard, gen](const QImage& thumb) {
                     auto* s = selfGuard.data();
                     auto* iv = imgGuard.data();
                     if (!s || !iv || s->m_galleryGen != gen || thumb.isNull()) return;
                     iv->setImage(thumb);
                 });
}

void WallpaperWindow::rebuildGallery() {
    using namespace lerp::kit;

    ++m_galleryGen;
    const std::uint64_t gen = m_galleryGen;
    ThumbnailPool::instance().cancelFor(this);
    m_cards.clear();
    if (!m_scroll || !m_scroll->content()) return;

    FlexItem* content = m_scroll->content();
    content->clearChildren();

    QVector<const WallpaperEntry*> filtered;
    filtered.reserve(m_entries.size());
    for (const WallpaperEntry& e : m_entries) {
        if (m_filterQuery.isEmpty() ||
            e.displayName.contains(m_filterQuery, Qt::CaseInsensitive) ||
            e.fileName.contains(m_filterQuery, Qt::CaseInsensitive)) {
            filtered.push_back(&e);
        }
    }

    const int total = static_cast<int>(filtered.size());
    const OverlayPalette pal = currentPalette();
    updateHintLabel(total, pal);

    const int cols = computeColumns();
    m_lastColumns = cols;
    m_lastGalleryWidth = width();

    if (total == 0) {
        m_selectedIdx = -1;
        auto* emptyCol = new FlexItem(FlexDirection::Column);
        emptyCol->setAlign(FlexAlign::Center);
        emptyCol->setJustify(FlexJustify::Center);
        emptyCol->setSpacing(Tokens::Space::Sm);
        emptyCol->setMinHeight(std::max<qreal>(260.0, static_cast<qreal>(height()) - 140.0));

        auto* heading = new Label();
        heading->setText(m_filterQuery.isEmpty()
                             ? QStringLiteral("No wallpapers found in this folder")
                             : QStringLiteral("No wallpapers match your search"));
        heading->setFontSize(Tokens::Type::TitleSm);
        heading->setFontWeight(QFont::DemiBold);
        heading->setCustomColor(pal.fg);
        emptyCol->addChild(heading, 0.0);

        auto* detail = new Label();
        detail->setText(m_filterQuery.isEmpty()
                            ? QStringLiteral("Choose a folder with images, or add files to %1")
                                  .arg(sys::compactHomePath(m_primaryDir))
                            : QStringLiteral("Try a different search term or press Esc to clear."));
        detail->setFontSize(Tokens::Type::Label);
        detail->setCustomColor(hintTextColor(pal.dark));
        emptyCol->addChild(detail, 0.0);

        content->addChild(emptyCol, 0.0);
        content->relayout(true);
        m_scroll->syncContentGeometry();
        return;
    }

    if (m_selectedIdx < 0 || m_selectedIdx >= total) {
        m_selectedIdx = 0;
    }

    const qreal availW = std::max<qreal>(240.0, static_cast<qreal>(width()) - 2.0 * kPadH);
    const qreal cardW = std::floor((availW - static_cast<qreal>(cols - 1) * kCardGap) / static_cast<qreal>(cols));
    const qreal cardH = std::round(cardW * kCardAspect);
    m_cardHeight = cardH;

    m_cards.reserve(total);

    for (int rowStart = 0; rowStart < total; rowStart += cols) {
        auto* row = new FlexItem(FlexDirection::Row);
        row->setSpacing(kCardGap);
        row->setAlign(FlexAlign::Center);
        row->setFixedHeight(cardH);

        const int rowEnd = std::min(total, rowStart + cols);
        for (int i = rowStart; i < rowEnd; ++i) {
            const WallpaperEntry& entry = *filtered[i];
            const int cardIdx = static_cast<int>(m_cards.size());

            auto* cardRoot = new QQuickItem();
            cardRoot->setImplicitWidth(cardW);
            cardRoot->setImplicitHeight(cardH);
            cardRoot->setSize(QSizeF(cardW, cardH));
            cardRoot->setClip(true);

            auto* bg = new FlexItem(FlexDirection::Row, cardRoot);
            bg->setSize(QSizeF(cardW, cardH));
            bg->setCustomBackground(cardPlaceholderColor(pal.dark), kCardRadius);
            bg->setZ(0.0);

            auto* imgView = new ImageView(cardRoot);
            imgView->setSize(QSizeF(cardW, cardH));
            imgView->setFit(ImageFit::Cover);
            imgView->setRadius(kCardRadius);
            imgView->setZ(1.0);

            auto* captionBar = new FlexItem(FlexDirection::Row, cardRoot);
            ui::place(captionBar, 0.0, cardH - kCaptionHeight, cardW, kCaptionHeight);
            captionBar->setAlign(FlexAlign::Center);
            captionBar->setPadding(Tokens::Space::None, Tokens::Space::Md);
            captionBar->setCustomBackground(withAlpha(QColor(Qt::black), 174));
            captionBar->setCornerRadii(0.0, 0.0, kCardRadius, kCardRadius);
            captionBar->setZ(2.0);

            auto* captionLabel = new Label();
            captionLabel->setText(entry.displayName);
            captionLabel->setFontSize(Tokens::Type::Caption);
            captionLabel->setFontWeight(QFont::Normal);
            captionLabel->setCustomColor(QColor(Qt::white));
            captionLabel->setElide(TextElide::Middle);
            captionBar->addChild(captionLabel, 1.0);
            captionBar->relayout(true);

            auto* ring = new FlexItem(FlexDirection::Row, cardRoot);
            ring->setSize(QSizeF(cardW, cardH));
            ring->setBackground(ColorRole::Transparent, kCardRadius);
            ring->setZ(3.0);

            auto* cardHit = ui::makeHit(cardRoot, 0.0, 0.0, cardW, cardH, 4.0);

            auto* favBtn = new FlexItem(FlexDirection::Row, cardRoot);
            ui::place(favBtn, cardW - kFavBadgeSize - kFavBadgeInset, kFavBadgeInset,
                      kFavBadgeSize, kFavBadgeSize);
            favBtn->setAlign(FlexAlign::Center);
            favBtn->setJustify(FlexJustify::Center);
            favBtn->setCornerCurve(CornerCurve::Circular);
            favBtn->setZ(5.0);

            auto* favLabel = new Label();
            favLabel->setFontSize(Tokens::Type::Body);
            favBtn->addChild(favLabel, 0.0);
            favBtn->relayout(true);

            auto* favHit = ui::makeHit(favBtn, 0.0, 0.0, kFavBadgeSize, kFavBadgeSize, 6.0);

            CardRefs refs{
                entry.path,
                entry.canonicalPath,
                entry.displayName,
                entry.favorite,
                bg,
                imgView,
                captionBar,
                captionLabel,
                ring,
                favBtn,
                favLabel,
                false,
                false,
            };
            m_cards.push_back(refs);
            updateCardVisual(cardIdx, pal);

            const QString wpPath = entry.path;
            cardHit->onHoverChanged = [this, cardIdx](bool hovered) {
                if (cardIdx < 0 || cardIdx >= static_cast<int>(m_cards.size())) return;
                m_cards[cardIdx].hovered = hovered;
                if (hovered && m_selectedIdx != cardIdx) {
                    setSelectedIndex(cardIdx, false);
                } else {
                    updateCardVisual(cardIdx, currentPalette());
                }
            };
            cardHit->onClick = [this, wpPath]() {
                QMetaObject::invokeMethod(this, [this, wpPath]() {
                    applyWallpaper(wpPath);
                    closeOverlay();
                }, Qt::QueuedConnection);
            };

            favHit->onHoverChanged = [this, cardIdx](bool hovered) {
                if (cardIdx < 0 || cardIdx >= static_cast<int>(m_cards.size())) return;
                m_cards[cardIdx].favHovered = hovered;
                updateCardVisual(cardIdx, currentPalette());
            };
            favHit->onClick = [this, wpPath]() {
                QMetaObject::invokeMethod(this, [this, wpPath]() {
                    toggleFavorite(wpPath);
                }, Qt::QueuedConnection);
            };

            requestCardThumbnail(imgView, entry.path, entry.canonicalPath, i < kPriorityCards, gen);
            row->addChild(cardRoot, 0.0);
        }

        content->addChild(row, 0.0);
    }

    content->addChild(makeVSpacer(kBottomBreath), 0.0);

    content->relayout(true);
    m_scroll->syncContentGeometry();
}

void WallpaperWindow::updateCardVisual(int idx, const OverlayPalette& pal) {
    if (idx < 0 || idx >= static_cast<int>(m_cards.size())) return;
    CardRefs& card = m_cards[idx];

    const bool isSelected = (idx == m_selectedIdx);
    const bool isFocusedOrHovered = isSelected || card.hovered;
    const bool isActive = !m_activePath.isEmpty() &&
        (card.path == m_activePath ||
         (!m_activeCanonical.isEmpty() && card.canonicalPath == m_activeCanonical));

    if (card.bg) {
        card.bg->setCustomBackground(cardPlaceholderColor(pal.dark), kCardRadius);
    }
    if (card.captionBar) {
        card.captionBar->setVisible(isFocusedOrHovered);
    }
    if (card.ring) {
        if (isFocusedOrHovered) {
            card.ring->setCustomBorder(pal.accent, lerp::kit::Tokens::Border::Ring);
        } else if (isActive) {
            card.ring->setCustomBorder(QColor(Qt::white), lerp::kit::Tokens::Border::Ring);
        } else {
            card.ring->setCustomBorder(fieldBorderColor(pal.dark), lerp::kit::Tokens::Border::Hairline);
        }
    }
    if (card.favBtn) {
        card.favBtn->setVisible(card.favorite || isFocusedOrHovered);
        card.favBtn->setCustomBackground(
            withAlpha(QColor(Qt::black), card.favHovered ? 184 : 122),
            lerp::kit::Tokens::Radius::Pill);
    }
    if (card.favLabel) {
        card.favLabel->setText(card.favorite ? QStringLiteral("★") : QStringLiteral("☆"));
        card.favLabel->setCustomColor(card.favorite ? policy::themePalette(pal.dark).warning
                                                    : QColor(Qt::white));
    }
}

void WallpaperWindow::setSelectedIndex(int idx, bool ensureVisible) {
    const int count = static_cast<int>(m_cards.size());
    if (count == 0) {
        m_selectedIdx = -1;
        return;
    }
    const int clamped = std::clamp(idx, 0, count - 1);
    const int prev = m_selectedIdx;
    m_selectedIdx = clamped;

    const OverlayPalette pal = currentPalette();
    if (prev >= 0 && prev < count && prev != clamped) {
        updateCardVisual(prev, pal);
    }
    updateCardVisual(clamped, pal);
    if (ensureVisible) ensureCardVisible(clamped);
}

void WallpaperWindow::moveSelection(int delta) {
    const int count = static_cast<int>(m_cards.size());
    if (count == 0) return;
    if (m_selectedIdx < 0 || m_selectedIdx >= count) {
        setSelectedIndex(0, true);
        return;
    }
    setSelectedIndex(std::clamp(m_selectedIdx + delta, 0, count - 1), true);
}

void WallpaperWindow::ensureCardVisible(int idx) {
    if (!m_scroll || idx < 0) return;
    const int cols = std::max(1, m_lastColumns > 0 ? m_lastColumns : computeColumns());
    const int row = idx / cols;
    const qreal rowTop = static_cast<qreal>(row) * (m_cardHeight + kCardGap);
    const qreal rowBot = rowTop + m_cardHeight + kBottomBreath;
    m_scroll->ensureRangeVisible(rowTop, rowBot, 0.0);
}

void WallpaperWindow::applySelected() {
    if (m_cards.isEmpty()) return;
    const int idx = (m_selectedIdx >= 0 && m_selectedIdx < static_cast<int>(m_cards.size()))
        ? m_selectedIdx
        : 0;
    const QString path = m_cards[idx].path;
    applyWallpaper(path);
    closeOverlay();
}

void WallpaperWindow::toggleSelectedFavorite() {
    if (m_selectedIdx < 0 || m_selectedIdx >= static_cast<int>(m_cards.size())) return;
    toggleFavorite(m_cards[m_selectedIdx].path);
}

void WallpaperWindow::toggleFavorite(const QString& path) {
    if (path.isEmpty()) return;
    const QString canon = canonicalOrAbs(path);
    const QString selectedBefore =
        (m_selectedIdx >= 0 && m_selectedIdx < static_cast<int>(m_cards.size()))
            ? m_cards[m_selectedIdx].canonicalPath
            : QString();

    bool removed = false;
    for (qsizetype i = 0; i < m_favorites.size(); ++i) {
        if (canonicalOrAbs(m_favorites[i]) == canon) {
            m_favorites.removeAt(i);
            removed = true;
            break;
        }
    }
    if (!removed) {
        m_favorites.push_back(path);
    }

    m_favCanonicalSet.clear();
    QStringList serialized;
    serialized.reserve(m_favorites.size());
    for (const QString& fp : m_favorites) {
        m_favCanonicalSet.insert(canonicalOrAbs(fp));
        serialized.push_back(fp);
    }

    if (m_ctx.settings) {
        m_ctx.settings->bar().wallpaperFavs.set(serialized);
    }

    scanWallpapers();
    rebuildGallery();

    if (!selectedBefore.isEmpty()) {
        for (int i = 0; i < static_cast<int>(m_cards.size()); ++i) {
            if (m_cards[i].canonicalPath == selectedBefore) {
                setSelectedIndex(i, true);
                break;
            }
        }
    }
}

void WallpaperWindow::applyWallpaper(const QString& path) {
    if (path.isEmpty()) return;

    QString customCmd;
    if (m_ctx.settings) {
        customCmd = m_ctx.settings->system().wallpaperCmd.get().trimmed();
        if (customCmd.isEmpty()) {
            customCmd = m_ctx.settings->bar().wallpaperCmd.get().trimmed();
        }
    }

    if (m_ctx.actions) {
        m_ctx.actions->applyWallpaper(path, QString(), customCmd);
    }

    m_activePath = path;
    m_activeCanonical = canonicalOrAbs(path);
    const OverlayPalette pal = currentPalette();
    for (int i = 0; i < static_cast<int>(m_cards.size()); ++i) {
        updateCardVisual(i, pal);
    }

    if (m_ctx.settings) {
        const bool dark = isDark();
        QVector<QString> allPaths;
        allPaths.reserve(m_entries.size());
        for (const WallpaperEntry& e : m_entries) allPaths.push_back(e.path);
        const WallpaperPair pair = detectWallpaperPair(path, allPaths);

        m_ctx.settings->set(QStringLiteral("bar.wallpaperPath"), path);
        m_ctx.settings->set(QStringLiteral("bar.wallpaperVideo"), QString());
        if (pair.valid()) {
            m_ctx.settings->set(QStringLiteral("bar.wpPairLight"), pair.light);
            m_ctx.settings->set(QStringLiteral("bar.wpPairDark"), pair.dark);
        } else {
            m_ctx.settings->set(dark ? QStringLiteral("bar.wpPairDark") : QStringLiteral("bar.wpPairLight"), path);
        }
    }
}

void WallpaperWindow::pickFolder() {
    if (m_pickingFolder || !m_folderProc) return;
    m_pickingFolder = true;

    m_screen = QPointer<QScreen>(screen());
    const QString startDir = primaryWallpaperDir();

    // Release exclusive keyboard focus and deactivate glass cleanly while picker dialog runs.
    m_open = false;
    m_transition->stop();
    ++m_galleryGen;
    lerp::kit::ThumbnailPool::instance().cancelFor(this);
    m_glass.deactivate();
    closeDismissLayer();
    if (isVisible()) hideAndTrim();

    static const QString kScript = QStringLiteral(
        "d=\"$1\"; [ -d \"$d\" ] || d=\"$HOME\"\n"
        "if command -v zenity >/dev/null 2>&1; then\n"
        "  zenity --file-selection --directory --filename=\"$d/\" --title=\"Wallpaper folder\" 2>/dev/null\n"
        "elif command -v kdialog >/dev/null 2>&1; then\n"
        "  kdialog --getexistingdirectory \"$d\" 2>/dev/null\n"
        "elif command -v yad >/dev/null 2>&1; then\n"
        "  yad --file --directory --filename=\"$d/\" 2>/dev/null\n"
        "else\n"
        "  echo \"!nopicker\"\n"
        "fi\n");

    m_folderProc->run(
        QStringLiteral("/bin/sh"),
        {QStringLiteral("-c"), kScript, QStringLiteral("sh"), startDir},
        [this](int /*exitCode*/, const QByteArray& out) {
            m_pickingFolder = false;
            const QString result = QString::fromLocal8Bit(out).trimmed();
            if (result == QLatin1String("!nopicker")) {
                m_statusError = QStringLiteral("No folder dialog found (install zenity or kdialog)");
            } else if (!result.isEmpty() && QDir(result).exists()) {
                m_statusError.clear();
                m_overrideDir = cleanExpandedPath(result);
                if (m_ctx.settings) {
                    m_ctx.settings->set(QStringLiteral("bar.wallpaperDir"), m_overrideDir);
                }
            }
            openOn(m_screen.data());
        });
}

void WallpaperWindow::openOn(QScreen* screen) {
    QScreen* target = resolveTargetScreen(screen);
    m_screen = QPointer<QScreen>(target);

    const QSize scrSz = target ? target->size() : QSize(1536, 864);
    const int winW = std::max(kMinPanelWidth, std::min(kMaxPanelWidth, scrSz.width() - kScreenMarginX));
    const int winH = std::max(kMinPanelHeight, std::min(kMaxPanelHeight, scrSz.height() - kScreenMarginY));
    const QSize sz(winW, winH);

    m_open = false;
    openDismissLayer(target, QStringLiteral("lerp-wallpaper-dismiss"));
    if (target) setScreen(target);
    applySurfaceConfig(target, sz);
    resize(sz);

    m_suppressFilter = true;
    m_filterQuery.clear();
    if (m_searchField) {
        m_searchField->clear();
        m_searchField->clearFocus();
    }
    m_suppressFilter = false;

    m_selectedIdx = 0;
    m_chooseHovered = false;
    m_pathHovered = false;
    loadFavoritesFromSettings();
    m_activePath = currentWallpaperPath();
    m_activeCanonical = canonicalOrAbs(m_activePath);
    scanWallpapers();

    m_open = true;
    const OverlayPalette pal = currentPalette();
    syncGlass();
    syncHeaderVisuals(pal);
    if (m_root) {
        m_root->setSize(QSizeF(static_cast<qreal>(winW), static_cast<qreal>(winH)));
        m_root->relayout(true);
    }
    if (m_pathHit && m_pathBox) m_pathHit->setSize(QSizeF(m_pathBox->width(), m_pathBox->height()));
    if (m_chooseHit && m_chooseBtn) m_chooseHit->setSize(QSizeF(m_chooseBtn->width(), m_chooseBtn->height()));
    rebuildGallery();
    if (m_scroll) m_scroll->scrollToTop();

    m_transition->open(isReduceMotion(), true);
    show();
    requestActivate();
}

void WallpaperWindow::closeOverlay() {
    if (!m_open && !isVisible()) return;
    m_open = false;
    ++m_galleryGen;
    lerp::kit::ThumbnailPool::instance().cancelFor(this);
    closeDismissLayer();
    if (!isVisible()) {
        finishClose();
        return;
    }
    m_transition->close(isReduceMotion());
}

void WallpaperWindow::finishClose() {
    m_glass.deactivate();
    m_cards.clear();
    if (m_scroll && m_scroll->content()) m_scroll->content()->clearChildren();
    closeDismissLayer();
    if (isVisible()) {
        hideAndTrim();
    }
    emit closed();
}

void WallpaperWindow::keyPressEvent(QKeyEvent* ev) {
    if (!ev || !m_open) {
        OverlayWindowBase::keyPressEvent(ev);
        return;
    }

    const int key = ev->key();
    const Qt::KeyboardModifiers mods = ev->modifiers();
    const bool searchFocused = m_searchField && m_searchField->isFocused();

    if (searchFocused) {
        if (key == Qt::Key_Escape) {
            if (!m_filterQuery.isEmpty() || !m_searchField->text().isEmpty()) {
                m_searchField->clear();
                m_searchField->clearFocus();
            } else {
                closeOverlay();
            }
            ev->accept();
            return;
        }
        if (key == Qt::Key_Down) {
            m_searchField->clearFocus();
            if (!m_cards.isEmpty() && (m_selectedIdx < 0 || m_selectedIdx >= static_cast<int>(m_cards.size()))) {
                setSelectedIndex(0, true);
            }
            ev->accept();
            return;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            applySelected();
            ev->accept();
            return;
        }
        OverlayWindowBase::keyPressEvent(ev);
        return;
    }

    const int cols = std::max(1, m_lastColumns > 0 ? m_lastColumns : computeColumns());
    switch (key) {
    case Qt::Key_Escape:
        handleEscape();
        ev->accept();
        return;
    case Qt::Key_Left:
        moveSelection(-1);
        ev->accept();
        return;
    case Qt::Key_Right:
        moveSelection(1);
        ev->accept();
        return;
    case Qt::Key_Up:
        moveSelection(-cols);
        ev->accept();
        return;
    case Qt::Key_Down:
        moveSelection(cols);
        ev->accept();
        return;
    case Qt::Key_Home:
        setSelectedIndex(0, true);
        ev->accept();
        return;
    case Qt::Key_End:
        setSelectedIndex(static_cast<int>(m_cards.size()) - 1, true);
        ev->accept();
        return;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        applySelected();
        ev->accept();
        return;
    case Qt::Key_Space:
        toggleSelectedFavorite();
        ev->accept();
        return;
    case Qt::Key_Slash:
        if (m_searchField) m_searchField->focusInput();
        ev->accept();
        return;
    default:
        break;
    }

    const QString text = ev->text();
    if (!(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) &&
        text.size() == 1 && text[0].unicode() > 32 && m_searchField) {
        if (text == QLatin1String("/")) {
            m_searchField->focusInput();
        } else {
            const QString next = m_searchField->text() + text;
            m_searchField->setText(next);
            m_searchField->focusInput();
            m_searchField->setCursorPosition(static_cast<int>(next.size()));
        }
        ev->accept();
        return;
    }

    OverlayWindowBase::keyPressEvent(ev);
}

void WallpaperWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    syncGlass();
    if (m_root) {
        m_root->setSize(QSizeF(static_cast<qreal>(width()), static_cast<qreal>(height())));
        m_root->relayout(true);
    }
    if (m_pathHit && m_pathBox) m_pathHit->setSize(QSizeF(m_pathBox->width(), m_pathBox->height()));
    if (m_chooseHit && m_chooseBtn) m_chooseHit->setSize(QSizeF(m_chooseBtn->width(), m_chooseBtn->height()));
    if (m_open && (computeColumns() != m_lastColumns || width() != m_lastGalleryWidth)) {
        rebuildGallery();
    } else if (m_scroll) {
        m_scroll->syncContentGeometry();
    }
}

} // namespace lerp::shell

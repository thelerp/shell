#include "surfaces/DesktopSheets.hpp"

#include "overlays/OverlayUtils.hpp"

#include <lerp/kit/Declarative.hpp>
#include <lerp/kit/LerpKit.hpp>

#include <QElapsedTimer>
#include <QFileInfo>
#include <QFont>
#include <QQuickItem>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lerp::shell::desktop {

namespace {

using namespace lerp::kit;
namespace T = lerp::kit::Tokens;

constexpr qreal kSheetRadius = 16.0;
constexpr qreal kHeadH = 44.0;
constexpr qreal kEdgeMargin = 8.0;

QColor tintColor(bool dark, qreal da, qreal la) {
    return dark ? QColor(255, 255, 255, std::clamp(static_cast<int>(std::lround(da * 255.0)), 0, 255))
                : QColor(0, 0, 0, std::clamp(static_cast<int>(std::lround(la * 255.0)), 0, 255));
}

QColor sheetFg(bool dark) {
    return dark ? QColor(255, 255, 255, 235) : QColor(0, 0, 0, 219);
}

QColor sheetFg2(bool dark) {
    return dark ? QColor(255, 255, 255, 143) : QColor(0, 0, 0, 133);
}

QString badgeEmojiFrom(const QString& glyph) {
    return glyph.startsWith(QLatin1StringView("emoji:")) ? glyph.mid(6) : QString();
}

QString badgeSymFrom(const QString& glyph) {
    return glyph.startsWith(QLatin1StringView("sym:")) ? glyph.mid(4) : QString();
}

static inline void setBoxSize(FlexItem* item, qreal w, qreal h) {
    item->setFixedWidth(w);
    item->setFixedHeight(h);
}

FlexItem* makeCircleCloseButton(bool dark, std::function<void()> onClick) {
    auto* btn = new FlexItem(FlexDirection::Row);
    setBoxSize(btn, 24.0, 24.0);
    btn->setAlign(FlexAlign::Center);
    btn->setJustify(FlexJustify::Center);
    btn->setCustomBackground(tintColor(dark, 0.16, 0.11), 12.0);
    auto* ic = new Icon(btn);
    ic->setIcon(IconId::Close);
    ic->setSize(12.0);
    ic->setCustomColor(tintColor(dark, 0.88, 0.62));
    ic->setPosition(QPointF(6.0, 6.0));
    auto* hit = new InteractiveArea(btn);
    hit->setPosition(QPointF(0.0, 0.0));
    hit->setSize(QSizeF(24.0, 24.0));
    hit->setCursor(Qt::PointingHandCursor);
    QPointer<FlexItem> safeBtn(btn);
    hit->onHoverChanged = [safeBtn, dark](bool h) {
        if (auto* b = safeBtn.data()) {
            b->setCustomBackground(tintColor(dark, h ? 0.30 : 0.16, h ? 0.20 : 0.11), 12.0);
        }
    };
    hit->onClick = std::move(onClick);
    return btn;
}

FlexItem* makePillButton(const QString& text, bool dark, std::function<void()> onClick) {
    auto* btn = new FlexItem(FlexDirection::Row);
    btn->setFixedHeight(24.0);
    btn->setAlign(FlexAlign::Center);
    btn->setJustify(FlexJustify::Center);
    btn->setPadding(0.0, 11.0);
    btn->setCustomBackground(tintColor(dark, 0.14, 0.08), 12.0);
    btn->setCustomBorder(tintColor(dark, 0.16, 0.10), 1.0);
    auto* lbl = new Label();
    lbl->setText(text);
    lbl->setFontSize(12);
    lbl->setFontWeight(QFont::Medium);
    lbl->setCustomColor(sheetFg(dark));
    btn->addChild(lbl, 0.0);
    btn->relayout(true);
    const qreal w = std::max<qreal>(44.0, btn->implicitWidth());
    btn->setFixedWidth(w);

    auto* hit = new InteractiveArea(btn);
    hit->setPosition(QPointF(0.0, 0.0));
    hit->setSize(QSizeF(w, 24.0));
    hit->setCursor(Qt::PointingHandCursor);
    QPointer<FlexItem> safeBtn(btn);
    hit->onHoverChanged = [safeBtn, dark](bool h) {
        if (auto* b = safeBtn.data()) {
            b->setCustomBackground(tintColor(dark, h ? 0.24 : 0.14, h ? 0.14 : 0.08), 12.0);
        }
    };
    hit->onClick = std::move(onClick);
    return btn;
}

void attachFolderBadgeOverlay(QQuickItem* host,
                              const QString& folderColor,
                              const QString& glyph,
                              qreal size,
                              qreal emojiPx,
                              qreal symSize) {
    const QString emoji = badgeEmojiFrom(glyph);
    const QString sym = badgeSymFrom(glyph);
    if (!emoji.isEmpty()) {
        auto* lbl = new Label(host);
        lbl->setText(emoji);
        lbl->setFontSize(static_cast<int>(std::lround(emojiPx)));
        lbl->setTextAlign(TextAlign::Center);
        lbl->setFixedWidth(size);
        lbl->setPosition(QPointF(0.0, std::round(size * 0.34)));
        return;
    }
    if (!sym.isEmpty()) {
        const IconId id = mapSymbolToIconId(sym);
        if (id != IconId::None) {
            auto* ic = new Icon(host);
            ic->setIcon(id);
            ic->setSize(symSize);
            ic->setCustomColor(folderBadgeTint(folderColor));
            ic->setPosition(QPointF((size - symSize) * 0.5, std::round(size * 0.35)));
        }
    }
}

} // namespace

IconId mapSymbolToIconId(const QString& symKind) noexcept {
    if (symKind == QLatin1StringView("star")) return IconId::Star;
    if (symKind == QLatin1StringView("heart")) return IconId::Heart;
    if (symKind == QLatin1StringView("home")) return IconId::Home;
    if (symKind == QLatin1StringView("user")) return IconId::User;
    if (symKind == QLatin1StringView("folder")) return IconId::Folder;
    if (symKind == QLatin1StringView("doc")) return IconId::FileText;
    if (symKind == QLatin1StringView("inbox")) return IconId::Download;
    if (symKind == QLatin1StringView("calendar")) return IconId::Calendar;
    if (symKind == QLatin1StringView("clock")) return IconId::Clock;
    if (symKind == QLatin1StringView("lock")) return IconId::Lock;
    if (symKind == QLatin1StringView("key")) return IconId::Key;
    if (symKind == QLatin1StringView("gear")) return IconId::Settings;
    if (symKind == QLatin1StringView("code")) return IconId::FolderCode;
    if (symKind == QLatin1StringView("terminal")) return IconId::Terminal;
    if (symKind == QLatin1StringView("globe")) return IconId::Globe;
    if (symKind == QLatin1StringView("briefcase")) return IconId::HardDrive;
    if (symKind == QLatin1StringView("camera")) return IconId::Camera;
    if (symKind == QLatin1StringView("video")) return IconId::Video;
    if (symKind == QLatin1StringView("music")) return IconId::Music;
    if (symKind == QLatin1StringView("headphones")) return IconId::Headphones;
    if (symKind == QLatin1StringView("gamepad")) return IconId::Gamepad;
    if (symKind == QLatin1StringView("book")) return IconId::BookOpen;
    if (symKind == QLatin1StringView("sparkle")) return IconId::Sparkles;
    if (symKind == QLatin1StringView("bolt")) return IconId::Zap;
    if (symKind == QLatin1StringView("sun")) return IconId::Sun;
    if (symKind == QLatin1StringView("sunrise")) return IconId::Sun;
    if (symKind == QLatin1StringView("moon")) return IconId::Moon;
    if (symKind == QLatin1StringView("cloud")) return IconId::History;
    if (symKind == QLatin1StringView("flame")) return IconId::Zap;
    if (symKind == QLatin1StringView("leaf")) return IconId::Sparkles;
    if (symKind == QLatin1StringView("droplet")) return IconId::Contrast;
    if (symKind == QLatin1StringView("snowflake")) return IconId::Sparkles;
    if (symKind == QLatin1StringView("compass")) return IconId::Location;
    if (symKind == QLatin1StringView("paw")) return IconId::Heart;
    if (symKind == QLatin1StringView("rocket")) return IconId::ArrowUp;
    if (symKind == QLatin1StringView("plane")) return IconId::ArrowRight;
    if (symKind == QLatin1StringView("trophy")) return IconId::Star;
    if (symKind == QLatin1StringView("gift")) return IconId::Bookmark;
    if (symKind == QLatin1StringView("tag")) return IconId::Hash;
    if (symKind == QLatin1StringView("eye")) return IconId::Eye;
    if (symKind == QLatin1StringView("archive")) return IconId::Archive;
    if (symKind == QLatin1StringView("link")) return IconId::ArrowRight;
    return IconId::None;
}

DesktopSheetHost::DesktopSheetHost(QQuickItem* parentLayer, SheetCallbacks callbacks, QObject* parent)
    : QObject(parent)
    , m_parentLayer(parentLayer)
    , m_cb(std::move(callbacks)) {
    m_scrim = new FlexItem(FlexDirection::Column, m_parentLayer);
    m_scrim->setPosition(QPointF(0.0, 0.0));
    m_scrim->setSize(m_surfaceSize);
    m_scrim->setBackground(ColorRole::Transparent, 0.0);
    m_scrim->setVisible(false);
    m_scrim->setZ(55.0);

    auto* scrimHit = new InteractiveArea(m_scrim);
    scrimHit->setPosition(QPointF(0.0, 0.0));
    scrimHit->setSize(m_surfaceSize);
    scrimHit->onClick = [this]() { handleScrimClick(); };

    m_stage = new QQuickItem(m_parentLayer);
    m_stage->setVisible(false);
    m_stage->setOpacity(0.0);
    m_stage->setZ(60.0);
    m_stage->setTransformOrigin(QQuickItem::Center);

    m_glass.attach(m_stage, QRectF(0.0, 0.0, 320.0, 200.0), kSheetRadius, QStringLiteral("frost"));
    m_glass.deactivate();

    m_body = new QQuickItem(m_stage);
    m_body->setZ(2.0);

    m_animTimer = new QTimer(this);
    m_animTimer->setInterval(16);
    connect(m_animTimer, &QTimer::timeout, this, [this]() {
        const qint64 elapsedMs = m_animClock.isValid() ? m_animClock.restart() : 16;
        const qreal dt = std::clamp(static_cast<qreal>(elapsedMs) / 1000.0, 0.001, 0.05);
        const bool settled = !m_progress.step(dt, m_reduceMotion);
        applyProgress(m_progress.value);
        if (settled) {
            m_animTimer->stop();
            if (!m_open) {
                clearBody();
                m_glass.deactivate();
                if (auto* fb = m_glass.fallbackBg()) fb->setVisible(false);
                if (m_stage) m_stage->setVisible(false);
                if (m_scrim) m_scrim->setVisible(false);
                m_kind = ActiveSheetKind::None;
                if (m_cb.onClose) m_cb.onClose();
            }
        }
    });
}

DesktopSheetHost::~DesktopSheetHost() {
    if (m_animTimer) m_animTimer->stop();
    m_glass.deactivate();
    clearBody();
}

void DesktopSheetHost::syncAppearance(bool dark, bool glassEnabled, bool reduceTransparency,
                                      bool reduceMotion, const OverlayPalette& pal,
                                      const QSizeF& surfaceSize) {
    const bool themeChanged = (m_dark != dark);
    m_dark = dark;
    m_glassEnabled = glassEnabled;
    m_reduceTransparency = reduceTransparency;
    m_reduceMotion = reduceMotion;
    m_pal = pal;
    m_surfaceSize = surfaceSize;
    if (m_scrim) {
        m_scrim->setSize(m_surfaceSize);
        for (QQuickItem* ch : m_scrim->childItems()) {
            ch->setSize(m_surfaceSize);
        }
    }
    if (m_open && themeChanged) {
        rebuildContent();
    }
    syncGlass();
}

void DesktopSheetHost::syncGlass() {
    if (!m_stage || !m_stage->isVisible()) return;
    m_glass.sync(m_glassEnabled, m_reduceTransparency, m_pal);
}

void DesktopSheetHost::clearBody() {
    m_customizeHoverLbl = nullptr;
    m_linkInput = nullptr;
    m_linkErrorLbl = nullptr;
    if (!m_body) return;
    for (QQuickItem* ch : m_body->childItems()) {
        disposeQuickItem(ch);
    }
}

void DesktopSheetHost::applyProgress(qreal t) {
    const qreal c = motion::clamp01(t);
    if (m_stage) {
        m_stage->setOpacity(c);
        m_stage->setScale(0.96 + 0.04 * c);
    }
}

void DesktopSheetHost::beginShow(ActiveSheetKind kind, qreal w, qreal h,
                                 const QRectF& anchorRect, bool customizePlacement) {
    m_kind = kind;
    m_sheetW = w;
    m_sheetH = h;
    m_open = true;

    const qreal winW = m_surfaceSize.width();
    const qreal winH = m_surfaceSize.height();
    qreal x = std::max(kEdgeMargin, (winW - w) * 0.5);
    qreal y = std::max(kEdgeMargin, (winH - h) * 0.5);

    if (m_cb.placeNear) {
        if (customizePlacement && anchorRect.isValid()) {
            const qreal gap = 12.0;
            const auto leftOpt = m_cb.placeNear(w, h, anchorRect.x() - w - gap, anchorRect.y() - 4.0);
            const auto rightOpt = m_cb.placeNear(w, h, anchorRect.right() + gap, anchorRect.y() - 4.0);
            const auto chosen = (anchorRect.x() - w - gap >= kEdgeMargin && leftOpt.score <= rightOpt.score)
                ? leftOpt : rightOpt;
            x = chosen.x;
            y = chosen.y;
        } else {
            const qreal top = (m_cb.barBottom ? m_cb.barBottom() : 28.0) + kEdgeMargin;
            const qreal bottom = (m_cb.freeBottom ? m_cb.freeBottom((winW - w) * 0.5, (winW + w) * 0.5) : winH) - kEdgeMargin;
            const qreal desiredY = top + std::max<qreal>(0.0, (bottom - top - h) * 0.5) - 16.0;
            const auto p = m_cb.placeNear(w, h, (winW - w) * 0.5, desiredY);
            x = p.x;
            y = p.y;
        }
    }

    if (m_scrim) {
        m_scrim->setSize(m_surfaceSize);
        m_scrim->setVisible(true);
    }
    if (m_stage) {
        m_stage->setPosition(QPointF(std::round(x), std::round(y)));
        m_stage->setSize(QSizeF(w, h));
        m_stage->setVisible(true);
    }
    if (m_body) {
        m_body->setPosition(QPointF(0.0, 0.0));
        m_body->setSize(QSizeF(w, h));
    }
    m_glass.setGeometry(QRectF(0.0, 0.0, w, h), kSheetRadius);
    rebuildContent();
    syncGlass();

    m_progress.target = 1.0;
    m_progress.speed = 20.0;
    if (m_reduceMotion) {
        m_progress.value = 1.0;
        applyProgress(1.0);
    } else {
        m_animClock.restart();
        if (!m_animTimer->isActive()) m_animTimer->start();
    }
}

void DesktopSheetHost::openPreview(const SheetItemInfo& item,
                                   const QString& desktopDir,
                                   const QVariantMap& statMap,
                                   const QString& mimeType,
                                   const QSize& imageDims) {
    m_previewItem = item;
    m_desktopDir = desktopDir;
    m_previewStat = statMap;
    m_previewMime = mimeType;
    m_previewImageDims = imageDims;

    int rows = 5; // Kind, Size, Created, Modified, Where
    if (item.isImage && imageDims.isValid()) ++rows;
    if (!statMap.value(QStringLiteral("link")).toString().isEmpty()) ++rows;
    if (!statMap.value(QStringLiteral("perms")).toString().isEmpty()) ++rows;

    const qreal w = 440.0;
    const qreal h = kHeadH + 118.0 + static_cast<qreal>(rows) * 22.0 + 22.0;
    beginShow(ActiveSheetKind::Preview, w, h, QRectF(), false);
}

void DesktopSheetHost::openPicture(const SheetItemInfo& item, const QImage& fullImage) {
    if (fullImage.isNull()) {
        if (m_cb.onFallbackPreview) m_cb.onFallbackPreview(item.path);
        return;
    }
    m_pictureItem = item;
    m_pictureImage = fullImage;

    const qreal pad = 14.0;
    const qreal footH = 26.0;
    const qreal maxW = std::max<qreal>(120.0, std::round(m_surfaceSize.width() * 0.54) - 2.0 * pad);
    const qreal maxH = std::max<qreal>(120.0, std::round(m_surfaceSize.height() * 0.58) - kHeadH - footH - pad - 4.0);
    const qreal fit = std::min({1.0, maxW / fullImage.width(), maxH / fullImage.height()});
    const qreal picW = std::round(fullImage.width() * fit);
    const qreal picH = std::round(fullImage.height() * fit);
    const qreal w = std::max<qreal>(340.0, picW + 2.0 * pad);
    const qreal h = kHeadH + pad + picH + footH + 4.0;

    beginShow(ActiveSheetKind::Picture, w, h, QRectF(), false);
}

void DesktopSheetHost::openCustomize(const QStringList& dirPaths,
                                     const QString& displayLabel,
                                     const QString& currentColor,
                                     const QString& currentGlyph,
                                     const QRectF& anchorTileRect) {
    if (dirPaths.isEmpty()) return;
    m_customizePaths = dirPaths;
    m_customizeLabel = displayLabel;
    m_customizeColor = currentColor;
    m_customizeGlyph = currentGlyph;
    m_customizeEmojiMode = currentGlyph.startsWith(QLatin1StringView("emoji:"));
    m_customizeExtraColors = false;
    m_customizeHoverLabel.clear();
    beginShow(ActiveSheetKind::Customize, 316.0, 456.0, anchorTileRect, true);
}

void DesktopSheetHost::refreshCustomizeState(const QString& currentColor, const QString& currentGlyph) {
    if (!m_open || m_kind != ActiveSheetKind::Customize) return;
    m_customizeColor = currentColor;
    m_customizeGlyph = currentGlyph;
    rebuildContent();
}

void DesktopSheetHost::openLink() {
    m_linkPath.clear();
    m_linkError.clear();
    beginShow(ActiveSheetKind::Link, 420.0, kHeadH + 128.0, QRectF(), false);
    if (auto* input = m_linkInput.data()) {
        QPointer<TextField> safe(input);
        QTimer::singleShot(0, this, [safe]() {
            if (auto* f = safe.data()) f->focusInput();
        });
    }
}

void DesktopSheetHost::setLinkPath(const QString& path) {
    m_linkPath = path;
    m_linkError.clear();
    if (auto* input = m_linkInput.data()) input->setText(path);
    if (auto* err = m_linkErrorLbl.data()) err->setText(QString());
}

void DesktopSheetHost::setLinkError(const QString& message) {
    m_linkError = message;
    if (auto* err = m_linkErrorLbl.data()) err->setText(message);
}

void DesktopSheetHost::handleLinkFinished(bool ok) {
    if (!m_open || m_kind != ActiveSheetKind::Link) return;
    if (ok) {
        close();
    } else {
        setLinkError(QStringLiteral("That folder doesn't exist."));
    }
}

void DesktopSheetHost::close(bool immediate) {
    if (!m_open && (!m_stage || !m_stage->isVisible())) return;
    m_open = false;
    m_progress.target = 0.0;
    m_progress.speed = 26.0;
    if (immediate || m_reduceMotion) {
        if (m_animTimer) m_animTimer->stop();
        m_progress.value = 0.0;
        applyProgress(0.0);
        clearBody();
        m_glass.deactivate();
        if (auto* fb = m_glass.fallbackBg()) fb->setVisible(false);
        if (m_stage) m_stage->setVisible(false);
        if (m_scrim) m_scrim->setVisible(false);
        m_kind = ActiveSheetKind::None;
        if (m_cb.onClose) m_cb.onClose();
        return;
    }
    m_animClock.restart();
    if (m_animTimer && !m_animTimer->isActive()) m_animTimer->start();
}

void DesktopSheetHost::handleEscape() {
    close();
}

void DesktopSheetHost::handleAccepted() {
    if (m_kind == ActiveSheetKind::Link && m_linkInput) {
        const QString trimmed = m_linkInput->text().trimmed();
        if (trimmed.isEmpty()) {
            setLinkError(QStringLiteral("Type or choose a folder."));
            return;
        }
        setLinkError({});
        if (m_cb.onLinkFolder) m_cb.onLinkFolder(trimmed);
    }
}

void DesktopSheetHost::handleScrimClick() {
    close();
}

void DesktopSheetHost::rebuildContent() {
    clearBody();
    switch (m_kind) {
    case ActiveSheetKind::Preview: buildPreviewContent(); break;
    case ActiveSheetKind::Picture: buildPictureContent(); break;
    case ActiveSheetKind::Customize: buildCustomizeContent(); break;
    case ActiveSheetKind::Link: buildLinkContent(); break;
    case ActiveSheetKind::None: break;
    }
}

void DesktopSheetHost::buildPreviewContent() {
    const QColor fg = sheetFg(m_dark);
    const QColor fg2 = sheetFg2(m_dark);
    const qreal w = m_sheetW;

    // Header: centered title, left close button, right Open pill, bottom divider.
    auto* closeBtn = makeCircleCloseButton(m_dark, [this]() { close(); });
    closeBtn->setParentItem(m_body);
    closeBtn->setPosition(QPointF(12.0, (kHeadH - 24.0) * 0.5));

    const QString targetPath = m_previewItem.path;
    auto* openBtn = makePillButton(QStringLiteral("Open"), m_dark, [this, targetPath]() {
        close();
        if (m_cb.onOpenPath) m_cb.onOpenPath(targetPath);
    });
    openBtn->setParentItem(m_body);
    openBtn->setPosition(QPointF(w - openBtn->width() - 12.0, (kHeadH - 24.0) * 0.5));

    const qreal sideReserve = std::max<qreal>(48.0, openBtn->width() + 22.0);
    auto* titleLbl = new Label(m_body);
    titleLbl->setText(m_previewItem.displayName);
    titleLbl->setFontSize(13);
    titleLbl->setFontWeight(QFont::DemiBold);
    titleLbl->setCustomColor(fg);
    titleLbl->setTextAlign(TextAlign::Center);
    titleLbl->setElide(TextElide::Middle);
    titleLbl->setFixedWidth(std::max<qreal>(40.0, w - 2.0 * sideReserve));
    titleLbl->setPosition(QPointF(sideReserve, (kHeadH - 18.0) * 0.5));

    auto* headDiv = new FlexItem(FlexDirection::Row, m_body);
    headDiv->setPosition(QPointF(12.0, kHeadH - 1.0));
    headDiv->setSize(QSizeF(w - 24.0, 1.0));
    headDiv->setCustomBackground(tintColor(m_dark, 0.12, 0.10), 0.0);

    // Body
    const qreal bodyY = kHeadH;
    auto* heroHost = new QQuickItem(m_body);
    heroHost->setPosition(QPointF(22.0, bodyY + 14.0));
    heroHost->setSize(QSizeF(84.0, 84.0));

    auto* heroImg = new ImageView(heroHost);
    heroImg->setPosition(QPointF(0.0, 0.0));
    heroImg->setSize(QSizeF(84.0, 84.0));
    heroImg->setFit(m_previewItem.isImage ? ImageFit::Cover : ImageFit::Contain);
    if (m_previewItem.isImage) heroImg->setRadius(4.0);
    if (!m_previewItem.iconImage.isNull()) {
        heroImg->setImage(m_previewItem.iconImage);
    }
    if (m_previewItem.isDir) {
        attachFolderBadgeOverlay(heroHost, m_previewItem.folderColor, m_previewItem.folderGlyph, 84.0, 34.0, 32.0);
    }

    const qreal infoX = 22.0 + 84.0 + 18.0;
    const qreal infoW = w - infoX - 22.0;
    auto* nameLbl = new Label(m_body);
    nameLbl->setText(m_previewItem.displayName);
    nameLbl->setFontSize(16);
    nameLbl->setFontWeight(QFont::DemiBold);
    nameLbl->setCustomColor(fg);
    nameLbl->setWrap(true);
    nameLbl->setMaxLines(2);
    nameLbl->setElide(TextElide::Middle);
    nameLbl->setFixedWidth(infoW);
    nameLbl->setPosition(QPointF(infoX, bodyY + 20.0));

    const bool ready = m_previewStat.value(QStringLiteral("ready")).toBool();
    const QString kindStr = kindLabel(m_previewItem.fileName, m_previewItem.isDir, m_previewItem.isApp,
                                      m_previewItem.isLink, m_previewItem.isImage, m_previewMime);
    const QString sizeStr = m_previewItem.isDir
        ? (ready ? dirCountText(m_previewStat.value(QStringLiteral("extra")).toLongLong()) : QString())
        : humanSize(ready ? m_previewStat.value(QStringLiteral("size")).toLongLong() : -1);

    auto* subLbl = new Label(m_body);
    subLbl->setText(sizeStr.isEmpty() ? kindStr : (kindStr + QStringLiteral(" \u2014 ") + sizeStr));
    subLbl->setFontSize(12);
    subLbl->setCustomColor(fg2);
    subLbl->setElide(TextElide::Right);
    subLbl->setFixedWidth(infoW);
    subLbl->setPosition(QPointF(infoX, bodyY + 46.0));

    if (m_previewItem.isDir) {
        if (const auto* sw = findFolderSwatch(m_previewItem.folderColor)) {
            auto* tagRow = new FlexItem(FlexDirection::Row, m_body);
            tagRow->setAlign(FlexAlign::Center);
            tagRow->setSpacing(6.0);
            tagRow->setPosition(QPointF(infoX, bodyY + 68.0));
            auto* dot = new FlexItem(FlexDirection::Row);
            setBoxSize(dot, 10.0, 10.0);
            dot->setCustomBackground(QColor(QString::fromLatin1(sw->hex)), 5.0);
            dot->setCustomBorder(QColor(255, 255, 255, 178), 1.0);
            tagRow->addChild(dot, 0.0);
            auto* swLbl = new Label();
            swLbl->setText(QString::fromLatin1(sw->label));
            swLbl->setFontSize(11);
            swLbl->setCustomColor(fg2);
            tagRow->addChild(swLbl, 0.0);
            tagRow->relayout(true);
        }
    }

    auto* midDiv = new FlexItem(FlexDirection::Row, m_body);
    midDiv->setPosition(QPointF(20.0, bodyY + 108.0));
    midDiv->setSize(QSizeF(w - 40.0, 1.0));
    midDiv->setCustomBackground(tintColor(m_dark, 0.12, 0.10), 0.0);

    QVector<QPair<QString, QString>> rows;
    rows.push_back({QStringLiteral("Kind"), kindStr});
    rows.push_back({QStringLiteral("Size"),
                    m_previewItem.isDir
                        ? (ready ? dirCountText(m_previewStat.value(QStringLiteral("extra")).toLongLong())
                                 : QStringLiteral("\u2014"))
                        : humanSize(ready ? m_previewStat.value(QStringLiteral("size")).toLongLong() : -1)});
    rows.push_back({QStringLiteral("Created"), formatTimestamp(m_previewStat.value(QStringLiteral("birth")).toLongLong())});
    rows.push_back({QStringLiteral("Modified"), formatTimestamp(m_previewStat.value(QStringLiteral("mod")).toLongLong())});
    if (m_previewItem.isImage && m_previewImageDims.isValid()) {
        rows.push_back({QStringLiteral("Dimensions"),
                        QStringLiteral("%1 \u00D7 %2").arg(m_previewImageDims.width()).arg(m_previewImageDims.height())});
    }
    rows.push_back({QStringLiteral("Where"), m_desktopDir});
    const QString link = m_previewStat.value(QStringLiteral("link")).toString();
    if (!link.isEmpty()) {
        rows.push_back({QStringLiteral("Links to"), link});
    }
    const QString perms = m_previewStat.value(QStringLiteral("perms")).toString();
    if (!perms.isEmpty()) {
        const QString owner = m_previewStat.value(QStringLiteral("owner")).toString();
        rows.push_back({QStringLiteral("Permissions"), owner.isEmpty() ? perms : (perms + QStringLiteral("  \u2022  ") + owner)});
    }

    qreal ry = bodyY + 118.0;
    for (const auto& [k, v] : rows) {
        auto* kLbl = new Label(m_body);
        kLbl->setText(k);
        kLbl->setFontSize(12);
        kLbl->setCustomColor(fg2);
        kLbl->setTextAlign(TextAlign::End);
        kLbl->setFixedWidth(92.0);
        kLbl->setPosition(QPointF(20.0, ry + 3.0));

        auto* vLbl = new Label(m_body);
        vLbl->setText(v);
        vLbl->setFontSize(12);
        vLbl->setCustomColor(fg);
        vLbl->setElide(TextElide::Middle);
        vLbl->setFixedWidth(w - 40.0 - 104.0);
        vLbl->setPosition(QPointF(20.0 + 104.0, ry + 3.0));
        ry += 22.0;
    }
}

void DesktopSheetHost::buildPictureContent() {
    const QColor fg = sheetFg(m_dark);
    const QColor fg2 = sheetFg2(m_dark);
    const qreal w = m_sheetW;
    const qreal h = m_sheetH;
    const qreal pad = 14.0;
    const qreal footH = 26.0;

    auto* closeBtn = makeCircleCloseButton(m_dark, [this]() { close(); });
    closeBtn->setParentItem(m_body);
    closeBtn->setPosition(QPointF(12.0, (kHeadH - 24.0) * 0.5));

    const QString targetPath = m_pictureItem.path;
    auto* openBtn = makePillButton(QStringLiteral("Open"), m_dark, [this, targetPath]() {
        close();
        if (m_cb.onOpenPath) m_cb.onOpenPath(targetPath);
    });
    openBtn->setParentItem(m_body);
    openBtn->setPosition(QPointF(w - openBtn->width() - 12.0, (kHeadH - 24.0) * 0.5));

    const qreal sideReserve = std::max<qreal>(48.0, openBtn->width() + 22.0);
    auto* titleLbl = new Label(m_body);
    titleLbl->setText(m_pictureItem.fileName);
    titleLbl->setFontSize(13);
    titleLbl->setFontWeight(QFont::DemiBold);
    titleLbl->setCustomColor(fg);
    titleLbl->setTextAlign(TextAlign::Center);
    titleLbl->setElide(TextElide::Middle);
    titleLbl->setFixedWidth(std::max<qreal>(60.0, w - 2.0 * sideReserve));
    titleLbl->setPosition(QPointF(sideReserve, (kHeadH - 18.0) * 0.5));

    auto* div = new FlexItem(FlexDirection::Row, m_body);
    div->setPosition(QPointF(12.0, kHeadH - 1.0));
    div->setSize(QSizeF(w - 24.0, 1.0));
    div->setCustomBackground(tintColor(m_dark, 0.12, 0.10), 0.0);

    const qreal picW = std::max<qreal>(1.0, w - 2.0 * pad);
    const qreal picH = std::max<qreal>(1.0, h - kHeadH - pad - footH - 4.0);
    const qreal imgX = std::round((w - picW) * 0.5);
    const qreal imgY = kHeadH + pad;

    auto* imgView = new ImageView(m_body);
    imgView->setPosition(QPointF(imgX, imgY));
    imgView->setSize(QSizeF(picW, picH));
    imgView->setFit(ImageFit::Contain);
    imgView->setImage(m_pictureImage);

    auto* frame = new FlexItem(FlexDirection::Row, m_body);
    frame->setPosition(QPointF(imgX, imgY));
    frame->setSize(QSizeF(picW, picH));
    frame->setBackground(ColorRole::Transparent, 0.0);
    frame->setCustomBorder(tintColor(m_dark, 0.16, 0.12), 1.0);

    if (!m_pictureImage.isNull()) {
        auto* dims = new Label(m_body);
        dims->setText(QStringLiteral("%1 \u00D7 %2").arg(m_pictureImage.width()).arg(m_pictureImage.height()));
        dims->setFontSize(11);
        dims->setFontWeight(QFont::Medium);
        dims->setCustomColor(fg2);
        dims->setTextAlign(TextAlign::Center);
        dims->setFixedWidth(w - 24.0);
        dims->setPosition(QPointF(12.0, imgY + picH + 7.0));
    }
}

void DesktopSheetHost::buildCustomizeContent() {
    const QColor fg = sheetFg(m_dark);
    const QColor fg2 = sheetFg2(m_dark);
    const QColor accent = resolveColor(ColorRole::Accent);
    const qreal w = m_sheetW;
    const qreal h = m_sheetH;
    const qreal topH = m_customizeExtraColors ? 210.0 : 178.0;
    const qreal footH = 46.0;

    // 86x86 preview icon + badge
    auto* previewHost = new QQuickItem(m_body);
    previewHost->setPosition(QPointF(std::round((w - 86.0) * 0.5), 14.0));
    previewHost->setSize(QSizeF(86.0, 86.0));
    auto* previewImg = new ImageView(previewHost);
    previewImg->setPosition(QPointF(0.0, 0.0));
    previewImg->setSize(QSizeF(86.0, 86.0));
    previewImg->setFit(ImageFit::Contain);
    const QImage pImg = m_cb.renderFolderPreview
        ? m_cb.renderFolderPreview(m_customizeColor, m_customizeGlyph, 172)
        : renderFolderIcon(m_customizeColor, 172);
    previewImg->setImage(pImg);
    attachFolderBadgeOverlay(previewHost, m_customizeColor, m_customizeGlyph, 86.0, 36.0, 34.0);

    auto* nameLbl = new Label(m_body);
    nameLbl->setText(m_customizeLabel);
    nameLbl->setFontSize(13);
    nameLbl->setFontWeight(QFont::Medium);
    nameLbl->setCustomColor(fg);
    nameLbl->setTextAlign(TextAlign::Center);
    nameLbl->setElide(TextElide::Middle);
    nameLbl->setFixedWidth(w - 32.0);
    nameLbl->setPosition(QPointF(16.0, 102.0));

    auto updateHoverText = [this](const QString& label) {
        m_customizeHoverLabel = label;
        if (auto* l = m_customizeHoverLbl.data()) {
            if (!m_customizeHoverLabel.isEmpty()) {
                l->setText(m_customizeHoverLabel);
            } else if (const auto* sw = findFolderSwatch(m_customizeColor)) {
                l->setText(QString::fromLatin1(sw->label));
            } else {
                l->setText(QString());
            }
        }
    };

    // Primary color row (No Color + 7 swatches + More Colors +)
    auto* colorBar = new FlexItem(FlexDirection::Row, m_body);
    colorBar->setAlign(FlexAlign::Center);
    colorBar->setSpacing(6.0);
    auto makeColorDot = [this, updateHoverText](const FolderSwatch& sw, qreal sz, qreal icSz) {
        const QString swName = QString::fromLatin1(sw.name);
        const QString swLabel = QString::fromLatin1(sw.label);
        const bool active = (m_customizeColor == swName);
        auto* dot = new FlexItem(FlexDirection::Row);
        setBoxSize(dot, sz, sz);
        dot->setCustomBackground(QColor(QString::fromLatin1(sw.hex)), sz * 0.5);
        dot->setCustomBorder(active ? QColor(255, 255, 255, 224) : QColor(0, 0, 0, 56), active ? 1.5 : 1.0);
        auto* ic = new Icon(dot);
        ic->setIcon(active ? IconId::Check : IconId::Plus);
        ic->setSize(icSz);
        ic->setCustomColor(QColor(255, 255, 255));
        ic->setPosition(QPointF((sz - icSz) * 0.5, (sz - icSz) * 0.5));
        ic->setVisible(active);
        auto* hit = new InteractiveArea(dot);
        hit->setPosition(QPointF(0.0, 0.0));
        hit->setSize(QSizeF(sz, sz));
        hit->setCursor(Qt::PointingHandCursor);
        QPointer<FlexItem> safeDot(dot);
        QPointer<Icon> safeIc(ic);
        hit->onHoverChanged = [safeDot, safeIc, active, swLabel, updateHoverText](bool hov) {
            updateHoverText(hov ? swLabel : QString());
            if (auto* d = safeDot.data()) {
                d->setCustomBorder((active || hov) ? QColor(255, 255, 255, 224) : QColor(0, 0, 0, 56),
                                   (active || hov) ? 1.5 : 1.0);
            }
            if (auto* i = safeIc.data()) i->setVisible(active || hov);
        };
        hit->onClick = [this, swName]() {
            const QString next = (m_customizeColor == swName) ? QStringLiteral("none") : swName;
            if (m_cb.onSetFolderColor) m_cb.onSetFolderColor(m_customizePaths, next);
            m_customizeColor = (next == QLatin1StringView("none")) ? QString() : next;
            rebuildContent();
        };
        return dot;
    };

    // Clear color circle
    {
        auto* clr = new FlexItem(FlexDirection::Row);
        setBoxSize(clr, 25.0, 25.0);
        clr->setCustomBackground(QColor(0, 0, 0, 0), 12.5);
        auto* ic = new Icon(clr);
        ic->setIcon(IconId::XCircle);
        ic->setSize(16.0);
        ic->setCustomColor(m_customizeColor.isEmpty() ? fg2 : fg);
        ic->setPosition(QPointF(4.5, 4.5));
        auto* hit = new InteractiveArea(clr);
        hit->setPosition(QPointF(0.0, 0.0));
        hit->setSize(QSizeF(25.0, 25.0));
        hit->setCursor(Qt::PointingHandCursor);
        QPointer<FlexItem> safeClr(clr);
        hit->onHoverChanged = [this, safeClr, updateHoverText](bool hov) {
            updateHoverText(hov ? QStringLiteral("No Color") : QString());
            if (auto* c = safeClr.data()) {
                c->setCustomBackground(hov ? tintColor(m_dark, 0.16, 0.10) : QColor(0, 0, 0, 0), 12.5);
            }
        };
        hit->onClick = [this]() {
            if (m_cb.onSetFolderColor) m_cb.onSetFolderColor(m_customizePaths, QStringLiteral("none"));
            m_customizeColor.clear();
            rebuildContent();
        };
        colorBar->addChild(clr, 0.0);
    }
    for (const auto& sw : primaryFolderSwatches()) {
        colorBar->addChild(makeColorDot(sw, 25.0, 13.0), 0.0);
    }
    {
        auto* plusBtn = new FlexItem(FlexDirection::Row);
        setBoxSize(plusBtn, 25.0, 25.0);
        plusBtn->setCustomBackground(
            m_customizeExtraColors ? tintColor(m_dark, 0.28, 0.18) : tintColor(m_dark, 0.14, 0.08), 12.5);
        plusBtn->setCustomBorder(tintColor(m_dark, 0.20, 0.12), 1.0);
        auto* ic = new Icon(plusBtn);
        ic->setIcon(IconId::Plus);
        ic->setSize(13.0);
        ic->setCustomColor(fg);
        ic->setPosition(QPointF(6.0, 6.0));
        auto* hit = new InteractiveArea(plusBtn);
        hit->setPosition(QPointF(0.0, 0.0));
        hit->setSize(QSizeF(25.0, 25.0));
        hit->setCursor(Qt::PointingHandCursor);
        hit->onHoverChanged = [updateHoverText](bool hov) {
            updateHoverText(hov ? QStringLiteral("More Colors") : QString());
        };
        hit->onClick = [this]() {
            m_customizeExtraColors = !m_customizeExtraColors;
            rebuildContent();
        };
        colorBar->addChild(plusBtn, 0.0);
    }
    colorBar->relayout(true);
    colorBar->setPosition(QPointF(std::round((w - colorBar->implicitWidth()) * 0.5), 128.0));

    if (m_customizeExtraColors) {
        auto* extraBar = new FlexItem(FlexDirection::Row, m_body);
        extraBar->setAlign(FlexAlign::Center);
        extraBar->setSpacing(8.0);
        for (const auto& sw : extraFolderSwatches()) {
            extraBar->addChild(makeColorDot(sw, 24.0, 12.0), 0.0);
        }
        extraBar->relayout(true);
        extraBar->setPosition(QPointF(std::round((w - extraBar->implicitWidth()) * 0.5), 159.0));
    }

    auto* hoverLbl = new Label(m_body);
    hoverLbl->setFontSize(11);
    hoverLbl->setFontWeight(QFont::Medium);
    hoverLbl->setCustomColor(fg2);
    hoverLbl->setTextAlign(TextAlign::Center);
    hoverLbl->setFixedWidth(w - 32.0);
    hoverLbl->setPosition(QPointF(16.0, m_customizeExtraColors ? 189.0 : 158.0));
    if (const auto* sw = findFolderSwatch(m_customizeColor)) {
        hoverLbl->setText(QString::fromLatin1(sw->label));
    }
    m_customizeHoverLbl = hoverLbl;

    auto* topDiv = new FlexItem(FlexDirection::Row, m_body);
    topDiv->setPosition(QPointF(12.0, topH));
    topDiv->setSize(QSizeF(w - 24.0, 1.0));
    topDiv->setCustomBackground(tintColor(m_dark, 0.14, 0.10), 0.0);

    // Scrollable 6-column badge grid
    const qreal scrollY = topH + 6.0;
    const qreal scrollH = std::max<qreal>(40.0, h - scrollY - footH - 4.0);
    const qreal scrollW = w - 24.0;
    auto* scroll = new ScrollView(m_body);
    scroll->setPosition(QPointF(12.0, scrollY));
    scroll->setSize(QSizeF(scrollW, scrollH));
    scroll->setContentPadding(4.0, 0.0);
    scroll->setContentSpacing(10.0);

    const auto& sections = m_customizeEmojiMode ? emojiSections() : symbolSections();
    const qreal cellW = std::floor((scrollW - 8.0) / 6.0);
    const qreal cellH = 38.0;

    for (const auto& sec : sections) {
        auto* secCol = new FlexItem(FlexDirection::Column);
        secCol->setSpacing(4.0);
        secCol->setFixedWidth(scrollW - 8.0);

        auto* secTitle = new Label();
        secTitle->setText(QString::fromLatin1(sec.title));
        secTitle->setFontSize(11);
        secTitle->setFontWeight(QFont::DemiBold);
        secTitle->setCustomColor(fg2);
        secCol->addChild(secTitle, 0.0);

        auto* rowPtr = static_cast<FlexItem*>(nullptr);
        for (std::size_t idx = 0; idx < sec.items.size(); ++idx) {
            if (idx % 6 == 0) {
                rowPtr = new FlexItem(FlexDirection::Row);
                rowPtr->setFixedWidth(scrollW - 8.0);
                secCol->addChild(rowPtr, 0.0);
            }
            const QString val = QString::fromUtf8(sec.items[idx]);
            const QString fullKey = (m_customizeEmojiMode ? QStringLiteral("emoji:") : QStringLiteral("sym:")) + val;
            const bool selected = (m_customizeGlyph == fullKey);

            auto* cell = new FlexItem(FlexDirection::Row);
            setBoxSize(cell, cellW, cellH);
            cell->setAlign(FlexAlign::Center);
            cell->setJustify(FlexJustify::Center);

            auto* cellBg = new FlexItem(FlexDirection::Row, cell);
            cellBg->setPosition(QPointF(2.0, 2.0));
            cellBg->setSize(QSizeF(cellW - 4.0, cellH - 4.0));
            QColor selFill = accent;
            selFill.setAlphaF(0.34);
            cellBg->setCustomBackground(selected ? selFill : QColor(0, 0, 0, 0), 8.0);
            if (selected) {
                cellBg->setCustomBorder(accent, 1.5);
            }

            if (m_customizeEmojiMode) {
                auto* elbl = new Label(cell);
                elbl->setText(val);
                elbl->setFontSize(21);
                elbl->setTextAlign(TextAlign::Center);
                elbl->setFixedWidth(cellW);
                elbl->setPosition(QPointF(0.0, (cellH - 26.0) * 0.5));
            } else {
                auto* ic = new Icon(cell);
                ic->setIcon(mapSymbolToIconId(val));
                ic->setSize(21.0);
                ic->setCustomColor(selected ? QColor(255, 255, 255) : tintColor(m_dark, 0.80, 0.72));
                ic->setPosition(QPointF((cellW - 21.0) * 0.5, (cellH - 21.0) * 0.5));
            }

            auto* hit = new InteractiveArea(cell);
            hit->setPosition(QPointF(0.0, 0.0));
            hit->setSize(QSizeF(cellW, cellH));
            hit->setCursor(Qt::PointingHandCursor);
            QPointer<FlexItem> safeBg(cellBg);
            hit->onHoverChanged = [this, safeBg, selected](bool hov) {
                if (selected) return;
                if (auto* b = safeBg.data()) {
                    b->setCustomBackground(hov ? tintColor(m_dark, 0.14, 0.08) : QColor(0, 0, 0, 0), 8.0);
                }
            };
            hit->onClick = [this, fullKey]() {
                const QString next = (m_customizeGlyph == fullKey) ? QString() : fullKey;
                if (m_cb.onSetFolderGlyph) m_cb.onSetFolderGlyph(m_customizePaths, next);
                m_customizeGlyph = next;
                rebuildContent();
            };
            rowPtr->addChild(cell, 0.0);
        }
        scroll->content()->addChild(secCol, 0.0);
    }
    scroll->syncContentGeometry();

    // Footer divider & Clear / Emoji-Symbols buttons
    auto* footDiv = new FlexItem(FlexDirection::Row, m_body);
    footDiv->setPosition(QPointF(12.0, h - footH));
    footDiv->setSize(QSizeF(w - 24.0, 1.0));
    footDiv->setCustomBackground(tintColor(m_dark, 0.14, 0.10), 0.0);

    const qreal btnW = std::floor((w - 24.0 - 8.0) * 0.5);
    const bool hasCustom = !m_customizeColor.isEmpty() || !m_customizeGlyph.isEmpty();

    auto makeFootBtn = [this, btnW](const QString& label, IconId icId, bool enabled, std::function<void()> onClick) {
        auto* btn = new FlexItem(FlexDirection::Row);
        setBoxSize(btn, btnW, 30.0);
        btn->setAlign(FlexAlign::Center);
        btn->setJustify(FlexJustify::Center);
        btn->setSpacing(6.0);
        btn->setCustomBackground(tintColor(m_dark, enabled ? 0.12 : 0.10, enabled ? 0.07 : 0.06), 8.0);
        if (icId != IconId::None) {
            auto* ic = new Icon();
            ic->setIcon(icId);
            ic->setSize(14.0);
            ic->setCustomColor(enabled ? sheetFg(m_dark) : sheetFg2(m_dark));
            btn->addChild(ic, 0.0);
        }
        auto* lbl = new Label();
        lbl->setText(label);
        lbl->setFontSize(13);
        lbl->setFontWeight(QFont::Medium);
        lbl->setCustomColor(enabled ? sheetFg(m_dark) : sheetFg2(m_dark));
        btn->addChild(lbl, 0.0);
        btn->relayout(true);

        if (enabled) {
            auto* hit = new InteractiveArea(btn);
            hit->setPosition(QPointF(0.0, 0.0));
            hit->setSize(QSizeF(btnW, 30.0));
            hit->setCursor(Qt::PointingHandCursor);
            QPointer<FlexItem> safeBtn(btn);
            hit->onHoverChanged = [this, safeBtn](bool hov) {
                if (auto* b = safeBtn.data()) {
                    b->setCustomBackground(tintColor(m_dark, hov ? 0.18 : 0.12, hov ? 0.12 : 0.07), 8.0);
                }
            };
            hit->onClick = std::move(onClick);
        }
        return btn;
    };

    auto* clrBtn = makeFootBtn(QStringLiteral("Clear"), IconId::None, hasCustom, [this]() {
        if (m_cb.onSetFolderColor) m_cb.onSetFolderColor(m_customizePaths, QStringLiteral("none"));
        if (m_cb.onSetFolderGlyph) m_cb.onSetFolderGlyph(m_customizePaths, QString());
        m_customizeColor.clear();
        m_customizeGlyph.clear();
        rebuildContent();
    });
    clrBtn->setParentItem(m_body);
    clrBtn->setPosition(QPointF(12.0, h - footH + 8.0));

    auto* modeBtn = makeFootBtn(
        m_customizeEmojiMode ? QStringLiteral("Symbols") : QStringLiteral("Emoji"),
        IconId::Sparkles,
        true,
        [this]() {
            m_customizeEmojiMode = !m_customizeEmojiMode;
            rebuildContent();
        });
    modeBtn->setParentItem(m_body);
    modeBtn->setPosition(QPointF(12.0 + btnW + 8.0, h - footH + 8.0));
}

void DesktopSheetHost::buildLinkContent() {
    const QColor fg = sheetFg(m_dark);
    const QColor fg2 = sheetFg2(m_dark);
    const QColor accent = resolveColor(ColorRole::Accent);
    const qreal w = m_sheetW;

    auto* titleLbl = new Label(m_body);
    titleLbl->setText(QStringLiteral("Add Folder to Desktop"));
    titleLbl->setFontSize(13);
    titleLbl->setFontWeight(QFont::DemiBold);
    titleLbl->setCustomColor(fg);
    titleLbl->setFixedWidth(w - 64.0);
    titleLbl->setPosition(QPointF(18.0, (kHeadH - 18.0) * 0.5));

    auto* closeBtn = makeCircleCloseButton(m_dark, [this]() { close(); });
    closeBtn->setParentItem(m_body);
    closeBtn->setPosition(QPointF(w - 36.0, (kHeadH - 24.0) * 0.5));

    const qreal bodyY = kHeadH;
    auto* desc = new Label(m_body);
    desc->setText(QStringLiteral("Shows the folder on your desktop as a link. The original stays where it is."));
    desc->setFontSize(12);
    desc->setCustomColor(fg2);
    desc->setWrap(true);
    desc->setFixedWidth(w - 36.0);
    desc->setPosition(QPointF(18.0, bodyY));

    const qreal chooseW = 84.0;
    const qreal inputW = w - 36.0 - chooseW - 8.0;
    auto* input = new TextField(m_body);
    input->setPosition(QPointF(18.0, bodyY + 40.0));
    input->setFixedWidth(inputW);
    input->setControlHeight(34.0);
    input->setRadius(11.0);
    input->setFontSize(13);
    const QString user = qEnvironmentVariable("USER", QStringLiteral("user"));
    input->setPlaceholder(QStringLiteral("/home/%1").arg(user));
    input->setText(m_linkPath);
    input->setCustomTextColor(fg);
    input->setCustomPlaceholderColor(fg2);
    input->setOnTextChanged([this](const QString& t) {
        m_linkPath = t;
        setLinkError({});
    });
    input->setOnAccepted([this]() { handleAccepted(); });
    input->setOnKeyPressed([this](int key, Qt::KeyboardModifiers) -> bool {
        if (key == Qt::Key_Escape) {
            close();
            return true;
        }
        return false;
    });
    m_linkInput = input;

    auto* chooseBtn = new FlexItem(FlexDirection::Row, m_body);
    setBoxSize(chooseBtn, chooseW, 34.0);
    chooseBtn->setPosition(QPointF(18.0 + inputW + 8.0, bodyY + 40.0));
    chooseBtn->setAlign(FlexAlign::Center);
    chooseBtn->setJustify(FlexJustify::Center);
    chooseBtn->setCustomBackground(tintColor(m_dark, 0.16, 0.09), 11.0);
    auto* chLbl = new Label();
    chLbl->setText(QStringLiteral("Choose\u2026"));
    chLbl->setFontSize(13);
    chLbl->setCustomColor(fg);
    chooseBtn->addChild(chLbl, 0.0);
    chooseBtn->relayout(true);
    auto* chHit = new InteractiveArea(chooseBtn);
    chHit->setPosition(QPointF(0.0, 0.0));
    chHit->setSize(QSizeF(chooseW, 34.0));
    chHit->setCursor(Qt::PointingHandCursor);
    chHit->onClick = [this]() {
        if (m_cb.onPickFolder) m_cb.onPickFolder();
    };

    auto* errLbl = new Label(m_body);
    errLbl->setText(m_linkError);
    errLbl->setFontSize(12);
    errLbl->setCustomColor(QColor(0xFF, 0x6A, 0x5F));
    errLbl->setElide(TextElide::Right);
    errLbl->setFixedWidth(w - 36.0 - 84.0 - 10.0);
    errLbl->setPosition(QPointF(18.0, bodyY + 88.0));
    m_linkErrorLbl = errLbl;

    auto* addBtn = new FlexItem(FlexDirection::Row, m_body);
    setBoxSize(addBtn, 84.0, 34.0);
    addBtn->setPosition(QPointF(w - 18.0 - 84.0, bodyY + 84.0));
    addBtn->setAlign(FlexAlign::Center);
    addBtn->setJustify(FlexJustify::Center);
    addBtn->setCustomBackground(accent, 11.0);
    auto* addLbl = new Label();
    addLbl->setText(QStringLiteral("Add"));
    addLbl->setFontSize(13);
    addLbl->setFontWeight(QFont::DemiBold);
    addLbl->setCustomColor(QColor(255, 255, 255));
    addBtn->addChild(addLbl, 0.0);
    addBtn->relayout(true);
    auto* addHit = new InteractiveArea(addBtn);
    addHit->setPosition(QPointF(0.0, 0.0));
    addHit->setSize(QSizeF(84.0, 34.0));
    addHit->setCursor(Qt::PointingHandCursor);
    addHit->onClick = [this]() { handleAccepted(); };
}

} // namespace lerp::shell::desktop

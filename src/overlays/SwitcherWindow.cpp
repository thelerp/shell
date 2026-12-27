#include "overlays/SwitcherWindow.hpp"

#include "platform/AppCatalog.hpp"
#include "platform/EdgeVisibility.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "surfaces/DockIconRenderer.hpp"
#include "ui/ShellMotion.hpp"
#include "ui/ShellWidgets.hpp"

#include <lerp/core/TypedSettings.h>
#include <lerp/kit/LerpKit.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QEasingCurve>
#include <QFileInfo>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QResizeEvent>
#include <QScreen>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace lerp::shell {

using namespace lerp::kit;

namespace {

constexpr int kOverlayOpenMs = 200;
constexpr int kOverlayCloseMs = 120;
constexpr qreal kSwStageMinScale = 0.95;
constexpr qreal kOvStageMinScale = 0.97;

constexpr int kSwMaxVisible = 10;
constexpr int kSwMinWidth = 180;
constexpr qreal kSwPadX = 14.0;
constexpr qreal kSwPadTop = 10.0;
constexpr qreal kSwPadBottom = 12.0;
constexpr qreal kSwTileW = 92.0;
constexpr qreal kSwTileH = 96.0;
constexpr qreal kSwTileGap = Tokens::Space::Sm;
constexpr qreal kSwPillRadius = 26.0;
constexpr qreal kSwTileRadius = 17.0;
constexpr qreal kSwIconPx = 56.0;
constexpr qreal kSwTitleGap = 6.0;
constexpr qreal kSwTitleH = 18.0;
constexpr qreal kSwScreenInsetX = 160.0;
constexpr qreal kSwVerticalRatio = 0.42;

constexpr qreal kOvShelfH = 136.0;
constexpr qreal kOvThumbH = 84.0;
constexpr qreal kOvThumbRadius = 4.0;
constexpr qreal kOvThumbGap = 18.0;
constexpr qreal kOvThumbTop = 16.0;
constexpr qreal kOvThumbLabelGap = 5.0;
constexpr qreal kOvThumbLabelH = 16.0;
constexpr qreal kOvAddPeekW = 48.0;
constexpr qreal kOvAddBtnPx = 30.0;
constexpr qreal kOvAddBtnIconPx = 15.0;
constexpr qreal kOvMiniInset = 2.0;

constexpr qreal kOvSpreadMarginX = 48.0;
constexpr qreal kOvSpreadMarginTop = 28.0;
constexpr qreal kOvSpreadMarginBottom = 72.0;
constexpr qreal kOvCardGap = Tokens::Space::Xl;
constexpr qreal kOvCardRadius = Tokens::Radius::Xl;
constexpr qreal kOvCardTitleBarH = 34.0;
constexpr qreal kOvCardMinW = 240.0;
constexpr qreal kOvCardMinH = 156.0;
constexpr qreal kOvCardMaxW = 520.0;
constexpr qreal kOvCardMaxH = 340.0;
constexpr qreal kOvCardMiniIconPx = 18.0;
constexpr qreal kOvCardClosePx = 22.0;

ImageView* makeIconView(QQuickItem* parent, const QImage& img, qreal z) {
    auto* iv = new ImageView(parent);
    iv->setFit(ImageFit::Contain);
    iv->setImage(img);
    iv->setZ(z);
    return iv;
}

QString tailSegment(const QString& s) {
    const qsizetype dot = s.lastIndexOf(u'.');
    return (dot >= 0 && dot + 1 < s.size()) ? s.mid(dot + 1) : s;
}

const InstalledApp* matchInstalledApp(const AppCatalog* catalog, const WindowState& win) {
    return catalog ? catalog->findForWindow(win.appClass, win.initialClass) : nullptr;
}

QString formatClassName(const WindowState& win, const InstalledApp* app) {
    if (app && !app->name.trimmed().isEmpty()) return app->name.trimmed();
    QString raw = !win.appClass.trimmed().isEmpty() ? win.appClass.trimmed() : win.initialClass.trimmed();
    if (raw.isEmpty()) return QStringLiteral("Application");
    if (const QString tail = tailSegment(raw).trimmed(); !tail.isEmpty()) raw = tail;
    if (raw == raw.toLower() && !raw.isEmpty()) raw[0] = raw[0].toUpper();
    return raw;
}

QString formatWindowTitle(const WindowState& win, const InstalledApp* app) {
    const QString t = win.title.trimmed();
    return t.isEmpty() ? formatClassName(win, app) : t;
}

QImage resolveWindowIcon(const WindowState& win, const InstalledApp* app, qreal logicalPx, qreal dpr,
                         IconCache* iconCache) {
    const int physPx = std::clamp(static_cast<int>(std::lround(logicalPx * std::max<qreal>(1.0, dpr))), 24, 256);
    const QString primaryClass = !win.appClass.isEmpty() ? win.appClass : win.initialClass;
    QImage img = resolveAppIcon(app ? app->icon : QString(), primaryClass, physPx, iconCache);
    if (img.isNull() && !win.initialClass.isEmpty() && win.initialClass != primaryClass) {
        img = resolveAppIcon(QString(), win.initialClass, physPx, iconCache);
    }
    return img.isNull() ? renderMonogramFallback(formatClassName(win, app), physPx) : img;
}

QString windowWorkspaceKey(const WindowState& w) {
    if (!w.workspaceAddress.isEmpty()) return w.workspaceAddress;
    if (w.workspaceId >= 0) return QStringLiteral("id:") + QString::number(w.workspaceId);
    return w.workspaceName;
}

QVector<WindowState> collectOrderedWindows(const HyprClient* hypr, const QString& filterWorkspaceKey = {}) {
    QVector<WindowState> out;
    if (!hypr) return out;
    const QVector<WindowState>& all = hypr->windows();
    const QString activeAddr = hypr->activeWindow().address;
    out.reserve(all.size());
    for (const WindowState& w : all) {
        if (w.address.isEmpty()) continue;
        if (!filterWorkspaceKey.isEmpty() && windowWorkspaceKey(w) != filterWorkspaceKey) continue;
        out.push_back(w);
    }
    // Order by active window first, then compositor MRU focusHistoryId ascending.
    std::stable_sort(out.begin(), out.end(), [&](const WindowState& a, const WindowState& b) {
        const bool aAct = !activeAddr.isEmpty() && a.address == activeAddr;
        const bool bAct = !activeAddr.isEmpty() && b.address == activeAddr;
        if (aAct != bAct) return aAct;
        const bool aHasMru = a.focusHistoryId >= 0;
        const bool bHasMru = b.focusHistoryId >= 0;
        if (aHasMru != bHasMru) return aHasMru;
        if (aHasMru) return a.focusHistoryId < b.focusHistoryId;
        return false;
    });
    return out;
}

QRectF monitorLogicalBounds(const HyprClient* hypr, const QString& monName, const QScreen* fallbackScreen) {
    return edge_vis::monitorLogicalBounds(hypr, monName, fallbackScreen);
}

QRectF computeNormalizedMiniRect(const WindowState& win,
                                 const QRectF& monBounds,
                                 int fallbackIndex,
                                 int fallbackTotal) {
    if (win.width > 0 && win.height > 0 && monBounds.width() > 1.0 && monBounds.height() > 1.0) {
        const qreal rx = std::clamp((static_cast<qreal>(win.x) - monBounds.x()) / monBounds.width(), 0.0, 0.88);
        const qreal ry = std::clamp((static_cast<qreal>(win.y) - monBounds.y()) / monBounds.height(), 0.0, 0.86);
        const qreal rw = std::clamp(static_cast<qreal>(win.width) / monBounds.width(), 0.12, 1.0 - rx);
        const qreal rh = std::clamp(static_cast<qreal>(win.height) / monBounds.height(), 0.14, 1.0 - ry);
        return QRectF(rx, ry, rw, rh);
    }
    const int n = std::max(1, fallbackTotal);
    const qreal slotW = 1.0 / static_cast<qreal>(n);
    return QRectF(static_cast<qreal>(fallbackIndex) * slotW + 0.03,
                  0.06,
                  std::max<qreal>(0.14, slotW - 0.06),
                  0.88);
}

} // namespace

SwitcherWindow::SwitcherWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, true, parent) {
    m_transition->setOpenTiming(kOverlayOpenMs, QEasingCurve::OutExpo);
    m_transition->setCloseTiming(kOverlayCloseMs, QEasingCurve::OutCubic);
    m_transition->onStep = [this](qreal t, bool /*closing*/) {
        applyStageProgress(t);
    };
}

SwitcherWindow::~SwitcherWindow() {
    m_transition->stop();
    m_glass.deactivate();
    closeDismissLayer();
}

void SwitcherWindow::ensureBuilt() {
    if (m_built) return;
    m_built = true;

    m_stage = new QQuickItem(contentItem());
    m_stage->setTransformOrigin(QQuickItem::Center);

    m_glass.attach(m_stage, QRectF(0.0, 0.0, static_cast<qreal>(kSwMinWidth), 120.0),
                   kSwPillRadius, QStringLiteral("liquid"));
    m_glass.deactivate();

    m_titleLabel = ui::makeLabel(m_stage, QString(), Tokens::Type::Label, QFont::Medium,
                                 0.0, 0.0, 100.0, kSwTitleH, TextAlign::Center, TextElide::Right);
    m_titleLabel->setZ(3.0);

    bindAppearanceSignals();
}

void SwitcherWindow::onAppearanceChanged() {
    if (!m_open) return;
    m_pal = currentPalette();
    syncSurfaceAndLayout();
    syncSelectionVisuals();
}

void SwitcherWindow::onBeforeClose() {
    closeOverlay();
}

void SwitcherWindow::onFinishClose() {
    finishClose();
}

void SwitcherWindow::applyStageProgress(qreal t) {
    if (!m_stage) return;
    const qreal c = motion::clamp01(t);
    m_stage->setOpacity(c);
    m_stage->setScale(motion::lerpVal(kSwStageMinScale, 1.0, c));
    update();
}

void SwitcherWindow::clearTiles() {
    for (TileView& tile : m_tiles) disposeQuickItem(tile.hit);
    m_tiles.clear();
}

void SwitcherWindow::rebuildTiles() {
    clearTiles();
    const int total = static_cast<int>(m_windows.size());
    if (total <= 0) return;

    const int visibleCount = std::min(total, kSwMaxVisible);
    const qreal dpr = m_screen ? m_screen->devicePixelRatio() : displayDpr();
    m_tiles.reserve(static_cast<std::size_t>(visibleCount));

    for (int slot = 0; slot < visibleCount; ++slot) {
        const WindowState& win = m_windows[m_scrollStart + slot];
        const InstalledApp* app = matchInstalledApp(m_ctx.apps, win);

        TileView tile;
        tile.hit = ui::makeHit(m_stage, 0.0, 0.0, m_tileW, kSwTileH, 2.0);
        tile.pill = ui::makeFlex(tile.hit, 0.0, 0.0, m_tileW, kSwTileH, CornerCurve::Continuous);
        tile.pill->setZ(0.0);
        tile.icon = makeIconView(tile.hit, resolveWindowIcon(win, app, kSwIconPx, dpr, m_ctx.iconCache), 1.0);
        tile.caption = ui::makeLabel(tile.hit, formatClassName(win, app), Tokens::Type::Caption, QFont::Medium,
                                     4.0, 73.0, m_tileW - 8.0, 16.0, TextAlign::Center, TextElide::Right);
        tile.caption->setZ(1.0);

        tile.hit->onHoverChanged = [this, slot](bool hov) {
            if (slot >= 0 && static_cast<std::size_t>(slot) < m_tiles.size()) {
                m_tiles[static_cast<std::size_t>(slot)].hovered = hov;
                syncSelectionVisuals();
            }
        };
        tile.hit->onClick = [this, slot]() {
            const int target = m_scrollStart + slot;
            if (target >= 0 && target < static_cast<int>(m_windows.size())) {
                m_selected = target;
                commitSelection();
            }
        };
        m_tiles.push_back(tile);
    }
}

void SwitcherWindow::openOrStep(QScreen* screen, int delta) {
    ensureBuilt();
    if (m_open) {
        stepSelection(delta);
        return;
    }

    m_windows = collectOrderedWindows(m_ctx.hypr);
    if (m_windows.isEmpty()) return;

    m_screen = resolveTargetScreen(screen);
    m_pal = currentPalette();

    const int n = static_cast<int>(m_windows.size());
    const int step = (delta == 0) ? 1 : delta;
    m_selected = (n > 1) ? (((step % n) + n) % n) : 0;
    m_scrollStart = (m_selected >= kSwMaxVisible) ? (m_selected - kSwMaxVisible + 1) : 0;

    const int visibleCount = std::min(n, kSwMaxVisible);
    const qreal screenW = m_screen ? static_cast<qreal>(m_screen->size().width()) : 1920.0;
    const qreal screenH = m_screen ? static_cast<qreal>(m_screen->size().height()) : 1080.0;
    const qreal maxPillW = std::max<qreal>(static_cast<qreal>(kSwMinWidth), screenW - kSwScreenInsetX);
    const qreal gapSum = static_cast<qreal>(std::max(0, visibleCount - 1)) * kSwTileGap;
    m_tileW = (static_cast<qreal>(visibleCount) * kSwTileW + gapSum + 2.0 * kSwPadX > maxPillW)
        ? std::max<qreal>(64.0, std::floor((maxPillW - 2.0 * kSwPadX - gapSum) / static_cast<qreal>(visibleCount)))
        : kSwTileW;

    const int winW = std::max(kSwMinWidth,
                              static_cast<int>(std::ceil(static_cast<qreal>(visibleCount) * m_tileW + gapSum + 2.0 * kSwPadX)));
    const int winH = static_cast<int>(std::ceil(kSwPadTop + kSwTileH + kSwTitleGap + kSwTitleH + kSwPadBottom));
    const int topMargin = std::max(0, static_cast<int>(std::lround(screenH * kSwVerticalRatio - static_cast<qreal>(winH) * 0.5)));

    rebuildTiles();
    if (m_screen) setScreen(m_screen);
    openDismissLayer(m_screen, QStringLiteral("lerp-switcher-dismiss"));

    resize(winW, winH);
    LayerSurfaceConfig cfg;
    cfg.layer = LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = QStringLiteral("lerp-switcher");
    cfg.screenName = m_screen ? m_screen->name() : QString();
    cfg.anchorTop = true;
    cfg.anchorBottom = false;
    cfg.anchorLeft = false;
    cfg.anchorRight = false;
    cfg.marginTop = topMargin;
    cfg.exclusiveZone = -1;
    cfg.keyboard = LayerSurfaceConfig::KeyboardMode::Exclusive;
    cfg.explicitSize = QSize(winW, winH);
    setLayerConfig(cfg);

    m_open = true;
    syncSurfaceAndLayout();
    syncSelectionVisuals();
    m_transition->open(isReduceMotion(), true);
    show();
    requestActivate();
}

void SwitcherWindow::stepSelection(int delta) {
    const int n = static_cast<int>(m_windows.size());
    if (n <= 0) {
        closeOverlay();
        return;
    }

    const int prevScroll = m_scrollStart;
    m_selected = (((m_selected + delta) % n) + n) % n;
    const int visibleCount = std::min(n, kSwMaxVisible);
    if (m_selected < m_scrollStart) m_scrollStart = m_selected;
    else if (m_selected >= m_scrollStart + visibleCount) m_scrollStart = m_selected - visibleCount + 1;

    if (m_scrollStart != prevScroll) {
        rebuildTiles();
        syncSurfaceAndLayout();
    }
    syncSelectionVisuals();
}

void SwitcherWindow::syncSurfaceAndLayout() {
    const qreal w = static_cast<qreal>(width());
    const qreal h = static_cast<qreal>(height());
    ui::place(m_stage, 0.0, 0.0, w, h);

    m_glass.setGeometry(QRectF(0.0, 0.0, w, h), kSwPillRadius);
    m_glass.sync(isGlassEnabled(), isReduceTransparency(), m_pal);

    const int count = static_cast<int>(m_tiles.size());
    const qreal rowW = static_cast<qreal>(count) * m_tileW + static_cast<qreal>(std::max(0, count - 1)) * kSwTileGap;
    const qreal startX = std::max<qreal>(kSwPadX, (w - rowW) * 0.5);
    const qreal iconSz = std::min<qreal>(kSwIconPx, m_tileW - 16.0);

    for (int i = 0; i < count; ++i) {
        TileView& tile = m_tiles[static_cast<std::size_t>(i)];
        ui::place(tile.hit, startX + static_cast<qreal>(i) * (m_tileW + kSwTileGap), kSwPadTop, m_tileW, kSwTileH);
        ui::place(tile.pill, 0.0, 0.0, m_tileW, kSwTileH);
        ui::place(tile.icon, (m_tileW - iconSz) * 0.5, 11.0, iconSz, iconSz);
        ui::place(tile.caption, 4.0, 73.0, m_tileW - 8.0, 16.0);
    }
    ui::place(m_titleLabel, kSwPadX, kSwPadTop + kSwTileH + kSwTitleGap,
              std::max<qreal>(40.0, w - 2.0 * kSwPadX), kSwTitleH);
}

void SwitcherWindow::syncSelectionVisuals() {
    const QColor selFill(m_pal.accent.red(), m_pal.accent.green(), m_pal.accent.blue(), m_pal.dark ? 56 : 42);
    const QColor selRim(m_pal.accent.red(), m_pal.accent.green(), m_pal.accent.blue(), m_pal.dark ? 215 : 195);

    for (int i = 0; i < static_cast<int>(m_tiles.size()); ++i) {
        TileView& tile = m_tiles[static_cast<std::size_t>(i)];
        const bool selected = (m_scrollStart + i) == m_selected;
        tile.pill->setCustomBackground(selected ? selFill : (tile.hovered ? m_pal.hover : QColor(Qt::transparent)),
                                       kSwTileRadius);
        tile.pill->setCustomBorder(selected ? selRim : QColor(Qt::transparent),
                                   selected ? Tokens::Border::Focus : 0.0);
        tile.caption->setCustomColor(selected ? m_pal.fg : m_pal.fg2);
    }
    if (m_titleLabel) {
        m_titleLabel->setCustomColor(m_pal.fg);
        if (m_selected >= 0 && m_selected < static_cast<int>(m_windows.size())) {
            const WindowState& win = m_windows[m_selected];
            m_titleLabel->setText(formatWindowTitle(win, matchInstalledApp(m_ctx.apps, win)));
        } else {
            m_titleLabel->setText(QString());
        }
    }
}

void SwitcherWindow::commitSelection() {
    const QString addr = (m_selected >= 0 && m_selected < static_cast<int>(m_windows.size()))
        ? m_windows[m_selected].address
        : QString();
    closeOverlay();
    if (!addr.isEmpty() && m_ctx.hypr) {
        m_ctx.hypr->focusWindow(addr);
    }
}

void SwitcherWindow::closeOverlay() {
    if (!m_open) return;
    m_open = false;
    closeDismissLayer();
    if (!isVisible()) {
        finishClose();
        return;
    }
    m_transition->close(isReduceMotion());
}

void SwitcherWindow::finishClose() {
    m_glass.deactivate();
    closeDismissLayer();
    if (isVisible()) {
        hideAndTrim();
    }
    emit closed();
}

void SwitcherWindow::keyPressEvent(QKeyEvent* ev) {
    if (!ev || !m_open) {
        OverlayWindowBase::keyPressEvent(ev);
        return;
    }
    const int k = ev->key();
    if (k == Qt::Key_Tab || k == Qt::Key_Right) { stepSelection(1); ev->accept(); return; }
    if (k == Qt::Key_Backtab || k == Qt::Key_Left) { stepSelection(-1); ev->accept(); return; }
    if (k == Qt::Key_Return || k == Qt::Key_Enter || k == Qt::Key_Space) { commitSelection(); ev->accept(); return; }
    OverlayWindowBase::keyPressEvent(ev);
}

void SwitcherWindow::keyReleaseEvent(QKeyEvent* ev) {
    if (ev && m_open && !ev->isAutoRepeat() && ev->key() == Qt::Key_Alt) {
        commitSelection();
        ev->accept();
        return;
    }
    OverlayWindowBase::keyReleaseEvent(ev);
}

void SwitcherWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    if (m_built && m_open) syncSurfaceAndLayout();
}

OverviewWindow::OverviewWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, false, parent) {
    m_transition->setOpenTiming(kOverlayOpenMs, QEasingCurve::OutExpo);
    m_transition->setCloseTiming(kOverlayCloseMs, QEasingCurve::OutCubic);
    m_transition->onStep = [this](qreal t, bool /*closing*/) {
        applyStageProgress(t);
    };
}

OverviewWindow::~OverviewWindow() {
    m_transition->stop();
    ThumbnailPool::instance().cancelFor(this);
}

void OverviewWindow::ensureBuilt() {
    if (m_built) return;
    m_built = true;

    m_stage = new QQuickItem(contentItem());
    m_stage->setTransformOrigin(QQuickItem::Center);

    m_scrim = ui::makeFlex(m_stage, 0.0, 0.0, 0.0, 0.0, CornerCurve::Continuous);
    m_scrim->setZ(0.0);

    m_bgWall = new ImageView(m_stage);
    m_bgWall->setFit(ImageFit::Cover);
    m_bgWall->setZ(0.5);
    m_bgWall->setVisible(false);

    m_bgDismiss = new InteractiveItem(m_stage);
    m_bgDismiss->setZ(1.0);
    m_bgDismiss->onClick = [this]() { closeOverlay(); };

    m_topShelf = ui::makeFlex(m_stage, 0.0, 0.0, 0.0, kOvShelfH, CornerCurve::Continuous);
    m_topShelf->setZ(2.0);
    m_shelfHairline = ui::makeFlex(m_stage, 0.0, kOvShelfH - 1.0, 0.0, 1.0, CornerCurve::Continuous);
    m_shelfHairline->setZ(2.5);

    m_addWsHit = ui::makeHit(m_stage, 0.0, kOvThumbTop, kOvAddPeekW, kOvThumbH, 4.0);
    m_addWsPeekCard = ui::makeFlex(m_addWsHit, 0.0, 0.0, kOvAddPeekW + 6.0, kOvThumbH, CornerCurve::Continuous);
    m_addWsPeekCard->setZ(0.0);
    m_addWsPeekCard->setClip(true);
    m_addWsPeekWall = new ImageView(m_addWsPeekCard);
    m_addWsPeekWall->setFit(ImageFit::Cover);
    m_addWsPeekWall->setRadius(kOvThumbRadius);
    m_addWsPeekWall->setOpacity(0.85);
    m_addWsPeekWall->setZ(0.5);
    m_addWsPeekWall->setVisible(false);
    m_addWsBg = ui::makeFlex(m_addWsHit, 0.0, 0.0, kOvAddBtnPx, kOvAddBtnPx, CornerCurve::Circular);
    m_addWsBg->setZ(2.0);
    m_addWsIcon = new Icon(m_addWsHit);
    m_addWsIcon->setIcon(IconId::Plus);
    m_addWsIcon->setSize(kOvAddBtnIconPx);
    m_addWsIcon->setStrokeWidth(2.2);
    m_addWsIcon->setCustomColor(lerp::kit::Theme::readableOn(m_pal.accent));
    m_addWsIcon->setZ(3.0);

    m_addWsHit->onHoverChanged = [this](bool hov) {
        m_addWsHovered = hov;
        syncCardVisuals();
    };
    m_addWsHit->onClick = [this]() {
        switchWorkspaceAndClose(m_highestWorkspaceId + 1);
    };

    m_emptyLabel = ui::makeLabel(m_stage, QStringLiteral("No Open Windows"), Tokens::Type::Body, QFont::Medium,
                                 0.0, 0.0, 200.0, 24.0, TextAlign::Center, TextElide::Right);
    m_emptyLabel->setZ(2.0);
    m_emptyLabel->setVisible(false);

    bindAppearanceSignals();
    if (m_ctx.settings) {
        m_ctx.settings->bar().wallpaperPath.observe(this, [this]() {
            refreshWallpaperThumb();
            if (m_open) applyWallpaperThumbToCards();
        });
    }
    if (m_ctx.hypr) {
        connect(m_ctx.hypr, &HyprClient::windowsChanged, this, [this]() { if (m_open) refreshTitlesOrRebuild(); });
        connect(m_ctx.hypr, &HyprClient::monitorsChanged, this, [this]() { if (m_open) rebuildContent(); });
    }
}

void OverviewWindow::onAppearanceChanged() {
    if (!m_open) return;
    m_pal = currentPalette();
    refreshWallpaperThumb();
    layoutAll();
    syncCardVisuals();
}

void OverviewWindow::onBeforeClose() {
    closeOverlay();
}

void OverviewWindow::onFinishClose() {
    finishClose();
}

void OverviewWindow::applyStageProgress(qreal t) {
    if (!m_stage) return;
    const qreal c = motion::clamp01(t);
    m_stage->setOpacity(c);
    m_stage->setScale(motion::lerpVal(kOvStageMinScale, 1.0, c));
    update();
}

void OverviewWindow::clearCards() {
    for (WorkspaceCard& ws : m_wsCards) disposeQuickItem(ws.hit);
    m_wsCards.clear();
    for (WindowCard& card : m_winCards) disposeQuickItem(card.hit);
    m_winCards.clear();
}

void OverviewWindow::refreshWallpaperThumb() {
    const QString path = policy::resolveCurrentWallpaperPath(m_ctx);

    if (path.isEmpty()) {
        m_wallpaperPath.clear();
        m_wallpaperThumb = QImage();
        m_wallpaperFull = QImage();
        return;
    }
    if (path == m_wallpaperPath && !m_wallpaperThumb.isNull() && !m_wallpaperFull.isNull()) return;

    m_wallpaperPath = path;
    m_wallpaperThumb = QImage();
    m_wallpaperFull = QImage();

    const qreal dpr = m_screen ? std::max<qreal>(1.0, m_screen->devicePixelRatio()) : displayDpr();
    const int thumbDim = std::clamp(static_cast<int>(std::lround(248.0 * dpr)), 240, 480);
    const int screenPhysW = m_screen
        ? static_cast<int>(std::lround(static_cast<qreal>(m_screen->size().width()) * dpr))
        : 1920;
    const int fullDim = std::clamp(screenPhysW, 960, 2560);

    auto fetchScaled = [this, &path](int dim, QImage OverviewWindow::* target) {
        QImage cached;
        if (ThumbnailPool::instance().tryGet(path, dim, cached) && !cached.isNull()) {
            this->*target = cached;
            return;
        }
        QPointer<OverviewWindow> self(this);
        ThumbnailPool::instance().request(
            this, path, dim, /*priority=*/true,
            [self, path, dim, target](const QImage& img) {
                auto* s = self.data();
                if (!s || s->m_wallpaperPath != path) return;
                QImage resolved = img.isNull() ? loadScaledImage(path, dim) : img;
                if (resolved.isNull()) return;
                s->*target = resolved;
                if (s->m_open) s->applyWallpaperThumbToCards();
            });
    };

    fetchScaled(thumbDim, &OverviewWindow::m_wallpaperThumb);
    fetchScaled(fullDim, &OverviewWindow::m_wallpaperFull);
}

void OverviewWindow::applyWallpaperThumbToCards() {
    if (m_bgWall) {
        const QImage& bg = !m_wallpaperFull.isNull() ? m_wallpaperFull : m_wallpaperThumb;
        if (!bg.isNull()) {
            m_bgWall->setImage(bg);
            m_bgWall->setVisible(true);
        }
    }
    if (m_wallpaperThumb.isNull()) return;
    for (WorkspaceCard& ws : m_wsCards) {
        if (ws.wallImage) {
            ws.wallImage->setImage(m_wallpaperThumb);
            ws.wallImage->setVisible(true);
        }
    }
    if (m_addWsPeekWall) {
        m_addWsPeekWall->setImage(m_wallpaperThumb);
        m_addWsPeekWall->setVisible(true);
    }
}

void OverviewWindow::openOn(QScreen* screen) {
    ensureBuilt();
    m_screen = resolveTargetScreen(screen);
    m_pal = currentPalette();
    refreshWallpaperThumb();

    if (m_screen) {
        setScreen(m_screen);
        resize(m_screen->size());
    }
    LayerSurfaceConfig cfg;
    cfg.layer = LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = QStringLiteral("lerp-overview");
    cfg.screenName = m_screen ? m_screen->name() : QString();
    cfg.anchorTop = true;
    cfg.anchorBottom = true;
    cfg.anchorLeft = true;
    cfg.anchorRight = true;
    cfg.exclusiveZone = -1;
    cfg.keyboard = LayerSurfaceConfig::KeyboardMode::Exclusive;
    setLayerConfig(cfg);

    m_open = true;
    m_selectedCard = -1;
    m_addWsHovered = false;
    rebuildContent();
    m_transition->open(isReduceMotion(), true);
    show();
    requestActivate();
}

void OverviewWindow::refreshTitlesOrRebuild() {
    const QVector<WindowState> next = collectOrderedWindows(m_ctx.hypr, m_activeWorkspaceKey);
    if (next.size() != m_windows.size()) {
        rebuildContent();
        return;
    }
    for (int i = 0; i < next.size(); ++i) {
        const WindowState& a = m_windows[i];
        const WindowState& b = next[i];
        if (a.address != b.address || a.appClass != b.appClass || a.width != b.width || a.height != b.height
            || a.minimized != b.minimized || windowWorkspaceKey(a) != windowWorkspaceKey(b)) {
            rebuildContent();
            return;
        }
    }
    // Only titles changed: update labels in place so hover/press state stays intact.
    m_windows = next;
    for (int i = 0; i < m_windows.size() && static_cast<std::size_t>(i) < m_winCards.size(); ++i) {
        if (m_winCards[static_cast<std::size_t>(i)].titleLabel) {
            const InstalledApp* app = matchInstalledApp(m_ctx.apps, m_windows[i]);
            m_winCards[static_cast<std::size_t>(i)].titleLabel->setText(formatWindowTitle(m_windows[i], app));
        }
    }
}

void OverviewWindow::rebuildContent() {
    clearCards();

    m_activeWorkspaceId = 1;
    m_activeWorkspaceKey = QStringLiteral("id:1");
    if (const MonitorState* mon = sys::monitorForScreen(m_ctx.hypr, m_screen ? m_screen->name() : QString())) {
        if (mon->activeWorkspaceId > 0) m_activeWorkspaceId = mon->activeWorkspaceId;
        if (!mon->activeWorkspaceAddress.isEmpty()) m_activeWorkspaceKey = mon->activeWorkspaceAddress;
        else if (mon->activeWorkspaceId >= 0) m_activeWorkspaceKey = QStringLiteral("id:") + QString::number(mon->activeWorkspaceId);
        else if (!mon->activeWorkspaceName.isEmpty()) m_activeWorkspaceKey = mon->activeWorkspaceName;
    }

    QVector<WorkspaceState> wsList = m_ctx.hypr ? m_ctx.hypr->workspaces() : QVector<WorkspaceState>{};
    if (wsList.isEmpty()) {
        WorkspaceState def;
        def.id = m_activeWorkspaceId;
        def.name = QString::number(m_activeWorkspaceId);
        wsList.push_back(std::move(def));
    }

    int highestWs = std::max(1, m_ctx.hypr ? m_ctx.hypr->highestWorkspaceId() : 1);
    highestWs = std::max(highestWs, m_activeWorkspaceId);

    std::unordered_map<QString, QVector<WindowState>> wsWindows;
    if (m_ctx.hypr) {
        for (const WindowState& w : m_ctx.hypr->windows()) {
            if (!w.address.isEmpty()) {
                if (w.workspaceId > 0) highestWs = std::max(highestWs, w.workspaceId);
                if (!w.minimized) {
                    const QString key = windowWorkspaceKey(w);
                    if (!key.isEmpty()) wsWindows[key].push_back(w);
                }
            }
        }
    }
    m_highestWorkspaceId = highestWs;

    const qreal dpr = m_screen ? std::max<qreal>(1.0, m_screen->devicePixelRatio()) : displayDpr();

    // Top spaces strip: actual compositor workspaces (supports sparse and named workspaces).
    m_wsCards.reserve(static_cast<std::size_t>(wsList.size()));
    for (const WorkspaceState& ws : wsList) {
        WorkspaceCard card;
        card.workspace = ws;
        card.hit = ui::makeHit(m_stage, 0.0, 0.0, 0.0, 0.0, 3.0);

        card.thumbBody = ui::makeFlex(card.hit, 0.0, 0.0, 0.0, 0.0, CornerCurve::Continuous);
        card.thumbBody->setZ(0.0);
        card.thumbBody->setClip(true);

        card.wallImage = new ImageView(card.thumbBody);
        card.wallImage->setFit(ImageFit::Cover);
        card.wallImage->setRadius(kOvThumbRadius);
        card.wallImage->setZ(0.5);
        if (!m_wallpaperThumb.isNull()) {
            card.wallImage->setImage(m_wallpaperThumb);
            card.wallImage->setVisible(true);
        } else {
            card.wallImage->setVisible(false);
        }

        if (auto it = wsWindows.find(ws.key()); it != wsWindows.end()) {
            const QVector<WindowState>& list = it->second;
            const int count = static_cast<int>(list.size());
            card.miniWindows.reserve(static_cast<std::size_t>(count));
            for (int i = 0; i < count; ++i) {
                const WindowState& w = list[i];
                const InstalledApp* app = matchInstalledApp(m_ctx.apps, w);
                const QRectF monBounds = monitorLogicalBounds(m_ctx.hypr, w.monitorName, m_screen);

                MiniWindowView mw;
                mw.relRect = computeNormalizedMiniRect(w, monBounds, i, count);
                mw.frame = ui::makeFlex(card.thumbBody, 0.0, 0.0, 0.0, 0.0, CornerCurve::Continuous);
                mw.frame->setZ(1.0 + static_cast<qreal>(i) * 0.01);
                mw.frame->setClip(true);
                mw.titleBar = ui::makeFlex(mw.frame, 0.0, 0.0, 0.0, 0.0, CornerCurve::Continuous);
                mw.titleBar->setZ(0.5);
                mw.icon = makeIconView(mw.frame, resolveWindowIcon(w, app, 18.0, dpr, m_ctx.iconCache), 1.0);
                card.miniWindows.push_back(mw);
            }
        }

        card.thumbRing = ui::makeFlex(card.hit, 0.0, 0.0, 0.0, 0.0, CornerCurve::Continuous);
        card.thumbRing->setZ(3.0);
        const QString wsLabel = ws.id >= 0
            ? QStringLiteral("Desktop %1").arg(ws.id)
            : (!ws.name.isEmpty() ? ws.name : QStringLiteral("Desktop"));
        card.titleLabel = ui::makeLabel(card.hit, wsLabel,
                                        Tokens::Type::Caption, QFont::Medium,
                                        0.0, 0.0, 0.0, kOvThumbLabelH, TextAlign::Center, TextElide::Right);
        card.titleLabel->setZ(1.0);

        const std::size_t idx = m_wsCards.size();
        card.hit->onHoverChanged = [this, idx](bool hov) {
            if (idx < m_wsCards.size()) {
                m_wsCards[idx].hovered = hov;
                syncCardVisuals();
            }
        };
        card.hit->onClick = [this, ws]() { switchWorkspaceTargetAndClose(ws); };
        m_wsCards.push_back(std::move(card));
    }

    // Main spread shows only windows on the active workspace (works for both numbered and named workspaces).
    m_windows = collectOrderedWindows(m_ctx.hypr, m_activeWorkspaceKey);
    m_winCards.reserve(static_cast<std::size_t>(m_windows.size()));

    for (int i = 0; i < static_cast<int>(m_windows.size()); ++i) {
        const WindowState& win = m_windows[i];
        const InstalledApp* app = matchInstalledApp(m_ctx.apps, win);
        const QString appName = formatClassName(win, app);

        WindowCard card;
        card.address = win.address;
        card.aspect = (win.width > 0 && win.height > 0)
            ? std::clamp(static_cast<qreal>(win.width) / static_cast<qreal>(win.height), 0.75, 2.0)
            : 1.6;
        card.hit = ui::makeHit(m_stage, 0.0, 0.0, 0.0, 0.0, 3.0);

        card.bg = ui::makeFlex(card.hit, 0.0, 0.0, 0.0, 0.0, CornerCurve::Continuous);
        card.bg->setZ(0.0);
        card.titleBar = ui::makeFlex(card.hit, 0.0, 0.0, 0.0, kOvCardTitleBarH, CornerCurve::Continuous);
        card.titleBar->setZ(1.0);
        card.miniIcon = makeIconView(card.hit, resolveWindowIcon(win, app, kOvCardMiniIconPx, dpr, m_ctx.iconCache), 2.0);
        card.titleLabel = ui::makeLabel(card.hit, formatWindowTitle(win, app), Tokens::Type::Label, QFont::Medium,
                                        0.0, 0.0, 0.0, 18.0, TextAlign::Start, TextElide::Right);
        card.titleLabel->setZ(2.0);

        card.closeHit = ui::makeHit(card.hit, 0.0, 0.0, kOvCardClosePx, kOvCardClosePx, 4.0);
        card.closeBg = ui::makeFlex(card.closeHit, 0.0, 0.0, kOvCardClosePx, kOvCardClosePx, CornerCurve::Circular);
        card.closeBg->setZ(0.0);
        card.closeIcon = new Icon(card.closeHit);
        card.closeIcon->setIcon(IconId::Close);
        card.closeIcon->setSize(11.0);
        card.closeIcon->setStrokeWidth(2.0);
        card.closeIcon->setZ(1.0);

        card.heroIcon = makeIconView(card.hit, resolveWindowIcon(win, app, 64.0, dpr, m_ctx.iconCache), 2.0);
        card.appLabel = ui::makeLabel(card.hit, appName, Tokens::Type::Label, QFont::Medium,
                                      0.0, 0.0, 0.0, 18.0, TextAlign::Center, TextElide::Right);
        card.appLabel->setZ(2.0);
        const QString dims = (win.width > 0 && win.height > 0)
            ? QStringLiteral("%1 × %2").arg(win.width).arg(win.height)
            : (win.minimized ? QStringLiteral("Minimized") : QString());
        card.hasDims = !dims.isEmpty();
        card.dimLabel = ui::makeLabel(card.hit, dims, Tokens::Type::Caption, QFont::Normal,
                                      0.0, 0.0, 0.0, 16.0, TextAlign::Center, TextElide::Right);
        card.dimLabel->setZ(2.0);

        const std::size_t cardIdx = static_cast<std::size_t>(i);
        const QString addr = win.address;
        card.hit->onHoverChanged = [this, cardIdx](bool hov) {
            if (cardIdx < m_winCards.size()) {
                m_winCards[cardIdx].hovered = hov;
                if (hov) m_selectedCard = static_cast<int>(cardIdx);
                syncCardVisuals();
            }
        };
        card.hit->onClick = [this, addr]() { focusWindowAndClose(addr); };
        card.closeHit->onHoverChanged = [this, cardIdx](bool hov) {
            if (cardIdx < m_winCards.size()) {
                m_winCards[cardIdx].closeHovered = hov;
                syncCardVisuals();
            }
        };
        card.closeHit->onClick = [this, addr]() {
            if (m_ctx.hypr && !addr.isEmpty()) {
                m_ctx.hypr->closeWindow(addr);
            }
        };
        m_winCards.push_back(card);
    }

    if (m_winCards.empty()) {
        m_selectedCard = -1;
    } else if (m_selectedCard >= static_cast<int>(m_winCards.size())) {
        m_selectedCard = static_cast<int>(m_winCards.size()) - 1;
    }

    layoutAll();
    syncCardVisuals();
}

void OverviewWindow::layoutAll() {
    const qreal w = static_cast<qreal>(width());
    const qreal h = static_cast<qreal>(height());
    ui::place(m_stage, 0.0, 0.0, w, h);

    const lerp::kit::Palette base = policy::themePalette(m_pal.dark);
    // Opaque full-screen wallpaper backing covers Bar, Dock, and underlying windows.
    ui::place(m_scrim, 0.0, 0.0, w, h);
    if (m_scrim) {
        m_scrim->setCustomBackground(m_pal.dark ? base.windowBg : base.surfaceHighest, 0.0);
    }
    ui::place(m_bgWall, 0.0, 0.0, w, h);
    applyWallpaperThumbToCards();
    ui::place(m_bgDismiss, 0.0, 0.0, w, h);

    ui::place(m_topShelf, 0.0, 0.0, w, kOvShelfH);
    if (m_topShelf) {
        m_topShelf->setCustomBackground(
            withAlpha(m_pal.dark ? base.windowBg : base.controlThumb, m_pal.dark ? 118 : 72), 0.0);
    }
    ui::place(m_shelfHairline, 0.0, kOvShelfH - 1.0, w, 1.0);
    if (m_shelfHairline) {
        m_shelfHairline->setCustomBackground(withAlpha(m_pal.fg, m_pal.dark ? 36 : 26), 0.0);
    }

    const qreal peekW = m_addWsHovered ? 68.0 : kOvAddPeekW;
    const qreal addPeekX = std::max<qreal>(0.0, w - peekW);
    ui::place(m_addWsHit, addPeekX, kOvThumbTop, peekW, kOvThumbH);
    ui::place(m_addWsPeekCard, 0.0, 0.0, peekW + 6.0, kOvThumbH);
    ui::place(m_addWsPeekWall, 0.0, 0.0, peekW + 6.0, kOvThumbH);
    const qreal addBtnX = (peekW - kOvAddBtnPx) * 0.5 - 2.0;
    const qreal addBtnY = (kOvThumbH - kOvAddBtnPx) * 0.5;
    ui::place(m_addWsBg, addBtnX, addBtnY, kOvAddBtnPx, kOvAddBtnPx);
    if (m_addWsIcon) {
        const qreal iconOffX = addBtnX + (kOvAddBtnPx - kOvAddBtnIconPx) * 0.5;
        const qreal iconOffY = addBtnY + (kOvAddBtnPx - kOvAddBtnIconPx) * 0.5;
        m_addWsIcon->setSize(kOvAddBtnIconPx);
        ui::place(m_addWsIcon, iconOffX, iconOffY, kOvAddBtnIconPx, kOvAddBtnIconPx);
    }

    const int wsCount = static_cast<int>(m_wsCards.size());
    if (wsCount > 0) {
        const qreal rightReserve = 80.0;
        const qreal maxStripW = std::max<qreal>(160.0, w - 2.0 * rightReserve);
        const qreal gapSum = static_cast<qreal>(std::max(0, wsCount - 1)) * kOvThumbGap;
        const qreal screenAspect = (h > 1.0) ? std::clamp(w / h, 1.2, 2.4) : (16.0 / 9.0);
        const qreal baseThumbW = std::round(kOvThumbH * screenAspect);
        const qreal thumbW = (static_cast<qreal>(wsCount) * baseThumbW + gapSum > maxStripW)
            ? std::max<qreal>(96.0, std::floor((maxStripW - gapSum) / static_cast<qreal>(wsCount)))
            : baseThumbW;
        const qreal totalRowW = static_cast<qreal>(wsCount) * thumbW + gapSum;
        const qreal startX = std::max<qreal>(16.0, (w - totalRowW) * 0.5);
        const qreal itemH = kOvThumbH + kOvThumbLabelGap + kOvThumbLabelH;

        for (int i = 0; i < wsCount; ++i) {
            WorkspaceCard& ws = m_wsCards[static_cast<std::size_t>(i)];
            ui::place(ws.hit, startX + static_cast<qreal>(i) * (thumbW + kOvThumbGap), kOvThumbTop, thumbW, itemH);
            ui::place(ws.thumbBody, 0.0, 0.0, thumbW, kOvThumbH);
            ui::place(ws.wallImage, 0.0, 0.0, thumbW, kOvThumbH);
            ui::place(ws.thumbRing, 0.0, 0.0, thumbW, kOvThumbH);
            ui::place(ws.titleLabel, 0.0, kOvThumbH + kOvThumbLabelGap, thumbW, kOvThumbLabelH);

            const qreal innerW = std::max<qreal>(12.0, thumbW - 2.0 * kOvMiniInset);
            const qreal innerH = std::max<qreal>(10.0, kOvThumbH - 2.0 * kOvMiniInset);
            for (MiniWindowView& mw : ws.miniWindows) {
                const qreal mx = kOvMiniInset + std::round(mw.relRect.x() * innerW);
                const qreal my = kOvMiniInset + std::round(mw.relRect.y() * innerH);
                const qreal maxMw = std::max<qreal>(10.0, thumbW - kOvMiniInset - mx);
                const qreal maxMh = std::max<qreal>(8.0, kOvThumbH - kOvMiniInset - my);
                const qreal mW = std::clamp(std::round(mw.relRect.width() * innerW), 12.0, maxMw);
                const qreal mH = std::clamp(std::round(mw.relRect.height() * innerH), 10.0, maxMh);
                const qreal tbH = std::clamp(std::round(mH * 0.16), 3.0, 5.0);

                ui::place(mw.frame, mx, my, mW, mH);
                ui::place(mw.titleBar, 0.0, 0.0, mW, tbH);

                const bool showIcon = (mW >= 20.0 && mH >= 16.0);
                if (mw.icon) {
                    mw.icon->setVisible(showIcon);
                    if (showIcon) {
                        const qreal icSz = std::clamp(std::round(std::min(mW, mH) * 0.46), 10.0, 18.0);
                        ui::place(mw.icon,
                                  (mW - icSz) * 0.5,
                                  tbH + std::max<qreal>(0.0, (mH - tbH - icSz) * 0.5),
                                  icSz, icSz);
                    }
                }
            }
        }
    }

    const int n = static_cast<int>(m_winCards.size());
    if (m_emptyLabel) {
        m_emptyLabel->setVisible(n == 0);
        m_emptyLabel->setCustomColor(withAlpha(QColor(Qt::white), 217));
        const qreal emptyY = kOvShelfH + std::max<qreal>(0.0, (h - kOvShelfH - 24.0) * 0.46);
        ui::place(m_emptyLabel, 0.0, emptyY, w, 24.0);
    }
    if (n <= 0) {
        m_gridCols = 1;
        return;
    }

    const qreal spreadTop = kOvShelfH + kOvSpreadMarginTop;
    const qreal availW = std::max<qreal>(kOvCardMinW, w - 2.0 * kOvSpreadMarginX);
    const qreal availH = std::max<qreal>(kOvCardMinH, h - spreadTop - kOvSpreadMarginBottom);
    const qreal areaAspect = availW / std::max<qreal>(1.0, availH);

    m_gridCols = std::clamp(static_cast<int>(std::ceil(std::sqrt(static_cast<qreal>(n) * areaAspect))), 1, n);
    const int rows = (n + m_gridCols - 1) / m_gridCols;

    const qreal cellW = std::clamp(
        (availW - static_cast<qreal>(std::max(0, m_gridCols - 1)) * kOvCardGap) / static_cast<qreal>(m_gridCols),
        kOvCardMinW, kOvCardMaxW);
    const qreal cellH = std::clamp(
        (availH - static_cast<qreal>(std::max(0, rows - 1)) * kOvCardGap) / static_cast<qreal>(rows),
        kOvCardMinH, kOvCardMaxH);

    const qreal totalGridH = static_cast<qreal>(rows) * cellH + static_cast<qreal>(std::max(0, rows - 1)) * kOvCardGap;
    const qreal startY = spreadTop + std::max<qreal>(0.0, (availH - totalGridH) * 0.45);

    for (int i = 0; i < n; ++i) {
        const int r = i / m_gridCols;
        const int c = i % m_gridCols;
        const int rowItems = (r == rows - 1) ? (n - r * m_gridCols) : m_gridCols;
        const qreal rowW = static_cast<qreal>(rowItems) * cellW + static_cast<qreal>(std::max(0, rowItems - 1)) * kOvCardGap;
        const qreal rowStartX = std::max<qreal>(kOvSpreadMarginX, (w - rowW) * 0.5);

        WindowCard& card = m_winCards[static_cast<std::size_t>(i)];

        // Fit proportionally inside cellW x cellH preserving window aspect ratio
        qreal cardW = cellW;
        qreal cardH = cardW / std::max<qreal>(0.5, card.aspect);
        if (cardH > cellH) {
            cardH = cellH;
            cardW = cardH * card.aspect;
        }
        cardW = std::clamp(std::round(cardW), std::min(kOvCardMinW, cellW), cellW);
        cardH = std::clamp(std::round(cardH), std::min(kOvCardMinH, cellH), cellH);

        const qreal slotX = rowStartX + static_cast<qreal>(c) * (cellW + kOvCardGap);
        const qreal slotY = startY + static_cast<qreal>(r) * (cellH + kOvCardGap);
        const qreal cardX = slotX + std::round((cellW - cardW) * 0.5);
        const qreal cardY = slotY + std::round((cellH - cardH) * 0.5);

        ui::place(card.hit, cardX, cardY, cardW, cardH);
        ui::place(card.bg, 0.0, 0.0, cardW, cardH);
        ui::place(card.titleBar, 0.0, 0.0, cardW, kOvCardTitleBarH);

        const qreal closeX = cardW - 8.0 - kOvCardClosePx;
        ui::place(card.miniIcon, 10.0, (kOvCardTitleBarH - kOvCardMiniIconPx) * 0.5, kOvCardMiniIconPx, kOvCardMiniIconPx);
        ui::place(card.titleLabel, 36.0, (kOvCardTitleBarH - 18.0) * 0.5, std::max<qreal>(40.0, closeX - 44.0), 18.0);
        ui::place(card.closeHit, closeX, (kOvCardTitleBarH - kOvCardClosePx) * 0.5, kOvCardClosePx, kOvCardClosePx);
        ui::place(card.closeBg, 0.0, 0.0, kOvCardClosePx, kOvCardClosePx);
        if (card.closeIcon) {
            const qreal icOff = (kOvCardClosePx - 11.0) * 0.5;
            card.closeIcon->setSize(11.0);
            ui::place(card.closeIcon, icOff, icOff, 11.0, 11.0);
        }

        const qreal bodyH = std::max<qreal>(60.0, cardH - kOvCardTitleBarH);
        const qreal heroSz = std::clamp(std::round(std::min(cardW, bodyH) * 0.36), 36.0, 64.0);
        const bool showDims = card.dimLabel && card.hasDims && bodyH >= 112.0;
        const qreal stackH = heroSz + 8.0 + 18.0 + (showDims ? 16.0 : 0.0);
        const qreal stackY = kOvCardTitleBarH + std::max<qreal>(8.0, (bodyH - stackH) * 0.5);

        ui::place(card.heroIcon, (cardW - heroSz) * 0.5, stackY, heroSz, heroSz);
        ui::place(card.appLabel, 12.0, stackY + heroSz + 8.0, cardW - 24.0, 18.0);
        if (card.dimLabel) {
            card.dimLabel->setVisible(showDims);
            ui::place(card.dimLabel, 12.0, stackY + heroSz + 26.0, cardW - 24.0, 16.0);
        }
    }
}

void OverviewWindow::syncCardVisuals() {
    const lerp::kit::Palette base = policy::themePalette(m_pal.dark);
    const QColor thumbFallback = m_pal.dark ? base.surfaceLow : base.surfaceHighest;
    const QColor miniFill = withAlpha(m_pal.dark ? base.surfaceHigh : base.surface, m_pal.dark ? 240 : 242);
    const QColor miniBorder = withAlpha(QColor(Qt::black), 62);
    const QColor miniTitle = withAlpha(m_pal.fg, m_pal.dark ? 20 : 18);
    const QColor inactiveRing = withAlpha(m_pal.fg, m_pal.dark ? 42 : 52);
    const QColor hoverRing = withAlpha(m_pal.fg, m_pal.dark ? 184 : 96);
    const QColor shelfLabelFg = m_pal.fg;

    for (WorkspaceCard& ws : m_wsCards) {
        const bool active = (ws.workspace.key() == m_activeWorkspaceKey);
        ws.thumbBody->setCustomBackground(thumbFallback, kOvThumbRadius);
        ws.thumbRing->setCustomBackground(QColor(Qt::transparent), kOvThumbRadius);
        if (active) {
            ws.thumbRing->setCustomBorder(m_pal.accent, Tokens::Border::Ring);
        } else if (ws.hovered) {
            ws.thumbRing->setCustomBorder(hoverRing, Tokens::Border::Focus);
        } else {
            ws.thumbRing->setCustomBorder(inactiveRing, Tokens::Border::Hairline);
        }
        ws.titleLabel->setCustomColor(shelfLabelFg);

        for (MiniWindowView& mw : ws.miniWindows) {
            mw.frame->setCustomBackground(miniFill, 2.0);
            mw.frame->setCustomBorder(miniBorder, 0.5);
            mw.titleBar->setCustomBackground(miniTitle, 0.0);
        }
    }

    if (m_addWsPeekCard) {
        m_addWsPeekCard->setCustomBackground(m_pal.dark ? base.surface : base.surfaceHighest, kOvThumbRadius);
        m_addWsPeekCard->setCustomBorder(
            m_addWsHovered ? withAlpha(QColor(Qt::white), 140) : withAlpha(QColor(Qt::black), 56),
            Tokens::Border::Hairline);
    }
    if (m_addWsBg) {
        const QColor fill = withAlpha(m_pal.accent, m_addWsHovered ? 224 : 158);
        m_addWsBg->setCustomBackground(fill, kOvAddBtnPx * 0.5);
        m_addWsBg->setCustomBorder(withAlpha(QColor(Qt::white), 115), Tokens::Border::Hairline);
    }
    if (m_addWsIcon) {
        m_addWsIcon->setCustomColor(lerp::kit::Theme::readableOn(m_pal.accent));
    }

    const QColor cardBg = withAlpha(base.surface, m_pal.dark ? 232 : 238);
    const QColor cardHoverBg = withAlpha(m_pal.dark ? base.surfaceHigh : base.windowBg, m_pal.dark ? 240 : 245);
    const QColor titleBarBg = withAlpha(m_pal.fg, m_pal.dark ? 16 : 12);
    const QColor cardBorder = withAlpha(m_pal.fg, m_pal.dark ? 46 : 34);

    for (int i = 0; i < static_cast<int>(m_winCards.size()); ++i) {
        WindowCard& card = m_winCards[static_cast<std::size_t>(i)];
        const bool active = (i == m_selectedCard) || card.hovered || card.closeHovered;
        card.bg->setCustomBackground(active ? cardHoverBg : cardBg, kOvCardRadius);
        card.bg->setCustomBorder(active ? m_pal.accent : cardBorder,
                                 active ? Tokens::Border::Ring : Tokens::Border::Hairline);
        card.titleBar->setCustomBackground(titleBarBg);
        card.titleBar->setCornerRadii(kOvCardRadius, kOvCardRadius, 0.0, 0.0);
        card.titleLabel->setCustomColor(m_pal.fg);
        card.appLabel->setCustomColor(m_pal.fg2);
        if (card.dimLabel) card.dimLabel->setCustomColor(m_pal.fg3);

        card.closeHit->setVisible(active);
        card.closeBg->setCustomBackground(card.closeHovered ? m_pal.danger : m_pal.btnOff, kOvCardClosePx * 0.5);
        card.closeIcon->setCustomColor(card.closeHovered ? lerp::kit::Theme::readableOn(m_pal.danger) : m_pal.fg);
    }
}

void OverviewWindow::stepSelection(int delta) {
    const int n = static_cast<int>(m_winCards.size());
    if (n <= 0) return;
    if (m_selectedCard < 0) {
        m_selectedCard = (delta >= 0) ? 0 : (n - 1);
    } else {
        m_selectedCard = (((m_selectedCard + delta) % n) + n) % n;
    }
    syncCardVisuals();
}

void OverviewWindow::focusWindowAndClose(const QString& address) {
    closeOverlay();
    if (!address.isEmpty() && m_ctx.hypr) {
        m_ctx.hypr->focusWindow(address);
    }
}

void OverviewWindow::switchWorkspaceAndClose(int wsId) {
    closeOverlay();
    if (wsId > 0 && m_ctx.hypr) {
        m_ctx.hypr->focusWorkspace(wsId);
    }
}

void OverviewWindow::switchWorkspaceTargetAndClose(const WorkspaceState& ws) {
    closeOverlay();
    if (m_ctx.hypr) {
        m_ctx.hypr->focusWorkspaceTarget(ws);
    }
}

void OverviewWindow::closeOverlay() {
    if (!m_open) return;
    m_open = false;
    if (!isVisible()) {
        finishClose();
        return;
    }
    m_transition->close(isReduceMotion());
}

void OverviewWindow::finishClose() {
    if (isVisible()) {
        hideAndTrim();
    }
    emit closed();
}

void OverviewWindow::keyPressEvent(QKeyEvent* ev) {
    if (!ev || !m_open) {
        OverlayWindowBase::keyPressEvent(ev);
        return;
    }
    const int k = ev->key();
    if (k >= Qt::Key_1 && k <= Qt::Key_9) { switchWorkspaceAndClose(k - Qt::Key_0); ev->accept(); return; }
    if (k == Qt::Key_Right || k == Qt::Key_Tab) { stepSelection(1); ev->accept(); return; }
    if (k == Qt::Key_Left || k == Qt::Key_Backtab) { stepSelection(-1); ev->accept(); return; }
    if (k == Qt::Key_Down && !m_winCards.empty()) {
        const int base = (m_selectedCard < 0) ? 0 : m_selectedCard;
        m_selectedCard = std::min(static_cast<int>(m_winCards.size()) - 1, base + std::max(1, m_gridCols));
        syncCardVisuals();
        ev->accept();
        return;
    }
    if (k == Qt::Key_Up && !m_winCards.empty()) {
        const int base = (m_selectedCard < 0) ? 0 : m_selectedCard;
        m_selectedCard = std::max(0, base - std::max(1, m_gridCols));
        syncCardVisuals();
        ev->accept();
        return;
    }
    if (k == Qt::Key_Return || k == Qt::Key_Enter || k == Qt::Key_Space) {
        if (m_selectedCard >= 0 && m_selectedCard < static_cast<int>(m_winCards.size())) {
            focusWindowAndClose(m_winCards[static_cast<std::size_t>(m_selectedCard)].address);
        } else if (!m_winCards.empty()) {
            focusWindowAndClose(m_winCards[0].address);
        } else {
            closeOverlay();
        }
        ev->accept();
        return;
    }
    OverlayWindowBase::keyPressEvent(ev);
}

void OverviewWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    if (m_built && m_open) {
        layoutAll();
        syncCardVisuals();
    }
}

} // namespace lerp::shell

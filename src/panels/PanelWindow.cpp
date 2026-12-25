#include "panels/PanelWindow.hpp"

#include "panels/PanelManager.hpp"
#include "platform/EdgeVisibility.hpp"
#include "platform/HyprClient.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "platform/WallpaperContrast.hpp"
#include "ui/LayerPlacement.hpp"

#include <lerp/core/TypedSettings.h>
#include <lerp/kit/LerpKit.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEnterEvent>
#include <QEvent>
#include <QMouseEvent>
#include <QPlatformSurfaceEvent>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lerp::shell {

using namespace Qt::StringLiterals;
using namespace lerp::kit;

namespace {

constexpr int kHotCornerDwellMs = 140;
constexpr qint64 kHotCornerCooldownMs = 700;

} // namespace

PanelWindow::PanelWindow(const ShellContext& ctx,
                         const PanelConfig& config,
                         QScreen* screen,
                         ExclusiveZoneProbe reserveProbe,
                         QWindow* parent)
    : ShellLayerWindow(parent)
    , m_ctx(ctx)
    , m_cfg(config)
    , m_screen(screen)
    , m_screenName(screen ? screen->name() : QString())
    , m_reserveProbe(std::move(reserveProbe)) {
    m_cfg.normalize();
    if (screen) setScreen(screen);

    m_hideDelayTimer.setSingleShot(true);
    connect(&m_hideDelayTimer, &QTimer::timeout, this, [this]() {
        if (!m_pointerInside && shouldAutoHideNow()) updateAutoHideTarget(false);
    });
    m_unhideDelayTimer.setSingleShot(true);
    connect(&m_unhideDelayTimer, &QTimer::timeout, this, [this]() {
        if (m_pointerInside) updateAutoHideTarget(false);
    });
    m_hideAnimTimer.setInterval(16);
    connect(&m_hideAnimTimer, &QTimer::timeout, this, &PanelWindow::stepHideAnimation);

    m_hotCornerClock.start();
    m_hotCornerTimer.setSingleShot(true);
    connect(&m_hotCornerTimer, &QTimer::timeout, this, &PanelWindow::onHotCornerTriggered);

    buildScene();
    rebuildModules();
    bindServices();
    refreshMaximizeState();
    refreshAdaptiveTone(true);
    syncHostStates();
    syncTheme();
    syncLayerConfig();
    syncHotCorner();
    updateAutoHideTarget(true);
    layoutModules();
}

PanelWindow::~PanelWindow() {
    m_hideDelayTimer.stop();
    m_unhideDelayTimer.stop();
    m_hideAnimTimer.stop();
    m_hotCornerTimer.stop();
    for (auto& bucket : m_slots) bucket.clear();
    deactivateGlass();
}

QString PanelWindow::screenName() const {
    if (auto* scr = m_screen.data()) return scr->name();
    const QString cur = currentScreenName();
    return !cur.isEmpty() ? cur : m_screenName;
}

int PanelWindow::reservedThicknessPx() const noexcept {
    if (!m_cfg.enabled || !m_lastReservedZone || !isVisible()) return 0;
    return m_cfg.thicknessPx + (effectiveFloating() ? effectiveEdgeMargin() : 0);
}

int PanelWindow::visibleThicknessPx() const noexcept {
    if (!m_cfg.enabled || !isVisible() || m_hideProgress >= 0.95) return 0;
    return m_cfg.thicknessPx + (effectiveFloating() ? effectiveEdgeMargin() : 0);
}

bool PanelWindow::effectiveFloating() const noexcept { return m_cfg.floating && !m_maximizedFlush; }
int PanelWindow::effectiveEdgeMargin() const noexcept { return effectiveFloating() ? m_cfg.edgeMarginPx : 0; }
int PanelWindow::effectiveCornerRadius() const noexcept { return effectiveFloating() ? m_cfg.cornerRadiusPx : 0; }

int PanelWindow::maxCrossOverflowPx() const noexcept {
    int maxOv = 0;
    forEachModule([&](const PanelModule& m) {
        maxOv = std::max(maxOv, std::max(0, m.crossOverflowPx()));
    });
    return maxOv;
}

bool PanelWindow::anyModulePreventsAutoHide() const noexcept {
    bool block = false;
    forEachModule([&](const PanelModule& m) {
        if (m.preventsAutoHide()) block = true;
    });
    return block;
}

bool PanelWindow::effectiveDarkTone() const noexcept {
    if (m_cfg.opacityMode == PanelOpacityMode::Opaque || m_maximizedFlush) return policy::isDark(m_ctx);
    if ((m_cfg.opacityMode == PanelOpacityMode::Adaptive || m_cfg.opacityMode == PanelOpacityMode::Transparent)
        && !m_barToneFallback) {
        return !m_barTextDark;
    }
    return policy::isDark(m_ctx);
}

void PanelWindow::deactivateGlass() {
    m_glass.deactivate();
    if (auto* fb = m_glass.fallbackBg()) fb->setVisible(false);
}

void PanelWindow::applyConfig(const PanelConfig& nextConfig) {
    PanelConfig normalized = nextConfig;
    normalized.normalize();
    if (normalized == m_cfg) return;
    const bool modulesChanged = (normalized.start != m_cfg.start
                                 || normalized.center != m_cfg.center
                                 || normalized.end != m_cfg.end);
    m_cfg = std::move(normalized);
    if (modulesChanged) rebuildModules();
    refreshMaximizeState();
    refreshAdaptiveTone(true);
    syncHostStates();
    syncLayerConfig();
    syncTheme();
    syncHotCorner();
    updateAutoHideTarget(true);
    refreshVisibility();
}

void PanelWindow::refreshExclusiveZone() {
    const bool want = m_reserveProbe && m_reserveProbe(m_cfg, m_screen.data());
    if (want != m_lastReservedZone) syncLayerConfig();
}

void PanelWindow::refreshVisibility() {
    const bool showWin = m_cfg.enabled && !isOccludedByFullscreen();
    if (showWin) {
        const bool wasVis = isVisible();
        if (!wasVis) {
            syncLayerConfig();
            syncTheme();
            show();
        }
        layoutModules();
        if (!wasVis) {
            forEachModule([](PanelModule& m) { m.onHostVisibilityChanged(true); });
        }
    } else if (isVisible()) {
        forEachModule([](PanelModule& m) { m.onHostVisibilityChanged(false); });
        deactivateGlass();
        hideAndTrim();
    }
}

void PanelWindow::buildScene() {
    QQuickItem* root = contentItem();
    m_glass.attach(root, QRectF(), 0.0, u"liquid"_s, /*withSolidLayer=*/true);
    deactivateGlass();

    m_surface = new FlexItem(FlexDirection::Row, root);
    m_surface->setZ(0.2);
    m_surface->setVisible(false);

    m_edgeDivider = new FlexItem(FlexDirection::Row, root);
    m_edgeDivider->setZ(1.0);
    m_edgeDivider->setVisible(false);

    m_contentLayer = new QQuickItem(root);
    m_contentLayer->setZ(2.0);

    m_hotCorner = new HotCornerSensor(root);
    m_hotCorner->setZ(10.0);
    m_hotCorner->setVisible(false);
    m_hotCorner->onActiveChanged = [this](bool active) {
        if (!active) { m_hotCornerTimer.stop(); return; }
        if (m_hotCornerClock.elapsed() < m_hotCornerCooldownUntilMs) return;
        m_hotCornerTimer.start(kHotCornerDwellMs);
    };
}

void PanelWindow::rebuildModules() {
    for (auto& bucket : m_slots) bucket.clear();

    auto makeCallbacks = [this]() -> PanelModuleCallbacks {
        return {
            .onGeometryChanged = [this]() { layoutModules(); },
            .onOverflowChanged = [this]() {
                if (maxCrossOverflowPx() != m_lastCrossOverflow) {
                    syncLayerConfig();
                }
                layoutModules();
            },
            .onKeepVisibleChanged = [this]() {
                if (anyModulePreventsAutoHide()) {
                    m_hideDelayTimer.stop();
                    updateAutoHideTarget(false);
                } else if (!m_pointerInside && shouldAutoHideNow()) {
                    updateAutoHideTarget(false);
                }
            },
            .onRequestAnimationFrame = [this]() {
                if (isVisible()) requestUpdate();
            },
            .onAction = [this](const QString& action, const QPoint& anchorLocal, PanelEdge edge) {
                emit actionTriggered(action, m_screen.data(), anchorLocal, edge);
            },
        };
    };

    const std::array<const QVector<PanelModuleConfig>*, 3> specs = {&m_cfg.start, &m_cfg.center, &m_cfg.end};
    for (std::size_t i = 0; i < 3; ++i) {
        m_slots[i].reserve(static_cast<std::size_t>(specs[i]->size()));
        for (const auto& spec : *specs[i]) {
            if (auto mod = createPanelModule(spec, m_ctx, m_contentLayer, makeCallbacks())) {
                m_slots[i].push_back(std::move(mod));
            }
        }
    }
}

void PanelWindow::bindServices() {
    connect(&Theme::instance(), &Theme::changed, this, [this]() {
        refreshAdaptiveTone(false);
        syncHostStates();
        syncTheme();
    });
    if (m_ctx.settings) {
        auto& bar = m_ctx.settings->bar();
        auto onTone = [this]() {
            refreshAdaptiveTone(true);
            syncHostStates();
            syncTheme();
        };
        bar.darkMode.observe(this, onTone);
        bar.autoContrast.observe(this, onTone);
        bar.wallpaperPath.observe(this, onTone);
        bar.wallpaperAppearance.observe(this, onTone);
        m_ctx.settings->glass().enabled.observe(this, [this]() { syncTheme(); });
        m_ctx.settings->glass().reduceTransparency.observe(this, [this]() { syncTheme(); });
        m_ctx.settings->system().hotCorner.observe(this, [this]() { syncHotCorner(); });
    }
    if (m_ctx.hypr) {
        connect(m_ctx.hypr, &HyprClient::windowsChanged, this, [this]() {
            refreshMaximizeState();
            updateAutoHideTarget(false);
        });
        connect(m_ctx.hypr, &HyprClient::monitorsChanged, this, [this]() {
            refreshMaximizeState();
            updateAutoHideTarget(false);
            refreshVisibility();
        });
        connect(m_ctx.hypr, &HyprClient::fullscreenChanged, this, [this](const QString& mon, bool) {
            if (mon.isEmpty() || mon == screenName()) refreshVisibility();
        });
    }
}

void PanelWindow::syncLayerConfig() {
    const bool vert = isVerticalEdge(m_cfg.edge);
    const int margin = effectiveEdgeMargin();
    const int reserveThick = m_cfg.thicknessPx + margin;
    const int overflow = maxCrossOverflowPx();
    m_lastCrossOverflow = overflow;
    const int totalThick = reserveThick + overflow;
    const bool reserve = m_reserveProbe && m_reserveProbe(m_cfg, m_screen.data());
    m_lastReservedZone = reserve;

    const bool useBlur = (m_cfg.opacityMode == PanelOpacityMode::Translucent || effectiveFloating())
        && m_cfg.opacityMode != PanelOpacityMode::Opaque
        && !m_maximizedFlush;

    LayerSurfaceConfig cfg;
    applyEdgeStripLayer(cfg, m_cfg.edge, totalThick, reserve ? reserveThick : 0,
                        screenName(), useBlur ? u"lerp-bar"_s : u"lerp-bar-strip"_s);
    setLayerConfig(cfg);

    if (vert) {
        setMinimumWidth(totalThick);
        setMaximumWidth(totalThick);
        setMinimumHeight(0);
        setMaximumHeight(16777215);
        if (width() != totalThick) setWidth(totalThick);
    } else {
        setMinimumHeight(totalThick);
        setMaximumHeight(totalThick);
        setMinimumWidth(0);
        setMaximumWidth(16777215);
        if (height() != totalThick) setHeight(totalThick);
    }
}

void PanelWindow::refreshAdaptiveTone(bool resetHysteresis) {
    if (m_cfg.opacityMode != PanelOpacityMode::Adaptive && m_cfg.opacityMode != PanelOpacityMode::Transparent) {
        m_barToneFallback = true;
        return;
    }
    const auto* bar = m_ctx.settings ? &m_ctx.settings->bar() : nullptr;
    const bool darkMode = policy::isDark(m_ctx);
    const bool enabled = bar && bar->autoContrast.get();
    const QSize scrSz = m_screen ? m_screen->size() : QSize(1920, 1080);
    const auto region = contrast::edgeStripRect(static_cast<contrast::Edge>(m_cfg.edge),
                                                scrSz, m_cfg.thicknessPx, effectiveEdgeMargin());
    const auto res = m_contrastTracker.evaluate(screenName(), scrSz, region, darkMode, enabled,
                                                bar ? bar->wallpaperPath.get() : QString(),
                                                0.0, 0.0, resetHysteresis);
    m_barToneFallback = res.usedFallback;
    m_barTextDark = res.darkForeground;
}

void PanelWindow::syncTheme() {
    const bool dark = effectiveDarkTone();
    const BarPalette pal = paletteFor(dark);
    const bool reduceTrans = policy::isReduceTransparency(m_ctx);
    const bool glassAllowed = policy::isGlassEnabled(m_ctx) && !reduceTrans;
    const bool fullyHidden = m_hideProgress >= 0.99;

    const bool opaqueMode = (m_cfg.opacityMode == PanelOpacityMode::Opaque) || m_maximizedFlush || reduceTrans;
    const bool translucentMode = !opaqueMode && (m_cfg.opacityMode == PanelOpacityMode::Translucent || effectiveFloating());

    if (fullyHidden) {
        deactivateGlass();
        m_surface->setVisible(false);
        m_edgeDivider->setVisible(false);
    } else if (opaqueMode) {
        deactivateGlass();
        m_surface->setCustomBackground(resolveColor(ColorRole::Surface), static_cast<qreal>(effectiveCornerRadius()));
        m_surface->setVisible(true);
    } else if (translucentMode && glassAllowed) {
        m_surface->setVisible(false);
        m_glass.setVariant(effectiveFloating() ? u"liquid_clear"_s : u"liquid"_s);
        m_glass.sync(true, false, policy::palette(m_ctx));
    } else if (translucentMode) {
        deactivateGlass();
        const QColor tint = dark ? QColor(28, 28, 30, 224) : QColor(246, 246, 248, 232);
        m_surface->setCustomBackground(tint, static_cast<qreal>(effectiveCornerRadius()));
        m_surface->setVisible(true);
    } else {
        deactivateGlass();
        m_surface->setVisible(false);
    }

    m_edgeDivider->setCustomBackground(pal.sep, 0.0);
    m_edgeDivider->setVisible(!fullyHidden && !effectiveFloating() && (opaqueMode || translucentMode));

    forEachModule([&](PanelModule& m) { m.syncTheme(pal, dark); });
}

void PanelWindow::syncHostStates() {
    const PanelHostState st{
        .panelId = m_cfg.id,
        .screenName = screenName(),
        .screen = m_screen,
        .edge = m_cfg.edge,
        .formFactor = formFactorForEdge(m_cfg.edge),
        .thicknessPx = m_cfg.thicknessPx,
        .spacingPx = m_cfg.spacingPx,
        .hideProgress = m_hideProgress,
        .darkTone = effectiveDarkTone(),
        .floating = effectiveFloating(),
        .maximizedMode = m_maximizedFlush,
    };
    forEachModule([&](PanelModule& m) { m.syncHostState(st); });
}

void PanelWindow::layoutModules() {
    const qreal winW = static_cast<qreal>(width());
    const qreal winH = static_cast<qreal>(height());
    if (winW <= 0.0 || winH <= 0.0) return;

    const bool vert = isVerticalEdge(m_cfg.edge);
    const qreal mainWin = vert ? winH : winW;
    const qreal margin = static_cast<qreal>(effectiveEdgeMargin());
    const qreal thick = static_cast<qreal>(m_cfg.thicknessPx);
    const qreal pad = static_cast<qreal>(m_cfg.paddingPx);
    const qreal gap = static_cast<qreal>(m_cfg.spacingPx);

    auto collect = [&](SlotIndex idx) {
        std::vector<PanelModule*> out;
        for (const auto& m : m_slots[idx]) {
            if (!m->isModuleVisible()) {
                m->setClippedByLayout(true);
                continue;
            }
            if (m->preferredMainExtent(thick) > 0.0 || m->sizePolicy() == ModuleSizePolicy::Fill) {
                out.push_back(m.get());
            } else {
                m->setClippedByLayout(true);
            }
        }
        return out;
    };

    auto measure = [&](const std::vector<PanelModule*>& list, qreal& pref, qreal& minExt) {
        pref = 0.0;
        minExt = 0.0;
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (i > 0) { pref += gap; minExt += gap; }
            const qreal p = list[i]->preferredMainExtent(thick);
            pref += p;
            minExt += (list[i]->sizePolicy() == ModuleSizePolicy::Shrinkable)
                ? std::min(p, list[i]->minMainExtent()) : p;
        }
    };

    const auto startList = collect(StartSlot);
    const auto centerList = collect(CenterSlot);
    const auto endList = collect(EndSlot);

    qreal startPref = 0.0, startMin = 0.0, centerPref = 0.0, centerMin = 0.0, endPref = 0.0, endMin = 0.0;
    measure(startList, startPref, startMin);
    measure(centerList, centerPref, centerMin);
    measure(endList, endPref, endMin);
    const bool centerFill = std::ranges::any_of(centerList, [](const PanelModule* m) {
        return m->sizePolicy() == ModuleSizePolicy::Fill;
    });

    qreal capMainStart = effectiveFloating() ? margin : 0.0;
    qreal capMainLen = std::max<qreal>(0.0, mainWin - (effectiveFloating() ? 2.0 * margin : 0.0));
    if (m_cfg.lengthMode == PanelLengthMode::FitContent) {
        qreal sum = 0.0;
        if (!startList.empty()) sum += startPref;
        if (!centerList.empty()) sum += (sum > 0.0 ? gap : 0.0) + centerPref;
        if (!endList.empty()) sum += (sum > 0.0 ? gap : 0.0) + endPref;
        capMainLen = std::clamp(sum + 2.0 * pad, 48.0, mainWin - 2.0 * margin);
        if (m_cfg.alignment == PanelAlignment::Start) capMainStart = margin;
        else if (m_cfg.alignment == PanelAlignment::End) capMainStart = mainWin - margin - capMainLen;
        else capMainStart = std::round((mainWin - capMainLen) * 0.5);
        capMainStart = std::clamp(capMainStart, 0.0, std::max<qreal>(0.0, mainWin - capMainLen));
    }

    // Slide completely off-edge when hidden (no chopped sliver); keep invisible edgeHandlePx input strip.
    // For Bottom/Right edges, place the capsule against the outer screen edge so any
    // module crossOverflowPx() forms a transparent inner magnification band above/left of the capsule.
    const qreal winCross = vert ? winW : winH;
    const qreal slideOffset = (thick + margin) * m_hideProgress;
    const qreal unslidCrossStart = (m_cfg.edge == PanelEdge::Top || m_cfg.edge == PanelEdge::Left)
        ? margin
        : std::max<qreal>(0.0, winCross - margin - thick);
    const qreal capCrossStart = (m_cfg.edge == PanelEdge::Top || m_cfg.edge == PanelEdge::Left)
        ? (margin - slideOffset)
        : (unslidCrossStart + slideOffset);

    const QRectF unslidRect = vert
        ? QRectF(unslidCrossStart, capMainStart, thick, capMainLen)
        : QRectF(capMainStart, unslidCrossStart, capMainLen, thick);
    const QRectF capRect = vert
        ? QRectF(capCrossStart, capMainStart, thick, capMainLen)
        : QRectF(capMainStart, capCrossStart, capMainLen, thick);

    m_unslidCapsuleRect = unslidRect.toAlignedRect();
    m_capsuleRect = capRect.toAlignedRect();
    const qreal radius = static_cast<qreal>(effectiveCornerRadius());
    const qreal visOpacity = std::clamp(1.0 - m_hideProgress, 0.0, 1.0);

    m_contentLayer->setOpacity(visOpacity);
    m_surface->setOpacity(visOpacity);
    m_edgeDivider->setOpacity(visOpacity);
    if (auto* bd = m_glass.backdrop()) bd->setOpacity(visOpacity);
    if (auto* fb = m_glass.fallbackBg()) fb->setOpacity(visOpacity);

    if (m_hideProgress < 0.99) {
        m_glass.setGeometry(capRect, radius);
    }
    m_surface->setPosition(capRect.topLeft());
    m_surface->setSize(capRect.size());
    m_contentLayer->setPosition(capRect.topLeft());
    m_contentLayer->setSize(capRect.size());

    if (m_edgeDivider->isVisible()) {
        if (m_cfg.edge == PanelEdge::Top) {
            m_edgeDivider->setPosition(QPointF(capRect.x(), capRect.bottom() - 1.0));
            m_edgeDivider->setSize(QSizeF(capRect.width(), 1.0));
        } else if (m_cfg.edge == PanelEdge::Bottom) {
            m_edgeDivider->setPosition(QPointF(capRect.x(), capRect.top()));
            m_edgeDivider->setSize(QSizeF(capRect.width(), 1.0));
        } else if (m_cfg.edge == PanelEdge::Left) {
            m_edgeDivider->setPosition(QPointF(capRect.right() - 1.0, capRect.y()));
            m_edgeDivider->setSize(QSizeF(1.0, capRect.height()));
        } else {
            m_edgeDivider->setPosition(QPointF(capRect.left(), capRect.y()));
            m_edgeDivider->setSize(QSizeF(1.0, capRect.height()));
        }
    }

    if (m_hotCorner) {
        m_hotCorner->setPosition(QPointF(0.0, 0.0));
        m_hotCorner->setSize(QSizeF(HotCornerSensor::kSensorSize, HotCornerSensor::kSensorSize));
    }

    auto placeList = [&](const std::vector<PanelModule*>& list, qreal originMain, qreal maxMain) -> qreal {
        if (list.empty() || maxMain <= 0.0) {
            for (PanelModule* m : list) m->setClippedByLayout(true);
            return 0.0;
        }
        qreal sumPref = 0.0, sumShrinkable = 0.0;
        int fillCount = 0;
        for (PanelModule* m : list) {
            const qreal p = m->preferredMainExtent(thick);
            sumPref += p;
            if (m->sizePolicy() == ModuleSizePolicy::Shrinkable) sumShrinkable += p;
            if (m->sizePolicy() == ModuleSizePolicy::Fill) ++fillCount;
        }
        const qreal totalGaps = static_cast<qreal>(list.size() - 1) * gap;
        const qreal excess = std::max<qreal>(0.0, (sumPref + totalGaps) - maxMain);
        const qreal extraForFill = (fillCount > 0 && sumPref + totalGaps < maxMain)
            ? (maxMain - sumPref - totalGaps) / static_cast<qreal>(fillCount) : 0.0;

        qreal cursor = originMain;
        for (PanelModule* m : list) {
            qreal ext = m->preferredMainExtent(thick);
            if (m->sizePolicy() == ModuleSizePolicy::Fill) ext += extraForFill;
            else if (excess > 0.0 && m->sizePolicy() == ModuleSizePolicy::Shrinkable && sumShrinkable > 0.0) {
                ext = std::max(m->minMainExtent(), ext - excess * (ext / sumShrinkable));
            }
            const qreal avail = std::max<qreal>(0.0, (originMain + maxMain) - cursor);
            ext = std::min(ext, avail);
            if (ext <= 1.0) {
                m->setClippedByLayout(true);
                continue;
            }
            m->setClippedByLayout(false);
            m->setBounds(vert ? QRectF(0.0, cursor, thick, ext) : QRectF(cursor, 0.0, ext, thick));
            cursor += ext + gap;
        }
        return std::max<qreal>(0.0, cursor - originMain - gap);
    };

    const qreal innerLen = std::max<qreal>(0.0, capMainLen - 2.0 * pad);
    if (m_cfg.lengthMode == PanelLengthMode::FitContent) {
        std::vector<PanelModule*> merged;
        merged.reserve(startList.size() + centerList.size() + endList.size());
        merged.insert(merged.end(), startList.begin(), startList.end());
        merged.insert(merged.end(), centerList.begin(), centerList.end());
        merged.insert(merged.end(), endList.begin(), endList.end());
        placeList(merged, pad, innerLen);
    } else {
        // Reserve fair minimum space for center so start cannot starve centered taskbar/clock.
        const qreal centerReserve = centerList.empty() ? 0.0 : (centerMin + gap);
        const qreal endLen = std::min(endPref, std::max<qreal>(0.0, innerLen - startMin - centerReserve));
        const qreal endOrigin = pad + innerLen - endLen;
        if (!endList.empty()) placeList(endList, endOrigin, endLen);

        const qreal startBudget = std::max<qreal>(0.0, endOrigin - pad - centerReserve);
        const qreal startPlaced = !startList.empty() ? placeList(startList, pad, startBudget) : 0.0;

        if (!centerList.empty()) {
            const qreal leftBound = pad + startPlaced + (startList.empty() ? 0.0 : gap);
            const qreal rightBound = endOrigin - (endList.empty() ? 0.0 : gap);
            const qreal freeSpace = std::max<qreal>(0.0, rightBound - leftBound);
            const qreal cLen = centerFill ? freeSpace : std::min(centerPref, freeSpace);
            const qreal idealOrigin = std::round((capMainLen - cLen) * 0.5);
            const qreal clampedOrigin = std::clamp(idealOrigin, leftBound, std::max(leftBound, rightBound - cLen));
            placeList(centerList, clampedOrigin, cLen);
        }
    }

    updateInputRegion();
}

void PanelWindow::updateInputRegion() {
    const QRect capForHandle = (m_cfg.lengthMode == PanelLengthMode::FitContent) ? m_capsuleRect : QRect();
    const QRect handle = edge_vis::edgeRevealStripRect(size(), m_cfg.edge, m_cfg.autoHide.edgeHandlePx, capForHandle);

    QRegion region;
    if (m_hideProgress >= 0.95) {
        region = QRegion(handle);
    } else if (m_cfg.lengthMode == PanelLengthMode::FitContent) {
        QRect r = m_capsuleRect;
        if (effectiveFloating()) {
            if (m_cfg.edge == PanelEdge::Top) r.setTop(0);
            else if (m_cfg.edge == PanelEdge::Bottom) r.setBottom(height() - 1);
            else if (m_cfg.edge == PanelEdge::Left) r.setLeft(0);
            else if (m_cfg.edge == PanelEdge::Right) r.setRight(width() - 1);
        }
        region = QRegion(r);
        forEachModule([&](const PanelModule& m) {
            const QRect extra = m.extraInputRect();
            if (extra.isValid() && !extra.isEmpty()) region += QRegion(extra);
        });
        if (m_hideProgress > 0.01) region += QRegion(handle);
    } else {
        region = QRegion(0, 0, width(), height());
    }

    if (region != m_lastInputRegion) {
        m_lastInputRegion = region;
        setInputMaskRegion(region);
    }
}

QPointF PanelWindow::clampFittsPoint(const QPointF& pos) const noexcept {
    if (!effectiveFloating() || !m_capsuleRect.isValid()) return pos;
    return {
        std::clamp(pos.x(), static_cast<qreal>(m_capsuleRect.left() + 1),
                   static_cast<qreal>(std::max(m_capsuleRect.left() + 1, m_capsuleRect.right() - 1))),
        std::clamp(pos.y(), static_cast<qreal>(m_capsuleRect.top() + 1),
                   static_cast<qreal>(std::max(m_capsuleRect.top() + 1, m_capsuleRect.bottom() - 1))),
    };
}

bool PanelWindow::event(QEvent* ev) {
    if (!ev) return ShellLayerWindow::event(ev);

    bool hasInteractiveModule = false;
    forEachModule([&](const PanelModule& m) {
        if (m.handlesWindowEvents()) hasInteractiveModule = true;
    });

    if (ev->type() == QEvent::UpdateRequest) {
        bool keepGoing = false;
        forEachModule([&](PanelModule& m) {
            if (m.onHostStepFrame()) keepGoing = true;
        });
        const bool handled = ShellLayerWindow::event(ev);
        if (keepGoing && isVisible()) requestUpdate();
        return handled;
    }
    if (ev->type() == QEvent::Enter) {
        m_pointerInside = true;
        m_hideDelayTimer.stop();
        if (m_hideProgress > 0.01 && m_cfg.autoHide.unhideDelayMs > 0) m_unhideDelayTimer.start(m_cfg.autoHide.unhideDelayMs);
        else updateAutoHideTarget(false);
        if (hasInteractiveModule) {
            const QPointF p = static_cast<QEnterEvent*>(ev)->position();
            forEachModule([&](PanelModule& m) {
                if (m.handlesWindowEvents()) m.handleWindowPointerMove(p);
            });
        }
    } else if (ev->type() == QEvent::Leave) {
        m_pointerInside = false;
        m_unhideDelayTimer.stop();
        if (hasInteractiveModule) {
            forEachModule([](PanelModule& m) {
                if (m.handlesWindowEvents()) m.handleWindowPointerLeave();
            });
        }
        if (shouldAutoHideNow()) m_hideDelayTimer.start(m_cfg.autoHide.waitMs);
    } else if (hasInteractiveModule && (ev->type() == QEvent::DragEnter || ev->type() == QEvent::DragMove)) {
        auto* dme = static_cast<QDragMoveEvent*>(ev);
        forEachModule([&](PanelModule& m) {
            if (m.handlesWindowEvents()) m.handleWindowDragMove(dme);
        });
        if (dme->isAccepted()) return true;
    } else if (hasInteractiveModule && ev->type() == QEvent::DragLeave) {
        auto* dle = static_cast<QDragLeaveEvent*>(ev);
        forEachModule([&](PanelModule& m) {
            if (m.handlesWindowEvents()) m.handleWindowDragLeave(dle);
        });
        return true;
    } else if (hasInteractiveModule && ev->type() == QEvent::Drop) {
        auto* de = static_cast<QDropEvent*>(ev);
        forEachModule([&](PanelModule& m) {
            if (m.handlesWindowEvents()) m.handleWindowDrop(de);
        });
        return true;
    } else if (hasInteractiveModule && ev->type() == QEvent::UngrabMouse) {
        forEachModule([](PanelModule& m) {
            if (m.handlesWindowEvents()) m.handleWindowUngrab();
        });
    } else if (ev->type() == QEvent::DevicePixelRatioChange) {
        forEachModule([](PanelModule& m) { m.handleWindowDprChanged(); });
    } else if (ev->type() == QEvent::PlatformSurface) {
        const auto* pse = static_cast<QPlatformSurfaceEvent*>(ev);
        if (pse->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
            forEachModule([](PanelModule& m) { m.handleSurfaceAboutToDestroy(); });
        } else if (pse->surfaceEventType() == QPlatformSurfaceEvent::SurfaceCreated) {
            forEachModule([](PanelModule& m) { m.handleSurfaceCreated(); });
        }
    } else if (ev->type() == QEvent::MouseMove) {
        auto* me = static_cast<QMouseEvent*>(ev);
        if (hasInteractiveModule) {
            forEachModule([&](PanelModule& m) {
                if (m.handlesWindowEvents()) m.handleWindowPointerMove(me->position());
            });
        } else if (effectiveFloating() && !m_capsuleRect.contains(me->position().toPoint())) {
            const QPointF clamped = clampFittsPoint(me->position());
            QMouseEvent remapped(me->type(), clamped, clamped, me->globalPosition(),
                                 me->button(), me->buttons(), me->modifiers(), me->pointingDevice());
            return ShellLayerWindow::event(&remapped);
        }
    } else if (ev->type() == QEvent::MouseButtonPress) {
        auto* me = static_cast<QMouseEvent*>(ev);
        if (hasInteractiveModule) {
            bool consumed = false;
            forEachModule([&](PanelModule& m) {
                if (!consumed && m.handlesWindowEvents() && m.handleWindowPointerPress(me->position(), me->button())) {
                    consumed = true;
                }
            });
            if (consumed) {
                me->accept();
                return true;
            }
        }
        if (effectiveFloating() && !m_capsuleRect.contains(me->position().toPoint())) {
            const QPointF clamped = clampFittsPoint(me->position());
            QMouseEvent remapped(me->type(), clamped, clamped, me->globalPosition(),
                                 me->button(), me->buttons(), me->modifiers(), me->pointingDevice());
            return ShellLayerWindow::event(&remapped);
        }
    } else if (ev->type() == QEvent::MouseButtonRelease) {
        auto* me = static_cast<QMouseEvent*>(ev);
        if (hasInteractiveModule) {
            bool consumed = false;
            forEachModule([&](PanelModule& m) {
                if (!consumed && m.handlesWindowEvents() && m.handleWindowPointerRelease(me->position(), me->button())) {
                    consumed = true;
                }
            });
            if (consumed) {
                me->accept();
                return true;
            }
        }
        if (effectiveFloating() && !m_capsuleRect.contains(me->position().toPoint())) {
            const QPointF clamped = clampFittsPoint(me->position());
            QMouseEvent remapped(me->type(), clamped, clamped, me->globalPosition(),
                                 me->button(), me->buttons(), me->modifiers(), me->pointingDevice());
            return ShellLayerWindow::event(&remapped);
        }
    } else if (effectiveFloating() && ev->type() == QEvent::Wheel) {
        auto* we = static_cast<QWheelEvent*>(ev);
        if (!m_capsuleRect.contains(we->position().toPoint())) {
            const QPointF clamped = clampFittsPoint(we->position());
            QWheelEvent remapped(clamped, we->globalPosition(), we->pixelDelta(), we->angleDelta(),
                                 we->buttons(), we->modifiers(), we->phase(), we->inverted(),
                                 we->source(), we->pointingDevice());
            return ShellLayerWindow::event(&remapped);
        }
    }
    return ShellLayerWindow::event(ev);
}

void PanelWindow::resizeEvent(QResizeEvent* ev) {
    ShellLayerWindow::resizeEvent(ev);
    const bool prevDark = effectiveDarkTone();
    refreshAdaptiveTone(false);
    if (effectiveDarkTone() != prevDark) {
        syncHostStates();
        syncTheme();
    }
    layoutModules();
}

void PanelWindow::showEvent(QShowEvent* ev) {
    ShellLayerWindow::showEvent(ev);
    layoutModules();
}

void PanelWindow::refreshMaximizeState() {
    bool nextMaxFlush = false;
    if (!m_cfg.keepStyleOnMaximize && m_cfg.floating && m_ctx.hypr) {
        if (const MonitorState* mon = sys::monitorForScreen(m_ctx.hypr, screenName())) {
            nextMaxFlush = mon->activeWorkspaceHasMaximized;
        }
    }
    if (nextMaxFlush != m_maximizedFlush) {
        m_maximizedFlush = nextMaxFlush;
        syncHostStates();
        syncLayerConfig();
        syncTheme();
        layoutModules();
    }
}

bool PanelWindow::isOccludedByFullscreen() const {
    return edge_vis::isScreenOccluded(m_ctx, screenName());
}

bool PanelWindow::isWindowOverlapping() const {
    const QString scr = screenName();
    const QRectF monBounds = edge_vis::monitorLogicalBounds(m_ctx.hypr, scr, m_screen.data());
    const int band = m_cfg.thicknessPx + (m_cfg.floating ? m_cfg.edgeMarginPx : 0);
    const QPoint origin = m_ctx.panels ? m_ctx.panels->panelOriginPx(m_cfg.id, m_screen.data()) : QPoint(0, 0);
    if (m_ctx.panels) {
        QRectF localRect;
        if (m_cfg.lengthMode == PanelLengthMode::FitContent && m_unslidCapsuleRect.isValid()) {
            localRect = QRectF(origin.x() + m_unslidCapsuleRect.left(), origin.y() + m_unslidCapsuleRect.top(),
                               m_unslidCapsuleRect.width(), m_unslidCapsuleRect.height());
        } else {
            const qreal w = isVerticalEdge(m_cfg.edge) ? static_cast<qreal>(band) : static_cast<qreal>(std::max(1, width()));
            const qreal h = isVerticalEdge(m_cfg.edge) ? static_cast<qreal>(std::max(1, height())) : static_cast<qreal>(band);
            localRect = QRectF(origin.x(), origin.y(), w, h);
        }
        return edge_vis::hasOverlappingWindow(
            m_ctx.hypr, scr, localRect.translated(monBounds.x(), monBounds.y()));
    }
    std::optional<std::pair<int, int>> span;
    if (m_cfg.lengthMode == PanelLengthMode::FitContent && m_unslidCapsuleRect.isValid()) {
        span = isVerticalEdge(m_cfg.edge)
            ? std::pair{m_unslidCapsuleRect.top(), m_unslidCapsuleRect.height()}
            : std::pair{m_unslidCapsuleRect.left(), m_unslidCapsuleRect.width()};
    }
    return edge_vis::hasOverlappingWindow(
        m_ctx.hypr, scr, edge_vis::edgeBandGlobalRect(monBounds, m_cfg.edge, band, span));
}

bool PanelWindow::shouldAutoHideNow() const {
    if (m_pointerInside || anyModulePreventsAutoHide()) return false;
    if (m_cfg.visibility == PanelVisibility::AutoHide) return true;
    if (m_cfg.visibility == PanelVisibility::DodgeWindows) return isWindowOverlapping();
    return false;
}

void PanelWindow::updateAutoHideTarget(bool immediate) {
    const qreal target = shouldAutoHideNow() ? 1.0 : 0.0;
    m_hideTarget = target;
    if (immediate || policy::isReduceMotion(m_ctx) || m_cfg.autoHide.transitionMs <= 0) {
        m_hideAnimTimer.stop();
        if (std::abs(m_hideProgress - target) > 0.001) {
            const bool wasHidden = m_hideProgress >= 0.99;
            m_hideProgress = target;
            syncHostStates();
            if ((m_hideProgress >= 0.99) != wasHidden) syncTheme();
            layoutModules();
        }
        return;
    }
    if (std::abs(m_hideProgress - m_hideTarget) > 0.001 && !m_hideAnimTimer.isActive()) {
        m_animClock.restart();
        m_hideAnimTimer.start();
    }
}

void PanelWindow::stepHideAnimation() {
    const qreal dt = std::max<qreal>(1.0, static_cast<qreal>(m_animClock.restart()));
    const qreal step = dt / static_cast<qreal>(std::max(1, m_cfg.autoHide.transitionMs));
    const bool wasHidden = m_hideProgress >= 0.99;
    m_hideProgress = (m_hideProgress < m_hideTarget)
        ? std::min(m_hideTarget, m_hideProgress + step)
        : std::max(m_hideTarget, m_hideProgress - step);
    const bool done = std::abs(m_hideProgress - m_hideTarget) <= 0.001;
    if (done) {
        m_hideProgress = m_hideTarget;
        m_hideAnimTimer.stop();
    }
    syncHostStates();
    if (done || (m_hideProgress >= 0.99) != wasHidden) syncTheme();
    layoutModules();
}

void PanelWindow::syncHotCorner() {
    if (!m_hotCorner) return;
    const bool active = (m_cfg.edge == PanelEdge::Top)
        && m_ctx.settings && m_ctx.settings->system().hotCorner.get();
    m_hotCorner->setVisible(active);
    if (!active) m_hotCornerTimer.stop();
}

void PanelWindow::onHotCornerTriggered() {
    if (!m_hotCorner || !m_hotCorner->isVisible() || !m_hotCorner->isCornerActive()) return;
    m_hotCornerCooldownUntilMs = m_hotCornerClock.elapsed() + kHotCornerCooldownMs;
    emit actionTriggered(u"overview"_s, m_screen.data(), QPoint(), m_cfg.edge);
}

} // namespace lerp::shell

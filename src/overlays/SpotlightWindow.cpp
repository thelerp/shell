#include "overlays/SpotlightWindow.hpp"

#include "overlays/OverlayUtils.hpp"
#include "overlays/SpotlightInternal.hpp"
#include "panels/PanelManager.hpp"
#include "platform/AppCatalog.hpp"
#include "plugins/PluginHost.hpp"
#include "ui/ShellMotion.hpp"

#include <lerp/core/ClipboardBridge.h>
#include <lerp/core/TypedSettings.h>
#include <lerp/kit/Components.hpp>
#include <lerp/kit/Glass.hpp>
#include <lerp/kit/Glyphs.hpp>
#include <lerp/kit/LerpKit.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QEasingCurve>
#include <QKeyEvent>
#include <QPauseAnimation>
#include <QRegion>
#include <QResizeEvent>
#include <QScreen>
#include <QSequentialAnimationGroup>
#include <QTimer>
#include <QVariantAnimation>

#include <algorithm>
#include <array>
#include <cmath>

namespace lerp::shell {

namespace {

using namespace spotlight_detail;

constexpr int kOpenAnimDurationMs = 180;
constexpr int kCloseAnimDurationMs = 160;
constexpr qreal kOpenCloseScaleMin = 0.97;
constexpr int kSplitHoldMs = 210;
constexpr int kSplitMorphDurationMs = 460;
constexpr int kPanelResizeDurationMs = 280;
constexpr int kCrossfadeDurationMs = 120;
constexpr int kHoverClearDelayMs = 350;

[[nodiscard]] qreal morphSpring(qreal t, qreal zeta, qreal omega) noexcept {
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    const qreal raw = motion::dampedSpring(t, zeta, omega);
    return raw + (1.0 - raw) * motion::smoothstep(0.85, 1.0, t);
}

struct MorphState {
    qreal pillW = 408.0;
    std::array<qreal, 4> cx{};
    std::array<qreal, 4> rad{};
    std::array<qreal, 4> iconA{};
    std::array<qreal, 4> iconScale{};
    qreal kPill = 0.0;
    qreal kBtn = 0.0;
};

[[nodiscard]] MorphState evaluateMorph(qreal t, qreal fullW, qreal btnD, qreal gap) noexcept {
    const qreal p = motion::clamp01(t);
    const qreal r = btnD * 0.5;
    const qreal pitch = btnD + gap;
    const qreal restPillW = fullW - 4.0 * pitch;

    // Clamp post-dip recoil so the pill edge never overshoots into the first button.
    qreal pU = morphSpring(motion::clamp01(p / 0.85), 0.65, 10.6);
    if (p > 0.45 && pU < 1.0) pU = 1.0;

    MorphState ms;
    ms.pillW = (p >= 1.0) ? restPillW : (fullW - (fullW - restPillW) * pU);

    // Buttons start tucked inside the wide pill and pinch off left-to-right.
    for (int i = 0; i < 4; ++i) {
        const auto idx = static_cast<size_t>(i);
        const qreal fi = static_cast<qreal>(i);
        const qreal endX = restPillW + gap + r + fi * pitch;
        const qreal startX = (restPillW - (r + 4.0)) + fi * (r + 9.0);
        const qreal posU = motion::clamp01((p - (0.04 + fi * 0.042)) / (0.46 + fi * 0.085));
        ms.cx[idx] = (p >= 1.0) ? endX : (startX + (endX - startX) * morphSpring(posU, 0.86, 9.5));

        const qreal radU = motion::clamp01((p - (0.03 + fi * 0.055)) / 0.34);
        ms.rad[idx] = (p >= 1.0) ? r : (r * (0.64 + 0.36 * motion::outCubic(radU)));

        const qreal icoE = motion::outCubic(motion::clamp01((p - (0.34 + fi * 0.085)) / 0.28));
        ms.iconA[idx] = (p >= 1.0) ? 1.0 : icoE;
        ms.iconScale[idx] = (p >= 1.0) ? 1.0 : (0.76 + 0.24 * icoE);
    }

    // Zero at both ends for clean handoff; kBtn peaks at 19 px.
    if (p > 0.0 && p < 1.0) {
        ms.kPill = 21.0 * motion::smoothstep(0.02, 0.14, p) * (1.0 - motion::smoothstep(0.36, 0.56, p));
        ms.kBtn  = 19.0 * motion::smoothstep(0.02, 0.12, p) * (1.0 - motion::smoothstep(0.76, 0.96, p));
    }

    return ms;
}

struct HomeCircleSpec {
    const char* glyph;
    const char* label;
    int modeValue;
};

constexpr std::array<HomeCircleSpec, 4> kHomeCircleSpecs = {{
    {"appstore",  "Apps",      1},
    {"folder",    "Files",     2},
    {"layers",    "Actions",   3},
    {"clipboard", "Clipboard", 4},
}};

void syncGlassRect(lerp::kit::BackdropBlur* backdrop,
                   lerp::kit::FlexItem* fallback,
                   int order,
                   const QRectF& rect,
                   qreal radius,
                   qreal blendPrimaryK,
                   qreal blendGroupK,
                   bool analytical,
                   const OverlayPalette& pal) {
    if (backdrop) {
        backdrop->setOrder(order);
        backdrop->setVariant(QStringLiteral("liquid"));
        backdrop->setBlendPrimaryK(blendPrimaryK);
        backdrop->setBlendGroupK(blendGroupK);
        backdrop->setPosition(rect.topLeft());
        backdrop->setSize(rect.size());
        backdrop->setRadius(radius);
        backdrop->setVisible(analytical);
        backdrop->setActive(analytical);
    }
    if (fallback) {
        fallback->setVisible(!analytical);
        if (!analytical) {
            fallback->setPosition(rect.topLeft());
            fallback->setSize(rect.size());
            fallback->setCustomBackground(pal.fallbackBg, radius);
            fallback->setCustomBorder(pal.tileBorder, 1.0);
        }
    }
}

} // namespace

SpotlightWindow::SpotlightWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, true, parent) {
    resize(m_winWidth, m_winHeight);

    if (m_ctx.clipboard) {
        connect(m_ctx.clipboard, &ClipboardBridge::entriesChanged, this, [this]() {
            if (m_open && (m_mode == Mode::Clipboard || m_mode == Mode::All)) refreshView();
        }, Qt::QueuedConnection);
    }
    if (m_ctx.apps) {
        connect(m_ctx.apps, &AppCatalog::appsChanged, this, [this]() {
            m_appsLoaded = false;
            if (m_open && (m_mode == Mode::Apps || m_mode == Mode::All)) {
                ensureAppsLoaded();
                refreshView();
            }
        });
    }
    if (m_ctx.settings) {
        auto& sp = m_ctx.settings->spotlight();
        sp.spotlightEnabled.observe(this, [this](bool enabled) {
            if (!enabled && m_open) closeOverlay();
        });
        sp.searchLocations.observe(this, [this]() {
            m_filesScanned = false;
            m_files.clear();
            if (m_open && (m_mode == Mode::All || m_mode == Mode::Files)) {
                refreshView();
            }
        });
        auto refreshOnSourceChange = [this]() {
            if (m_open && m_mode != Mode::Apps) {
                refreshView();
            }
        };
        sp.providerOrder.observe(this, refreshOnSourceChange);
        sp.spotlightApps.observe(this, refreshOnSourceChange);
        sp.spotlightFiles.observe(this, refreshOnSourceChange);
        sp.spotlightCalc.observe(this, refreshOnSourceChange);
        sp.spotlightActions.observe(this, refreshOnSourceChange);
        sp.clipHistory.observe(this, refreshOnSourceChange);
    }
    if (m_ctx.plugins) {
        auto* pluginRefreshTimer = new QTimer(this);
        pluginRefreshTimer->setSingleShot(true);
        pluginRefreshTimer->setInterval(0);
        auto showsPluginResults = [this]() -> bool {
            return isOpen() && isVisible()
                && (m_mode == Mode::Actions || (m_mode == Mode::All && !isHomeSplitState()));
        };
        connect(pluginRefreshTimer, &QTimer::timeout, this, [this, showsPluginResults]() {
            if (showsPluginResults()) {
                refreshView();
            }
        });
        auto schedulePluginRefresh = [pluginRefreshTimer, showsPluginResults]() {
            if (showsPluginResults() && !pluginRefreshTimer->isActive()) {
                pluginRefreshTimer->start();
            }
        };
        connect(m_ctx.plugins, &plugin::PluginHost::commandsChanged, this, schedulePluginRefresh);
        connect(m_ctx.plugins, &plugin::PluginHost::searchProvidersChanged, this, schedulePluginRefresh);
    }

    buildUi();
    initAnimations();
    bindAppearanceSignals();
    syncTheme();
    syncLayout();
}

SpotlightWindow::~SpotlightWindow() {
    lerp::kit::ThumbnailPool::instance().cancelFor(this);
    if (m_transition) m_transition->stop();
    if (m_splitAnim) m_splitAnim->stop();
    if (m_panelSizeAnim) m_panelSizeAnim->stop();
    if (m_crossfadeAnim) m_crossfadeAnim->stop();
    if (m_hoverClearTimer) m_hoverClearTimer->stop();
}

void SpotlightWindow::onAppearanceChanged() {
    syncTheme();
}

void SpotlightWindow::onBeforeClose() {
    closeOverlay();
}

void SpotlightWindow::onFinishClose() {
    finishClose();
}

void SpotlightWindow::buildUi() {
    using namespace lerp::kit;

    m_stage = new QQuickItem(contentItem());
    m_stage->setTransformOrigin(QQuickItem::Top);
    m_stage->setPosition(QPointF(0.0, static_cast<qreal>(m_stageTopPad)));
    m_stage->setSize(QSizeF(static_cast<qreal>(m_winWidth), static_cast<qreal>(m_contentHeight)));

    m_homeGroup = new QQuickItem(m_stage);
    m_homeGroup->setZ(1.0);
    m_homeGroup->setSize(QSizeF(static_cast<qreal>(m_homeW), kHeaderH));

    m_panelGroup = new QQuickItem(m_stage);
    m_panelGroup->setZ(2.0);
    m_panelGroup->setSize(QSizeF(static_cast<qreal>(m_winWidth), static_cast<qreal>(m_contentHeight)));
    m_panelGroup->setVisible(false);

    m_panelBackdrop = new lerp::kit::BackdropBlur(m_panelGroup);
    m_panelBackdrop->setZ(0.0);
    m_panelBackdrop->setOrder(0);
    m_panelBackdrop->setVariant(QStringLiteral("liquid"));
    m_panelBackdrop->setActive(false);
    m_panelBackdrop->setVisible(false);

    m_panelFallbackBg = new FlexItem(FlexDirection::Column, m_panelGroup);
    m_panelFallbackBg->setZ(0.2);
    m_panelFallbackBg->setVisible(false);

    buildHomeSplitBar();
    buildResultsCard();
    buildAppsCard();

    // Single shared borderless TextField sitting above whichever header is active so
    // keyboard focus, caret, and IME never drop across Home <-> Results <-> Apps transitions.
    m_searchField = new TextField(m_stage);
    m_searchField->setZ(10.0);
    m_searchField->setPlaceholder(QStringLiteral("Spotlight Search"));
    m_searchField->setControlHeight(Tokens::ControlSize::HeroBtn);
    m_searchField->setRadius(Tokens::Radius::None);
    m_searchField->setBorderless(true);
    m_searchField->setFontSize(Tokens::Type::TitleLg);
    m_searchField->setOnTextChanged([this](const QString&) {
        if (m_open && !m_suppressTextSignal) refreshView();
    });
    m_searchField->setOnAccepted([this]() {
        if (m_open) activateSelected();
    });
    m_searchField->setOnKeyPressed([this](int key, Qt::KeyboardModifiers mods) -> bool {
        if (!m_open) return true;
        if (key == Qt::Key_Escape) {
            closeOverlay();
            return true;
        }
        if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
            const bool back = (key == Qt::Key_Backtab) || mods.testFlag(Qt::ShiftModifier);
            cycleMode(back ? -1 : 1);
            return true;
        }
        if (key == Qt::Key_Backspace && m_searchField && m_searchField->text().isEmpty()) {
            if (m_mode == Mode::Apps && !m_selectedCategory.isEmpty()) {
                m_selectedCategory.clear();
                m_appsSelectedIndex = -1;
                updateCategoryPillVisuals();
                refreshAppsGrid();
                return true;
            }
            if (m_mode != Mode::All) {
                setMode(Mode::All, true);
                return true;
            }
        }
        if (m_mode == Mode::Apps) {
            if (key == Qt::Key_Up) {
                moveAppSelection(m_appsListView ? -1 : -kAppsColumns);
                return true;
            }
            if (key == Qt::Key_Down) {
                moveAppSelection(m_appsListView ? 1 : kAppsColumns);
                return true;
            }
            if (!m_appsListView && key == Qt::Key_Left && m_searchField && m_searchField->text().isEmpty()) {
                moveAppSelection(-1);
                return true;
            }
            if (!m_appsListView && key == Qt::Key_Right && m_searchField && m_searchField->text().isEmpty()) {
                moveAppSelection(1);
                return true;
            }
            if (key == Qt::Key_Return || key == Qt::Key_Enter) {
                activateSelected();
                return true;
            }
            return false;
        }
        if (key == Qt::Key_Up) {
            moveSelection(-1);
            return true;
        }
        if (key == Qt::Key_Down) {
            moveSelection(1);
            return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            activateSelected();
            return true;
        }
        return false;
    });
}

void SpotlightWindow::buildHomeSplitBar() {
    using namespace lerp::kit;

    // Order zero drives the compositor blend between the pill and the buttons.
    m_homePillBackdrop = new lerp::kit::BackdropBlur(m_homeGroup);
    m_homePillBackdrop->setZ(0.0);
    m_homePillBackdrop->setOrder(0);
    m_homePillBackdrop->setVariant(QStringLiteral("liquid"));
    m_homePillBackdrop->setRadius(kHomeRadius);
    m_homePillBackdrop->setActive(false);
    m_homePillBackdrop->setVisible(false);

    m_homePillFallback = new FlexItem(FlexDirection::Row, m_homeGroup);
    m_homePillFallback->setZ(0.2);
    m_homePillFallback->setCornerCurve(CornerCurve::Circular);
    m_homePillFallback->setVisible(false);

    m_homePill = new QQuickItem(m_homeGroup);
    m_homePill->setZ(1.0);
    m_homePill->setClip(true);
    m_homePill->setPosition(QPointF(0.0, 0.0));
    m_homePill->setSize(QSizeF(static_cast<qreal>(m_homeW), kHeaderH));

    m_homeSearchGlyph = new lerp::kit::SystemGlyph(m_homePill);
    m_homeSearchGlyph->setZ(2.0);
    m_homeSearchGlyph->setKind(QStringLiteral("search"));
    m_homeSearchGlyph->setSize(QSizeF(kHeaderGlyphSize, kHeaderGlyphSize));
    m_homeSearchGlyph->setPosition(QPointF(Tokens::Space::Xl, (kHeaderH - kHeaderGlyphSize) * 0.5));

    // Orders 1..4 pair with order 0 on the pill for compositor metaball blending during split morph.
    for (int i = 0; i < kHomeCircleCount; ++i) {
        HomeCircleUi& c = m_homeCircles[static_cast<size_t>(i)];

        c.backdrop = new lerp::kit::BackdropBlur(m_homeGroup);
        c.backdrop->setZ(0.0);
        c.backdrop->setOrder(i + 1);
        c.backdrop->setVariant(QStringLiteral("liquid"));
        c.backdrop->setRadius(kHomeRadius);
        c.backdrop->setActive(false);
        c.backdrop->setVisible(false);

        c.fallbackBg = new FlexItem(FlexDirection::Row, m_homeGroup);
        c.fallbackBg->setZ(0.2);
        c.fallbackBg->setCornerCurve(CornerCurve::Circular);
        c.fallbackBg->setVisible(false);

        c.container = new QQuickItem(m_homeGroup);
        c.container->setZ(1.0);
        c.container->setSize(QSizeF(kHeaderH, kHeaderH));

        c.hoverBg = new FlexItem(FlexDirection::Row, c.container);
        c.hoverBg->setZ(1.0);
        c.hoverBg->setCornerCurve(CornerCurve::Circular);
        c.hoverBg->setSize(QSizeF(kHeaderH, kHeaderH));
        c.hoverBg->setCustomBackground(Qt::transparent, kHomeRadius);

        c.glyph = new lerp::kit::SystemGlyph(c.container);
        c.glyph->setZ(2.0);
        c.glyph->setTransformOrigin(QQuickItem::Center);
        c.glyph->setKind(QString::fromLatin1(kHomeCircleSpecs[static_cast<size_t>(i)].glyph));
        c.glyph->setSize(QSizeF(kCircleGlyphSize, kCircleGlyphSize));
        c.glyph->setPosition(QPointF((kHeaderH - kCircleGlyphSize) * 0.5,
                                     (kHeaderH - kCircleGlyphSize) * 0.5));

        c.hit = new InteractiveItem(c.container);
        c.hit->setZ(3.0);
        c.hit->setSize(QSizeF(kHeaderH, kHeaderH));
        c.hit->onHoverChanged = [this, i](bool hovered) {
            if (!m_open || !isHomeSplitState()) return;
            HomeCircleUi& ci = m_homeCircles[static_cast<size_t>(i)];
            ci.hovered = hovered;
            updateHomeCircleVisuals();
            const QString lbl = QString::fromLatin1(kHomeCircleSpecs[static_cast<size_t>(i)].label);
            if (hovered) {
                if (!m_splitMorphActive || m_splitT > 0.45) {
                    if (m_hoverClearTimer) m_hoverClearTimer->stop();
                    if (!m_searchField || m_searchField->text().isEmpty()) {
                        m_homeHoverLabel = lbl;
                        updateSearchPlaceholder();
                    }
                }
            } else if (m_homeHoverLabel == lbl) {
                if (m_hoverClearTimer) m_hoverClearTimer->start();
            }
        };
        c.hit->onClick = [this, i]() {
            if (!m_open || !isHomeSplitState()) return;
            if (m_splitMorphActive && m_splitT <= 0.35) return;
            if (m_hoverClearTimer) m_hoverClearTimer->stop();
            m_homeHoverLabel.clear();
            const Mode target = static_cast<Mode>(kHomeCircleSpecs[static_cast<size_t>(i)].modeValue);
            setMode(target, true);
            if (m_searchField) m_searchField->focusInput();
        };
    }
}

void SpotlightWindow::initAnimations() {
    m_transition->setOpenTiming(kOpenAnimDurationMs, QEasingCurve::OutCubic);
    m_transition->setCloseTiming(kCloseAnimDurationMs, QEasingCurve::InCubic);
    m_transition->onStep = [this](qreal t, bool /*closing*/) {
        m_openT = t;
        applyStageTransform();
    };

    m_splitAnim = new QSequentialAnimationGroup(this);
    m_splitPause = new QPauseAnimation(0, m_splitAnim);
    m_splitProgress = new QVariantAnimation(m_splitAnim);
    m_splitProgress->setStartValue(0.0);
    m_splitProgress->setEndValue(1.0);
    m_splitProgress->setDuration(kSplitMorphDurationMs);
    m_splitProgress->setEasingCurve(QEasingCurve::Linear);
    connect(m_splitProgress, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        m_splitT = v.toReal();
        applySplitMorph();
    });
    connect(m_splitAnim, &QSequentialAnimationGroup::finished, this, [this]() {
        if (m_splitMorphActive && !isClosingOverlay()) {
            m_splitT = 1.0;
            m_splitMorphActive = false;
            applySplitMorph();
            updateInputRegion();
        }
    });

    m_panelSizeAnim = new QVariantAnimation(this);
    m_panelSizeAnim->setDuration(kPanelResizeDurationMs);
    m_panelSizeAnim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_panelSizeAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        const qreal u = motion::clamp01(v.toReal());
        m_panelCurW = motion::lerpVal(m_panelFromW, m_panelTargetW, u);
        m_panelCurH = motion::lerpVal(m_panelFromH, m_panelTargetH, u);
        m_panelCurR = motion::lerpVal(m_panelFromR, m_panelTargetR, u);
        applyPanelGeometry();
    });
    connect(m_panelSizeAnim, &QVariantAnimation::finished, this, [this]() {
        m_panelCurW = m_panelTargetW;
        m_panelCurH = m_panelTargetH;
        m_panelCurR = m_panelTargetR;
        applyPanelGeometry();
        updateInputRegion();
    });

    m_crossfadeAnim = new QVariantAnimation(this);
    m_crossfadeAnim->setDuration(kCrossfadeDurationMs);
    m_crossfadeAnim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_crossfadeAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        const qreal u = motion::clamp01(v.toReal());
        m_homeOpacity = motion::lerpVal(m_homeOpacityFrom, m_homeOpacityTarget, u);
        m_resultsOpacity = motion::lerpVal(m_resultsOpacityFrom, m_resultsOpacityTarget, u);
        m_appsOpacity = motion::lerpVal(m_appsOpacityFrom, m_appsOpacityTarget, u);
        applyCrossfade();
    });
    connect(m_crossfadeAnim, &QVariantAnimation::finished, this, [this]() {
        m_homeOpacity = m_homeOpacityTarget;
        m_resultsOpacity = m_resultsOpacityTarget;
        m_appsOpacity = m_appsOpacityTarget;
        applyCrossfade();
    });

    m_hoverClearTimer = new QTimer(this);
    m_hoverClearTimer->setSingleShot(true);
    m_hoverClearTimer->setInterval(kHoverClearDelayMs);
    connect(m_hoverClearTimer, &QTimer::timeout, this, [this]() {
        m_homeHoverLabel.clear();
        updateSearchPlaceholder();
    });
}

bool SpotlightWindow::analyticalGlassEnabled() const {
    return isGlassEnabled() && !isReduceTransparency() && lerp::kit::BackdropBlur::protocolAvailable();
}

bool SpotlightWindow::isClosingOverlay() const noexcept {
    return !m_open && m_transition && m_transition->isClosing();
}

SpotlightWindow::VisualState SpotlightWindow::currentVisualState() const noexcept {
    if (isHomeSplitState()) return VisualState::HomeSplit;
    if (m_mode == Mode::Apps) return VisualState::AppsPanel;
    return VisualState::ResultsPanel;
}

void SpotlightWindow::finishClose() {
    if (m_transition) m_transition->stop();
    m_openT = 0.0;
    if (m_panelSizeAnim) m_panelSizeAnim->stop();
    if (m_crossfadeAnim) m_crossfadeAnim->stop();
    if (m_hoverClearTimer) m_hoverClearTimer->stop();
    stopSplitMorph(true);
    for (HomeCircleUi& c : m_homeCircles) c.hovered = false;
    applyStageTransform();
    deactivateAllBackdrops();
    closeDismissLayer();
    if (isVisible()) {
        hideAndTrim();
    }
    ++m_clipThumbGen;
    lerp::kit::ThumbnailPool::instance().cancelFor(this);
    m_iconCache.clear();
    clearInputMaskRegion();
    m_lastInputRegion = QRegion();
    m_visualState = VisualState::None;
    emit closed();
}

void SpotlightWindow::startSplitMorph(bool withHold) {
    if (m_splitAnim) m_splitAnim->stop();
    if (isReduceMotion() || !isHomeSplitState()) {
        m_splitMorphActive = false;
        m_splitT = 1.0;
        applySplitMorph();
        updateInputRegion();
        return;
    }
    m_splitT = 0.0;
    m_splitMorphActive = true;
    applySplitMorph();
    updateInputRegion();
    if (m_splitPause) m_splitPause->setDuration(withHold ? kSplitHoldMs : 0);
    if (m_splitProgress) {
        m_splitProgress->setStartValue(0.0);
        m_splitProgress->setEndValue(1.0);
        m_splitProgress->setDuration(kSplitMorphDurationMs);
        m_splitProgress->setEasingCurve(QEasingCurve::Linear);
    }
    if (m_splitAnim) m_splitAnim->start();
}

void SpotlightWindow::stopSplitMorph(bool reset) {
    if (m_splitAnim) m_splitAnim->stop();
    if (reset) {
        m_splitMorphActive = false;
        m_splitT = 1.0;
        if (m_homePillBackdrop) {
            m_homePillBackdrop->setBlendPrimaryK(0.0);
            m_homePillBackdrop->setBlendGroupK(0.0);
        }
        if (isHomeSplitState()) {
            applySplitMorph();
        }
    }
}

void SpotlightWindow::startPanelSizeAnim(qreal targetW, qreal targetH, qreal targetR, bool animate) {
    m_panelTargetW = targetW;
    m_panelTargetH = targetH;
    m_panelTargetR = targetR;
    if (!m_panelSizeAnim || !animate || isReduceMotion()) {
        if (m_panelSizeAnim) m_panelSizeAnim->stop();
        m_panelFromW = m_panelCurW = targetW;
        m_panelFromH = m_panelCurH = targetH;
        m_panelFromR = m_panelCurR = targetR;
        applyPanelGeometry();
        updateInputRegion();
        return;
    }
    if (std::abs(m_panelCurW - targetW) < 0.5
        && std::abs(m_panelCurH - targetH) < 0.5
        && std::abs(m_panelCurR - targetR) < 0.5) {
        m_panelSizeAnim->stop();
        m_panelFromW = m_panelCurW = targetW;
        m_panelFromH = m_panelCurH = targetH;
        m_panelFromR = m_panelCurR = targetR;
        applyPanelGeometry();
        updateInputRegion();
        return;
    }
    m_panelSizeAnim->stop();
    m_panelFromW = m_panelCurW;
    m_panelFromH = m_panelCurH;
    m_panelFromR = m_panelCurR;
    m_panelSizeAnim->setStartValue(0.0);
    m_panelSizeAnim->setEndValue(1.0);
    m_panelSizeAnim->setDuration(kPanelResizeDurationMs);
    m_panelSizeAnim->setEasingCurve(QEasingCurve::OutCubic);
    updateInputRegion();
    m_panelSizeAnim->start();
}

void SpotlightWindow::startCrossfade(qreal homeTo, qreal resultsTo, qreal appsTo, bool animate) {
    m_homeOpacityTarget = homeTo;
    m_resultsOpacityTarget = resultsTo;
    m_appsOpacityTarget = appsTo;
    if (!m_crossfadeAnim || !animate || isReduceMotion()) {
        if (m_crossfadeAnim) m_crossfadeAnim->stop();
        m_homeOpacityFrom = m_homeOpacity = homeTo;
        m_resultsOpacityFrom = m_resultsOpacity = resultsTo;
        m_appsOpacityFrom = m_appsOpacity = appsTo;
        applyCrossfade();
        return;
    }
    m_crossfadeAnim->stop();
    m_homeOpacityFrom = m_homeOpacity;
    m_resultsOpacityFrom = m_resultsOpacity;
    m_appsOpacityFrom = m_appsOpacity;
    m_crossfadeAnim->setStartValue(0.0);
    m_crossfadeAnim->setEndValue(1.0);
    m_crossfadeAnim->setDuration(kCrossfadeDurationMs);
    m_crossfadeAnim->setEasingCurve(QEasingCurve::OutCubic);
    m_crossfadeAnim->start();
}

void SpotlightWindow::applyStageTransform() {
    if (!m_stage) return;
    const qreal t = motion::clamp01(m_openT);
    const qreal scale = motion::lerpVal(kOpenCloseScaleMin, 1.0, t);
    m_stage->setOpacity(t);
    m_stage->setScale(scale);
    m_stage->setY(static_cast<qreal>(m_stageTopPad));
    update();
}

void SpotlightWindow::applySplitMorph() {
    if (!isHomeSplitState() && !(isClosingOverlay() && m_visualState == VisualState::HomeSplit)) return;

    const qreal fullW = static_cast<qreal>(m_homeW);
    const qreal restPillW = fullW - 4.0 * kNavPitch;
    const MorphState ms = evaluateMorph(m_splitMorphActive ? m_splitT : 1.0, fullW, kHeaderH, kNavGap);
    const qreal pillW = m_splitMorphActive ? ms.pillW : restPillW;

    const bool analytical = analyticalGlassEnabled();
    const bool blendSupported = lerp::kit::BackdropBlur::protocolBlendSupported();
    const bool morphBlending = analytical && blendSupported
        && m_splitMorphActive && m_splitT > 0.001 && m_splitT < 0.999;
    const bool showCircles = !m_splitMorphActive || m_splitT > 0.001;

    if (m_homePill) {
        m_homePill->setPosition(QPointF(0.0, 0.0));
        m_homePill->setSize(QSizeF(pillW, kHeaderH));
    }
    if (m_homeSearchGlyph) {
        m_homeSearchGlyph->setVisible(true);
        m_homeSearchGlyph->setPosition(QPointF(lerp::kit::Tokens::Space::Xl, (kHeaderH - kHeaderGlyphSize) * 0.5));
    }

    syncGlassRect(m_homePillBackdrop, m_homePillFallback, 0,
                  QRectF(0.0, 0.0, pillW, kHeaderH), kHomeRadius,
                  morphBlending ? ms.kPill : 0.0, morphBlending ? ms.kBtn : 0.0,
                  analytical, m_pal);

    if (m_searchField && isHomeSplitState()) {
        const qreal homeOffsetX = anchoredX(fullW);
        const qreal homeOffsetY = anchoredY(kHeaderH);
        const qreal fieldH = lerp::kit::Tokens::ControlSize::HeroBtn;
        m_searchField->setPosition(QPointF(homeOffsetX + 50.0, homeOffsetY + (kHeaderH - fieldH) * 0.5));
        m_searchField->setFixedWidth(std::max<qreal>(40.0, pillW - 50.0 - 14.0));
        m_searchField->setHeight(fieldH);
    }

    for (int i = 0; i < kHomeCircleCount; ++i) {
        const auto idx = static_cast<size_t>(i);
        HomeCircleUi& c = m_homeCircles[idx];
        const qreal cx = m_splitMorphActive
            ? ms.cx[idx]
            : (restPillW + kNavGap + kHomeRadius + static_cast<qreal>(i) * kNavPitch);
        const qreal r = m_splitMorphActive ? ms.rad[idx] : kHomeRadius;
        const qreal d = r * 2.0;
        const qreal iconA = m_splitMorphActive ? ms.iconA[idx] : 1.0;
        const qreal iconScale = m_splitMorphActive ? ms.iconScale[idx] : 1.0;

        if (!showCircles) {
            deactivateGlass(c.backdrop, c.fallbackBg);
            if (c.container) c.container->setVisible(false);
            if (c.glyph) {
                c.glyph->setOpacity(0.0);
                c.glyph->setVisible(false);
            }
            continue;
        }

        syncGlassRect(c.backdrop, c.fallbackBg, i + 1,
                      QRectF(cx - r, kHeaderH * 0.5 - r, d, d), r,
                      0.0, 0.0, analytical, m_pal);
        if (c.container) {
            c.container->setVisible(true);
            c.container->setPosition(QPointF(cx - kHeaderH * 0.5, 0.0));
            c.container->setSize(QSizeF(kHeaderH, kHeaderH));
        }
        if (c.hoverBg) {
            c.hoverBg->setVisible(true);
            c.hoverBg->setOpacity((!m_splitMorphActive || m_splitT > 0.45) ? 1.0 : 0.0);
        }
        if (c.glyph) {
            c.glyph->setOpacity(iconA);
            c.glyph->setScale(iconScale);
            c.glyph->setVisible(iconA > 0.001);
        }
        if (c.hit) {
            c.hit->setVisible(true);
        }
    }

    update();
}

void SpotlightWindow::applyPanelGeometry() {
    if (isHomeSplitState() && !(isClosingOverlay() && m_visualState != VisualState::HomeSplit)) return;

    const qreal panelX = anchoredX(m_panelCurW);
    const qreal panelY = anchoredY(m_panelCurH);
    const QRectF cardRect(panelX, panelY, m_panelCurW, m_panelCurH);

    syncGlassRect(m_panelBackdrop, m_panelFallbackBg, 0, cardRect, m_panelCurR,
                  0.0, 0.0, analyticalGlassEnabled(), m_pal);

    if (m_resultsCard && (m_mode != Mode::Apps || m_resultsOpacity > 0.001)) {
        m_resultsCard->setPosition(cardRect.topLeft());
        m_resultsCard->setSize(cardRect.size());
    }
    if (m_appsCard && (m_mode == Mode::Apps || m_appsOpacity > 0.001)) {
        m_appsCard->setPosition(cardRect.topLeft());
        m_appsCard->setSize(cardRect.size());
        if (m_appsDotsBg) {
            m_appsDotsBg->setPosition(QPointF(cardRect.width() - 40.0,
                                              (kAppsHeaderH - lerp::kit::Tokens::ControlSize::Sm) * 0.5));
        }
    }

    if (m_searchField && !isHomeSplitState()) {
        const qreal fieldH = lerp::kit::Tokens::ControlSize::HeroBtn;
        const qreal rightPad = (m_mode == Mode::Apps) ? 48.0 : 16.0;
        m_searchField->setPosition(QPointF(panelX + 50.0, panelY + (kHeaderH - fieldH) * 0.5));
        m_searchField->setFixedWidth(std::max<qreal>(120.0, m_panelCurW - 50.0 - rightPad));
        m_searchField->setHeight(fieldH);
    }

    update();
}

void SpotlightWindow::applyCrossfade() {
    if (m_homeGroup) {
        m_homeGroup->setOpacity(m_homeOpacity);
        m_homeGroup->setVisible(m_homeOpacity > 0.001);
    }
    if (m_resultsCard) {
        m_resultsCard->setOpacity(m_resultsOpacity);
        m_resultsCard->setVisible(m_resultsOpacity > 0.001);
    }
    if (m_appsCard) {
        const bool wasVis = m_appsCard->isVisible();
        const bool nowVis = m_appsOpacity > 0.001;
        m_appsCard->setOpacity(m_appsOpacity);
        m_appsCard->setVisible(nowVis);
        if (nowVis && !wasVis && m_appsCatRow) {
            m_appsCatRow->relayout(true);
        }
    }
    if (m_panelGroup) {
        const bool anyPanel = !isHomeSplitState() || m_resultsOpacity > 0.001 || m_appsOpacity > 0.001;
        m_panelGroup->setVisible(anyPanel);
    }
    update();
}

qreal SpotlightWindow::anchoredX(qreal w) const noexcept {
    const qreal pad = static_cast<qreal>(kSurfacePadX) * 0.5;
    if (m_anchorHAlign < 0) return std::round(std::min<qreal>(pad, std::max<qreal>(0.0, m_winWidth - w)));
    if (m_anchorHAlign > 0) return std::round(std::max<qreal>(0.0, static_cast<qreal>(m_winWidth) - w - pad));
    return std::round((static_cast<qreal>(m_winWidth) - w) * 0.5);
}

qreal SpotlightWindow::anchoredY(qreal h) const noexcept {
    if (m_anchorBottom) {
        return std::round(std::max<qreal>(0.0, static_cast<qreal>(m_contentHeight) - h));
    }
    return 0.0;
}

void SpotlightWindow::updateInputRegion() {
    QRegion region;
    if (isHomeSplitState()) {
        const int homeOffsetX = static_cast<int>(std::lround(anchoredX(static_cast<qreal>(m_homeW))));
        const int homeOffsetY = m_stageTopPad + static_cast<int>(std::lround(anchoredY(kHeaderH)));
        const int hInt = static_cast<int>(std::lround(kHeaderH));
        if (m_splitMorphActive) {
            region = QRegion(homeOffsetX, homeOffsetY, m_homeW, hInt);
        } else {
            const int restPillW = static_cast<int>(std::lround(static_cast<qreal>(m_homeW) - 4.0 * kNavPitch));
            const int gapInt = static_cast<int>(std::lround(kNavGap));
            const int pitchInt = static_cast<int>(std::lround(kNavPitch));
            region = QRegion(homeOffsetX, homeOffsetY, restPillW, hInt);
            for (int i = 0; i < kHomeCircleCount; ++i) {
                const int cx = homeOffsetX + restPillW + gapInt + i * pitchInt;
                region += QRegion(cx, homeOffsetY, hInt, hInt, QRegion::Ellipse);
            }
        }
    } else {
        // Cover both animated and target bounds so compositor input-region damage never clips transitions.
        const qreal w = std::max(m_panelCurW, m_panelTargetW);
        const qreal h = std::max(m_panelCurH, m_panelTargetH);
        const int x = static_cast<int>(std::floor(anchoredX(w)));
        const int y = m_stageTopPad + static_cast<int>(std::floor(anchoredY(h)));
        region = QRegion(x, y,
                         static_cast<int>(std::ceil(w)),
                         static_cast<int>(std::ceil(h)));
    }
    if (region != m_lastInputRegion) {
        m_lastInputRegion = region;
        setInputMaskRegion(region);
    }
}

void SpotlightWindow::deactivateAllBackdrops() {
    deactivateGlass(m_panelBackdrop, m_panelFallbackBg);
    deactivateGlass(m_homePillBackdrop, m_homePillFallback);
    for (HomeCircleUi& c : m_homeCircles) {
        deactivateGlass(c.backdrop, c.fallbackBg);
    }
}

void SpotlightWindow::stopAnimationsForReduceMotion() {
    if (!isReduceMotion()) return;
    if (isClosingOverlay()) {
        finishClose();
        return;
    }
    if (m_transition && m_transition->isRunning()) {
        m_transition->snap(m_open ? 1.0 : 0.0);
    }
    if (m_splitMorphActive || (m_splitAnim && m_splitAnim->state() == QAbstractAnimation::Running)) {
        stopSplitMorph(true);
    }
    if (m_panelSizeAnim && m_panelSizeAnim->state() == QAbstractAnimation::Running) {
        m_panelSizeAnim->stop();
        m_panelCurW = m_panelTargetW;
        m_panelCurH = m_panelTargetH;
        m_panelCurR = m_panelTargetR;
        applyPanelGeometry();
    }
    if (m_crossfadeAnim && m_crossfadeAnim->state() == QAbstractAnimation::Running) {
        m_crossfadeAnim->stop();
        m_homeOpacity = m_homeOpacityTarget;
        m_resultsOpacity = m_resultsOpacityTarget;
        m_appsOpacity = m_appsOpacityTarget;
        applyCrossfade();
    }
}

void SpotlightWindow::applySurfaceConfig(QScreen* screen) {
    const EdgeMargins edges = overlayEdgeMargins(m_ctx, screen);
    const int screenW = (screen && screen->size().width() > 0) ? screen->size().width() : 1536;
    const int screenH = (screen && screen->size().height() > 0) ? screen->size().height() : 864;

    const OverlayAnchor anchor = m_ctx.panels
        ? m_ctx.panels->overlayLayout().launcherAnchor
        : OverlayAnchor::Center;
    const bool isBottom = (anchor == OverlayAnchor::BottomStart
                           || anchor == OverlayAnchor::BottomCenter
                           || anchor == OverlayAnchor::BottomEnd);
    m_anchorBottom = isBottom;
    if (anchor == OverlayAnchor::TopStart || anchor == OverlayAnchor::BottomStart) {
        m_anchorHAlign = -1;
    } else if (anchor == OverlayAnchor::TopEnd || anchor == OverlayAnchor::BottomEnd) {
        m_anchorHAlign = 1;
    } else {
        m_anchorHAlign = 0;
    }

    m_homeW = std::min(kHomeTotalWidth, std::max(380, screenW - 48));
    m_appsGridW = std::min(kAppsWindowWidth, std::max(m_homeW, screenW - 48));
    const int screenAnchorY = std::max(
        edges.top + 16,
        std::min(static_cast<int>(std::lround(static_cast<qreal>(screenH) * 0.24)), (screenH - 542) / 2));
    const int winTop = std::max(0, screenAnchorY - 28);
    m_stageTopPad = isBottom ? 24 : (screenAnchorY - winTop);

    m_winWidth = std::min(screenW, m_appsGridW + kSurfacePadX);
    m_contentHeight = std::min(kAppsWindowHeight, std::max(360, screenH - edges.top - edges.bottom - 48));
    m_winHeight = m_contentHeight + m_stageTopPad + (isBottom ? 0 : 24);
    if (m_stage) m_stage->setTransformOrigin(isBottom ? QQuickItem::Bottom : QQuickItem::Top);
    resize(m_winWidth, m_winHeight);

    lerp::kit::LayerSurfaceConfig cfg;
    cfg.layer = lerp::kit::LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = QStringLiteral("lerp-spotlight");
    cfg.screenName = screen ? screen->name() : QString();
    if (anchor == OverlayAnchor::Center) {
        cfg.anchorTop = true;
        cfg.anchorBottom = false;
        cfg.anchorLeft = false;
        cfg.anchorRight = false;
        cfg.marginTop = winTop;
    } else {
        applyAnchoredLayer(cfg, anchor, edges, 10, 10);
    }
    cfg.exclusiveZone = -1;
    cfg.keyboard = lerp::kit::LayerSurfaceConfig::KeyboardMode::Exclusive;
    cfg.explicitSize = QSize(m_winWidth, m_winHeight);
    setLayerConfig(cfg);
}

void SpotlightWindow::syncTheme() {
    m_pal = currentPalette();

    if (m_homeSearchGlyph) m_homeSearchGlyph->setColor(m_pal.fg2);
    if (m_resultsHeaderGlyph) m_resultsHeaderGlyph->setColor(m_pal.fg2);
    if (m_resultsDivider) m_resultsDivider->setCustomBackground(m_pal.sep, 0.0);
    if (m_resultsEmptyLabel) m_resultsEmptyLabel->setCustomColor(m_pal.fg2);
    if (m_appsHeaderGlyph) m_appsHeaderGlyph->setColor(m_pal.fg2);
    if (m_appsDotsGlyph) m_appsDotsGlyph->setColor(m_pal.fg2);
    if (m_appsDivider) m_appsDivider->setCustomBackground(m_pal.sep, 0.0);
    if (m_appsSuggestedSepLine) m_appsSuggestedSepLine->setCustomBackground(m_pal.sep, 0.0);
    if (m_appsEmptyLabel) m_appsEmptyLabel->setCustomColor(m_pal.fg2);

    styleSearchField();
    updateHomeCircleVisuals();
    updateCategoryPillVisuals();
    updateAppsDotsVisuals();
    updateSelectionVisuals();
    updateAppTileVisuals();
    updateAppListVisuals();
    stopAnimationsForReduceMotion();
    syncLayout();
}

void SpotlightWindow::styleSearchField() {
    if (!m_searchField) return;
    m_searchField->setBorderless(true);
    m_searchField->setFontSize(lerp::kit::Tokens::Type::TitleLg);
    m_searchField->setCustomTextColor(m_pal.fg);
    m_searchField->setCustomPlaceholderColor(m_pal.fg2);
}

void SpotlightWindow::updateSearchPlaceholder() {
    if (!m_searchField) return;
    switch (m_mode) {
    case Mode::All:
        m_searchField->setPlaceholder(m_homeHoverLabel.isEmpty() ? QStringLiteral("Spotlight Search") : m_homeHoverLabel);
        break;
    case Mode::Apps:
        m_searchField->setPlaceholder(QStringLiteral("Applications"));
        break;
    case Mode::Files:
        m_searchField->setPlaceholder(QStringLiteral("Files"));
        break;
    case Mode::Actions:
        m_searchField->setPlaceholder(QStringLiteral("Actions"));
        break;
    case Mode::Clipboard:
        m_searchField->setPlaceholder(QStringLiteral("Clipboard"));
        break;
    case Mode::Emoji:
        m_searchField->setPlaceholder(QStringLiteral("Emoji"));
        break;
    }
}

SpotlightWindow::Mode SpotlightWindow::parseMode(const QString& name) const noexcept {
    const QString low = name.trimmed().toLower();
    if (low == QLatin1String("apps") || low == QLatin1String("applications")) return Mode::Apps;
    if (low == QLatin1String("files") || low == QLatin1String("file")) return Mode::Files;
    if (low == QLatin1String("actions") || low == QLatin1String("action")) return Mode::Actions;
    if (low == QLatin1String("clipboard") || low == QLatin1String("clip")) return Mode::Clipboard;
    if (low == QLatin1String("emoji")) return Mode::Emoji;
    return Mode::All;
}

bool SpotlightWindow::isHomeSplitState() const noexcept {
    if (m_mode != Mode::All) return false;
    const QString q = m_searchField ? m_searchField->text().trimmed() : QString();
    return q.isEmpty();
}

void SpotlightWindow::openOn(QScreen* screen, const QString& initialMode) {
    if (m_ctx.settings && !m_ctx.settings->spotlight().spotlightEnabled.get()) {
        if (m_open || isVisible()) closeOverlay();
        return;
    }
    const bool wasVisible = isVisible();
    const bool wasMidClose = isClosingOverlay() && wasVisible;
    const bool alreadyOpen = m_open && !wasMidClose && wasVisible;
    const qreal resumeT = wasMidClose ? motion::clamp01(m_transition->value()) : (alreadyOpen ? 1.0 : 0.0);

    if (m_splitAnim) m_splitAnim->stop();
    if (m_panelSizeAnim) m_panelSizeAnim->stop();
    if (m_crossfadeAnim) m_crossfadeAnim->stop();
    if (m_hoverClearTimer) m_hoverClearTimer->stop();
    for (HomeCircleUi& c : m_homeCircles) c.hovered = false;

    QScreen* targetScreen = resolveTargetScreen(screen);
    m_screen = targetScreen;
    ensureAppsLoaded();
    rebuildSuggestedApps();
    m_filesScanned = false;
    m_files.clear();

    const VisualState prevState = alreadyOpen ? m_visualState : VisualState::None;
    const Mode prevMode = m_lastVisualMode;

    m_mode = parseMode(initialMode);
    m_selectedCategory.clear();
    m_homeHoverLabel.clear();
    m_selectedIndex = -1;
    m_appsSelectedIndex = -1;
    m_catScrollX = 0.0;

    m_suppressTextSignal = true;
    if (m_searchField) m_searchField->clear();
    m_suppressTextSignal = false;
    updateSearchPlaceholder();
    m_open = true;

    openDismissLayer(targetScreen, QStringLiteral("lerp-spotlight-dismiss"));

    if (targetScreen) setScreen(targetScreen);
    applySurfaceConfig(targetScreen);

    m_visualState = prevState;
    m_lastVisualMode = prevMode;
    m_lastInputRegion = QRegion();

    const bool reduceMotion = isReduceMotion();
    if (alreadyOpen) {
        m_openT = 1.0;
    } else {
        m_openT = reduceMotion ? 1.0 : resumeT;
        if (isHomeSplitState() && !reduceMotion) {
            // Prime frame 0 as the full-width single pill so there is zero 4-circle flash before show().
            m_splitMorphActive = true;
            m_splitT = 0.0;
        } else {
            m_splitMorphActive = false;
            m_splitT = 1.0;
        }
    }

    syncTheme();
    refreshView();

    if (!alreadyOpen) {
        applyStageTransform();
    }

    if (!wasVisible) {
        show();
    }

    if (!alreadyOpen) {
        m_transition->open(reduceMotion, true);
        if (isHomeSplitState()) {
            startSplitMorph(true);
        }
    }
    updateInputRegion();

    requestActivate();
    if (m_searchField) {
        m_searchField->focusInput();
        QTimer::singleShot(30, this, [this]() {
            if (m_open && m_searchField) {
                requestActivate();
                m_searchField->focusInput();
            }
        });
    }
}

void SpotlightWindow::closeOverlay() {
    if (!m_open) {
        if (!isClosingOverlay() && isVisible()) {
            finishClose();
        }
        return;
    }
    m_open = false;
    m_homeHoverLabel.clear();
    if (m_hoverClearTimer) m_hoverClearTimer->stop();
    if (m_searchField) m_searchField->clearFocus();

    // Freeze current morph frame while fading out; finishClose() resets splitT = 1 once hidden.
    stopSplitMorph(false);
    if (m_panelSizeAnim) m_panelSizeAnim->stop();
    if (m_crossfadeAnim) m_crossfadeAnim->stop();
    for (HomeCircleUi& c : m_homeCircles) c.hovered = false;

    if (!isVisible()) {
        finishClose();
        return;
    }

    m_transition->close(isReduceMotion());
}

void SpotlightWindow::setMode(Mode mode, bool clearQuery) {
    const bool modeChanged = (m_mode != mode);
    m_mode = mode;
    if (modeChanged) {
        m_selectedCategory.clear();
        m_appsSelectedIndex = -1;
        m_selectedIndex = -1;
        m_catScrollX = 0.0;
        m_homeHoverLabel.clear();
        if (m_hoverClearTimer) m_hoverClearTimer->stop();
        for (int i = 0; i < kHomeCircleCount; ++i) {
            m_homeCircles[static_cast<size_t>(i)].hovered = false;
        }
    }
    if (clearQuery && m_searchField && !m_searchField->text().isEmpty()) {
        m_suppressTextSignal = true;
        m_searchField->clear();
        m_suppressTextSignal = false;
    }
    updateSearchPlaceholder();
    updateHomeCircleVisuals();
    updateCategoryPillVisuals();
    refreshView();
}

void SpotlightWindow::cycleMode(int delta) {
    constexpr int kModeCount = 6;
    const int cur = static_cast<int>(m_mode);
    const int next = (cur + delta + kModeCount) % kModeCount;
    setMode(static_cast<Mode>(next), false);
}

void SpotlightWindow::refreshView() {
    const VisualState prevState = m_visualState;

    if (m_mode == Mode::Apps) {
        refreshAppsGrid();
    } else {
        refreshResults();
    }

    const VisualState nextState = currentVisualState();
    m_visualState = nextState;
    m_lastVisualMode = m_mode;

    const bool canAnimate = m_open && prevState != VisualState::None && !isReduceMotion();

    if (nextState == VisualState::HomeSplit) {
        if (prevState != VisualState::HomeSplit && prevState != VisualState::None) {
            // Returning to Home Split (cleared query or left full mode): immediate 460ms linear split (0ms hold).
            if (m_panelSizeAnim) m_panelSizeAnim->stop();
            startSplitMorph(false);
            syncLayout(false);
            startCrossfade(1.0, 0.0, 0.0, canAnimate);
        } else {
            syncLayout(false);
            if (prevState == VisualState::None) {
                startCrossfade(1.0, 0.0, 0.0, false);
            }
        }
        return;
    }

    // Results or Apps panel state
    const bool fromHome = (prevState == VisualState::HomeSplit);
    if (fromHome) {
        stopSplitMorph(true);
        for (HomeCircleUi& c : m_homeCircles) {
            c.hovered = false;
        }
        m_panelCurW = static_cast<qreal>(m_homeW);
        m_panelCurH = kHeaderH;
        m_panelCurR = kHomeRadius;
    }

    syncLayout(false);

    const qreal targetW = (nextState == VisualState::AppsPanel && !m_appsListView)
        ? static_cast<qreal>(m_appsGridW)
        : static_cast<qreal>(m_homeW);
    const qreal targetH = (nextState == VisualState::AppsPanel)
        ? static_cast<qreal>(m_contentHeight)
        : static_cast<qreal>(m_resultsCardHeight);
    const qreal targetR = (nextState == VisualState::AppsPanel) ? kAppsCardRadius : kResultsCardRadius;

    startPanelSizeAnim(targetW, targetH, targetR, canAnimate);

    if (nextState != prevState) {
        const qreal resTo = (nextState == VisualState::ResultsPanel) ? 1.0 : 0.0;
        const qreal appsTo = (nextState == VisualState::AppsPanel) ? 1.0 : 0.0;
        startCrossfade(0.0, resTo, appsTo, canAnimate);
    }
}

void SpotlightWindow::updateHomeCircleVisuals() {
    const QColor hoverTint = m_pal.dark ? QColor(255, 255, 255, 28) : QColor(0, 0, 0, 20);
    for (HomeCircleUi& c : m_homeCircles) {
        if (c.hoverBg) c.hoverBg->setCustomBackground(c.hovered ? hoverTint : Qt::transparent, kHomeRadius);
        if (c.glyph) c.glyph->setColor(m_pal.fg);
    }
}

void SpotlightWindow::syncLayout(bool snapPanel) {
    if (m_stage) {
        m_stage->setPosition(QPointF(0.0, static_cast<qreal>(m_stageTopPad)));
        m_stage->setSize(QSizeF(static_cast<qreal>(m_winWidth), static_cast<qreal>(m_contentHeight)));
    }

    const qreal homeOffsetX = anchoredX(static_cast<qreal>(m_homeW));
    const qreal homeOffsetY = anchoredY(kHeaderH);

    if (m_homeGroup) {
        m_homeGroup->setPosition(QPointF(homeOffsetX, homeOffsetY));
        m_homeGroup->setSize(QSizeF(static_cast<qreal>(m_homeW), kHeaderH));
    }
    if (m_panelGroup) {
        m_panelGroup->setPosition(QPointF(0.0, 0.0));
        m_panelGroup->setSize(QSizeF(static_cast<qreal>(m_winWidth), static_cast<qreal>(m_contentHeight)));
    }

    if (isHomeSplitState()) {
        deactivateGlass(m_panelBackdrop, m_panelFallbackBg);
        applySplitMorph();
        applyCrossfade();
        applyStageTransform();
        updateInputRegion();
        return;
    }

    deactivateGlass(m_homePillBackdrop, m_homePillFallback);
    for (HomeCircleUi& c : m_homeCircles) {
        deactivateGlass(c.backdrop, c.fallbackBg);
    }

    if (m_mode == Mode::Apps) {
        const qreal targetW = m_appsListView
            ? static_cast<qreal>(m_homeW)
            : static_cast<qreal>(m_appsGridW);
        const qreal targetH = static_cast<qreal>(m_contentHeight);

        if (m_appsCard) {
            m_appsCard->setFixedWidth(targetW);
            m_appsCard->setFixedHeight(targetH);
        }
        if (m_appsHeader) {
            m_appsHeader->setImplicitWidth(targetW);
            m_appsHeader->setWidth(targetW);
        }
        if (m_appsDotsBg) {
            m_appsDotsBg->setPosition(QPointF(targetW - 40.0,
                                              (kAppsHeaderH - lerp::kit::Tokens::ControlSize::Sm) * 0.5));
        }
        if (m_appsCatClip) {
            m_appsCatClip->setImplicitWidth(targetW);
            m_appsCatClip->setWidth(targetW);
            if (m_appsCatWheelHit) m_appsCatWheelHit->setSize(QSizeF(targetW, kAppsCatRowH));
        }
        if (m_appsCatRow) {
            m_appsCatRow->relayout(true);
            const qreal rowW = m_appsCatRow->implicitWidth();
            m_appsCatRow->setSize(QSizeF(rowW, kCatPillH));
            m_appsCatRow->relayout(true);
            const qreal maxScroll = std::max<qreal>(0.0, rowW - targetW);
            m_catScrollX = std::clamp(m_catScrollX, 0.0, maxScroll);
            m_appsCatRow->setPosition(QPointF(-m_catScrollX, (kAppsCatRowH - kCatPillH) * 0.5));
        }
        if (m_appsScroll) {
            const qreal scrollH = std::max<qreal>(
                0.0, targetH - kAppsHeaderH - lerp::kit::Tokens::Border::Hairline - kAppsCatRowH - 6.0);
            m_appsScroll->setImplicitHeight(scrollH);
            m_appsScroll->setHeight(scrollH);
        }
        if (m_appsCard) m_appsCard->relayout(true);
        if (m_appsScroll) m_appsScroll->syncContentGeometry();

        if (snapPanel && (!m_panelSizeAnim || m_panelSizeAnim->state() != QAbstractAnimation::Running)) {
            m_panelCurW = targetW;
            m_panelCurH = targetH;
            m_panelCurR = kAppsCardRadius;
            m_panelTargetW = targetW;
            m_panelTargetH = targetH;
            m_panelTargetR = kAppsCardRadius;
        }
        applyPanelGeometry();
        applyCrossfade();
        applyStageTransform();
        updateInputRegion();
        return;
    }

    const int visibleRows = std::min<int>(static_cast<int>(m_results.size()), kMaxVisibleRows);
    const qreal resultsH = (visibleRows > 0)
        ? (static_cast<qreal>(visibleRows) * kRowHeight
           + static_cast<qreal>(std::max(0, visibleRows - 1)) * kRowGap
           + lerp::kit::Tokens::Space::Sm)
        : (kRowHeight + lerp::kit::Tokens::Space::Sm);

    const qreal rawH = kResultsHeaderH + lerp::kit::Tokens::Border::Hairline + resultsH;
    const int maxH = std::min(kMaxResultsHeight, m_contentHeight);
    m_resultsCardHeight = std::min(maxH, static_cast<int>(std::ceil(rawH)));

    const qreal targetW = static_cast<qreal>(m_homeW);
    const qreal targetH = static_cast<qreal>(m_resultsCardHeight);

    if (m_resultsHeader) {
        m_resultsHeader->setImplicitWidth(targetW);
        m_resultsHeader->setWidth(targetW);
    }
    if (m_resultsScroll) {
        const qreal scrollH = std::max<qreal>(
            0.0, targetH - kResultsHeaderH - lerp::kit::Tokens::Border::Hairline);
        m_resultsScroll->setImplicitHeight(scrollH);
        m_resultsScroll->setHeight(scrollH);
    }
    if (m_resultsCard) {
        m_resultsCard->setFixedWidth(targetW);
        m_resultsCard->setFixedHeight(targetH);
        m_resultsCard->relayout(true);
    }
    if (m_resultsScroll) m_resultsScroll->syncContentGeometry();

    if (snapPanel && (!m_panelSizeAnim || m_panelSizeAnim->state() != QAbstractAnimation::Running)) {
        m_panelCurW = targetW;
        m_panelCurH = targetH;
        m_panelCurR = kResultsCardRadius;
        m_panelTargetW = targetW;
        m_panelTargetH = targetH;
        m_panelTargetR = kResultsCardRadius;
    }
    applyPanelGeometry();
    applyCrossfade();
    applyStageTransform();
    updateInputRegion();
}

void SpotlightWindow::activateSelected() {
    if (m_mode == Mode::Apps) {
        if (m_filteredApps.empty()) return;
        const int idx = (m_appsSelectedIndex >= 0 && m_appsSelectedIndex < static_cast<int>(m_filteredApps.size()))
            ? m_appsSelectedIndex
            : 0;
        launchFilteredApp(idx);
        return;
    }
    if (m_selectedIndex >= 0 && m_selectedIndex < static_cast<int>(m_results.size())) {
        activateIndex(m_selectedIndex);
    }
}

QImage SpotlightWindow::cachedAppIcon(const InstalledApp& app, qreal logicalSize) {
    const int physPx = std::max(32, static_cast<int>(std::lround(logicalSize * std::max<qreal>(1.0, displayDpr()))));
    const QString key = app.id + u'@' + QString::number(physPx);
    if (const auto it = m_iconCache.constFind(key); it != m_iconCache.constEnd()) {
        return it.value();
    }
    QImage img = resolveAppIcon(app.icon, app.id, physPx, m_ctx.iconCache);
    m_iconCache.insert(key, img);
    return img;
}

void SpotlightWindow::keyPressEvent(QKeyEvent* ev) {
    if (!ev) return;
    if (!m_open) {
        ev->accept();
        return;
    }
    const Qt::KeyboardModifiers mods = ev->modifiers()
        & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier);
    if (m_searchField && m_searchField->dispatchKeyPress(ev->key(), mods)) {
        ev->accept();
        return;
    }
    OverlayWindowBase::keyPressEvent(ev);
}

void SpotlightWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    syncLayout();
}

} // namespace lerp::shell

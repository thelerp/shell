#include "surfaces/OsdWindow.hpp"

#include "platform/ShellSystemUtils.hpp"
#include "ui/ShellGlass.hpp"

#include <lerp/core/TypedSettings.h>
#include <lerp/kit/Declarative.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QEasingCurve>
#include <QExposeEvent>
#include <QPointer>
#include <QRegion>
#include <QResizeEvent>
#include <QScreen>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace lerp::shell {

namespace {

using namespace lerp::kit;
namespace T = lerp::kit::Tokens;

// Exact parity with mac/desktop/components/OsdWindow.qml
constexpr int kWinWidth = 288;
constexpr int kWinHeight = 96;
constexpr int kCapsuleWidth = 256;
constexpr int kCapsuleHeight = 67;
constexpr qreal kCapsuleRadius = kCapsuleHeight * 0.5;
constexpr qreal kGlyphX = 24.0;
constexpr qreal kGlyphSize = 24.0;
constexpr qreal kContentX = 62.0;
constexpr qreal kSegWidth = 5.0;
constexpr qreal kSegHeight = 4.0;
constexpr qreal kSegRadius = 2.0;
constexpr qreal kSegSpacing = 3.0;
constexpr qreal kBoostLabelH = 18.0;
constexpr int kAutoHideMs = 1500;
constexpr int kOpenCloseMs = 200;
constexpr int kSegAnimMs = 100;
constexpr qreal kClosedScale = 0.94;
constexpr double kMaxOverampVolume = 1.5;
constexpr double kBoostThreshold = 1.001;

// Accessibility visual alert overlay timings & opacity.
constexpr qreal kVisualAlertPeakOpacity = 0.22;
constexpr int kVisualAlertFadeInMs = 60;
constexpr int kVisualAlertFadeOutMs = 140;
constexpr int kVisualAlertReduceMotionMs = 120;
constexpr qint64 kVisualAlertCooldownMs = 250;

void hideRootGlass(GlassContainer* root) {
    if (!root) return;
    root->deactivate();
    if (auto* fb = root->surface().fallbackBg()) fb->setVisible(false);
}

QColor osdFgColor(bool dark, bool dimmed) {
    QColor fg = dark ? QColor(255, 255, 255) : QColor(0x1D, 0x1D, 0x1F);
    if (dimmed) fg.setAlphaF(0.45);
    return fg;
}

QColor osdTrackColor(bool dark) {
    return dark ? QColor(255, 255, 255, 56) : QColor(0, 0, 0, 41); // 0.22 dark / 0.16 light
}

} // namespace

// Lightweight click-through overlay window for accessibility visual alerts.
// Lazy-allocated on first alert, never steals focus or pointer input, and trims its
// EGL swapchain immediately on completion.
class VisualAlertWindow final : public ShellLayerWindow {
public:
    explicit VisualAlertWindow(const ShellContext& ctx, QWindow* parent = nullptr)
        : ShellLayerWindow(parent)
        , m_ctx(ctx) {
        (void)setWindowInputRegion(this, QRegion());
        m_veil = ui::Box().mount(contentItem());
        m_veil->setOpacity(0.0);

        m_pulseTimer.setSingleShot(true);
        connect(&m_pulseTimer, &QTimer::timeout, this, [this]() {
            if (m_veil) m_veil->setOpacity(0.0);
            if (isVisible()) hideAndTrim();
        });
    }

    ~VisualAlertWindow() override {
        m_pulseTimer.stop();
        if (m_veil) Motion::stop(m_veil, "motion_opacity");
    }

    void flash(QScreen* screen, const QRect& activeWindowRect, bool windowArea) {
        if (!screen || !m_veil) return;

        const QRect screenGeom = screen->geometry();
        if (!screenGeom.isValid() || screenGeom.isEmpty()) return;

        QRect localRect(QPoint(0, 0), screenGeom.size());
        bool useWindowBox = false;
        if (windowArea && activeWindowRect.isValid() && !activeWindowRect.isEmpty()
            && activeWindowRect.intersects(screenGeom)) {
            const QRect globalClamped = activeWindowRect.intersected(screenGeom);
            if (globalClamped.isValid() && !globalClamped.isEmpty()) {
                localRect = globalClamped.translated(-screenGeom.topLeft());
                useWindowBox = true;
            }
        }

        LayerSurfaceConfig cfg;
        cfg.layer = LayerSurfaceConfig::Layer::Overlay;
        cfg.layerNamespace = QStringLiteral("lerp-visual-alert");
        cfg.screenName = screen->name();
        cfg.exclusiveZone = -1;
        cfg.keyboard = LayerSurfaceConfig::KeyboardMode::None;

        QSize targetSize = screenGeom.size();
        if (useWindowBox) {
            cfg.anchorTop = true;
            cfg.anchorLeft = true;
            cfg.anchorBottom = false;
            cfg.anchorRight = false;
            cfg.marginTop = localRect.y();
            cfg.marginLeft = localRect.x();
            cfg.marginBottom = 0;
            cfg.marginRight = 0;
            cfg.explicitSize = localRect.size();
            targetSize = localRect.size();
        } else {
            cfg.anchorTop = true;
            cfg.anchorBottom = true;
            cfg.anchorLeft = true;
            cfg.anchorRight = true;
            cfg.marginTop = 0;
            cfg.marginBottom = 0;
            cfg.marginLeft = 0;
            cfg.marginRight = 0;
            cfg.explicitSize = screenGeom.size();
        }

        setScreen(screen);
        setLayerConfig(cfg);
        resize(targetSize);

        const qreal radius = useWindowBox ? T::Radius::Lg : T::Radius::None;
        m_veil->setPosition(QPointF(0.0, 0.0));
        m_veil->setSize(QSizeF(targetSize));
        m_veil->setCustomBackground(resolveColor(ColorRole::Text), radius);

        m_pulseTimer.stop();
        Motion::stop(m_veil, "motion_opacity");
        const std::uint64_t gen = ++m_flashGen;

        if (!isVisible()) show();
        (void)setWindowInputRegion(this, QRegion());

        if (policy::isReduceMotion(m_ctx)) {
            m_veil->setOpacity(kVisualAlertPeakOpacity);
            m_pulseTimer.start(kVisualAlertReduceMotionMs);
            return;
        }

        m_veil->setOpacity(0.0);
        QPointer<VisualAlertWindow> self(this);
        Motion::toOpacity(m_veil, kVisualAlertPeakOpacity, kVisualAlertFadeInMs, QEasingCurve::OutQuad,
                          [self, gen]() {
                              VisualAlertWindow* w = self.data();
                              if (!w || w->m_flashGen != gen || !w->m_veil) return;
                              Motion::toOpacity(w->m_veil, 0.0, kVisualAlertFadeOutMs, QEasingCurve::OutCubic,
                                                [self, gen]() {
                                                    VisualAlertWindow* w2 = self.data();
                                                    if (!w2 || w2->m_flashGen != gen) return;
                                                    if (w2->isVisible()) w2->hideAndTrim();
                                                });
                          });
    }

protected:
    void exposeEvent(QExposeEvent* ev) override {
        ShellLayerWindow::exposeEvent(ev);
        if (isExposed()) (void)setWindowInputRegion(this, QRegion());
    }

    void resizeEvent(QResizeEvent* ev) override {
        ShellLayerWindow::resizeEvent(ev);
        if (m_veil) m_veil->setSize(QSizeF(static_cast<qreal>(width()), static_cast<qreal>(height())));
    }

private:
    const ShellContext& m_ctx;
    FlexItem* m_veil = nullptr;
    QTimer m_pulseTimer;
    std::uint64_t m_flashGen = 0;
};

OsdWindow::OsdWindow(const ShellContext& ctx, QWindow* parent)
    : ShellLayerWindow(parent)
    , m_ctx(ctx) {
    resize(kWinWidth, kWinHeight);
    applySurfaceConfig(QString(), 0);
    // Full click-through: OSD must never intercept pointer events.
    (void)setWindowInputRegion(this, QRegion());

    const auto showTextOnly = computed(this, [show = m_showProgress]() { return !show.get(); });
    const auto fgRole = computed(this, [dim = m_dimmed]() {
        return dim.get() ? ColorRole::TextMuted : ColorRole::Text;
    });

    m_root = ui::GlassBox(kCapsuleRadius, QStringLiteral("liquid"))
                 .size(kCapsuleWidth, kCapsuleHeight)
                 .mount(contentItem());
    m_root->setTransformOrigin(QQuickItem::Center);
    m_root->setPosition(QPointF((kWinWidth - kCapsuleWidth) * 0.5, (kWinHeight - kCapsuleHeight) * 0.5));
    m_root->setOpacity(0.0);
    m_root->setScale(kClosedScale);
    m_root->deactivate();

    // Glyph positioned at exact x=24, vertically centered (24x24).
    m_glyph = ui::Glyph(m_glyphKind, kGlyphSize)
                  .level(m_glyphLevel)
                  .flag(m_glyphFlag)
                  .color(fgRole)
                  .z(2.0)
                  .mount(m_root);
    m_glyph->setPosition(QPointF(kGlyphX, (kCapsuleHeight - kGlyphSize) * 0.5));

    // 22 discrete pill segments starting at x=62, vertically centered.
    m_segmentsRow = new FlexItem(FlexDirection::Row, m_root);
    m_segmentsRow->setSpacing(kSegSpacing);
    m_segmentsRow->setAlign(FlexAlign::Center);
    m_segmentsRow->setZ(2.0);
    const qreal rowW = kSegmentCount * kSegWidth + (kSegmentCount - 1) * kSegSpacing;
    m_segmentsRow->setSize(QSizeF(rowW, kSegHeight));
    m_segmentsRow->setPosition(QPointF(kContentX, (kCapsuleHeight - kSegHeight) * 0.5));

    for (int i = 0; i < kSegmentCount; ++i) {
        auto* track = new FlexItem(FlexDirection::Row);
        track->setFixedWidth(kSegWidth);
        track->setFixedHeight(kSegHeight);
        track->setCornerCurve(CornerCurve::Circular);

        auto* fill = new FlexItem(FlexDirection::Row, track);
        fill->setSize(QSizeF(kSegWidth, kSegHeight));
        fill->setCornerCurve(CornerCurve::Circular);
        fill->setOpacity(0.0);

        m_segTracks[static_cast<std::size_t>(i)] = track;
        m_segFills[static_cast<std::size_t>(i)] = fill;
        m_segmentsRow->addChild(track, 0.0);
    }
    m_segmentsRow->relayout(true);

    // Boosted volume readout (105%..150%) shown cleanly above segments when overamplified.
    m_boostLabel = ui::Text(QString())
                       .font(T::Type::Label, QFont::DemiBold)
                       .align(TextAlign::Start)
                       .elide(TextElide::None)
                       .maxLines(1)
                       .color(ColorRole::Warning)
                       .z(2.0)
                       .mount(m_root);
    m_boostLabel->setFixedWidth(rowW);
    m_boostLabel->setHeight(kBoostLabelH);
    m_boostLabel->setVisible(false);

    // Text-only label for plugin OSDs (and capslock status) at x=62.
    m_pluginLabel = ui::Text(m_labelText)
                        .font(T::Type::Body, QFont::Medium)
                        .align(TextAlign::Start)
                        .elide(TextElide::Right)
                        .maxLines(1)
                        .visible(showTextOnly)
                        .color(fgRole)
                        .z(2.0)
                        .mount(m_root);
    m_pluginLabel->setFixedWidth(kCapsuleWidth - 80.0);
    m_pluginLabel->setPosition(QPointF(kContentX, (kCapsuleHeight - 22.0) * 0.5));
    m_pluginLabel->setHeight(22.0);

    m_hideTimer.setSingleShot(true);
    m_hideTimer.setInterval(kAutoHideMs);
    connect(&m_hideTimer, &QTimer::timeout, this, &OsdWindow::hideOsd);

    onTheme(this, [this]() { syncTheme(); }, /*fireImmediately=*/false);
    if (m_ctx.settings) {
        m_ctx.settings->bar().darkMode.observe(this, [this]() { syncTheme(); });
        auto& glassSec = m_ctx.settings->glass();
        glassSec.enabled.observe(this, [this]() { syncTheme(); });
        glassSec.reduceTransparency.observe(this, [this]() { syncTheme(); });
    }

    syncTheme();
    // Deliberately remain hidden on construction (zero idle EGL swapchain).
}

OsdWindow::~OsdWindow() {
    m_hideTimer.stop();
    m_visualAlert.reset();
    if (m_root) {
        Motion::stop(m_root, "osd_vis");
        Motion::stop(m_root, "osd_seg");
        m_root->deactivate();
    }
}

void OsdWindow::applySurfaceConfig(const QString& screenName, int screenHeight) {
    const int effH = screenHeight > 0 ? screenHeight : 720;
    const int marginBottom = std::max(16, static_cast<int>(std::lround(effH * 0.22 - kWinHeight * 0.5)));

    LayerSurfaceConfig cfg;
    cfg.layer = LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = QStringLiteral("lerp-osd");
    cfg.screenName = screenName;
    cfg.anchorTop = false;
    cfg.anchorBottom = true;
    cfg.anchorLeft = false;
    cfg.anchorRight = false;
    cfg.marginBottom = marginBottom;
    cfg.exclusiveZone = 0;
    cfg.keyboard = LayerSurfaceConfig::KeyboardMode::None;
    cfg.explicitSize = QSize(kWinWidth, kWinHeight);
    setLayerConfig(cfg);
}

void OsdWindow::syncTheme() {
    if (!m_root) return;
    const bool dark = policy::isDark(m_ctx);
    const QColor track = osdTrackColor(dark);
    const QColor fg = osdFgColor(dark, m_dimmed.peek());
    const QColor segFg = (m_boosted && !m_dimmed.peek()) ? resolveColor(ColorRole::Warning) : fg;
    for (int i = 0; i < kSegmentCount; ++i) {
        if (auto* t = m_segTracks[static_cast<std::size_t>(i)]) {
            t->setCustomBackground(track, kSegRadius);
        }
        if (auto* f = m_segFills[static_cast<std::size_t>(i)]) {
            f->setCustomBackground(segFg, kSegRadius);
        }
    }
    if (m_glyph) m_glyph->setColor(fg);
    if (m_boostLabel) m_boostLabel->setColorRole(ColorRole::Warning);
    if (m_pluginLabel) m_pluginLabel->setCustomColor(fg);

    if (isVisible()) {
        m_root->syncGlass(policy::isGlassEnabled(m_ctx),
                          policy::isReduceTransparency(m_ctx),
                          policy::palette(m_ctx));
    } else {
        hideRootGlass(m_root);
    }
}

void OsdWindow::updateSegments(double value, bool dimmed) {
    const bool dark = policy::isDark(m_ctx);
    const bool boosted = !dimmed && value > kBoostThreshold;
    const QColor fg = boosted ? resolveColor(ColorRole::Warning) : osdFgColor(dark, dimmed);
    const double fillValue = std::clamp(value, 0.0, 1.0);
    for (int i = 0; i < kSegmentCount; ++i) {
        const qreal op = std::clamp(fillValue * static_cast<double>(kSegmentCount) - static_cast<double>(i), 0.0, 1.0);
        if (auto* f = m_segFills[static_cast<std::size_t>(i)]) {
            f->setCustomBackground(fg, kSegRadius);
            f->setOpacity(op);
        }
    }
}

void OsdWindow::animateOpen() {
    if (!m_root) return;
    Motion::stop(m_root, "osd_vis");
    m_closing = false;
    m_showing = true;
    if (policy::isReduceMotion(m_ctx)) {
        m_root->setOpacity(1.0);
        m_root->setScale(1.0);
        return;
    }
    const qreal fromOp = isVisible() ? m_root->opacity() : 0.0;
    const qreal fromScale = isVisible() ? m_root->scale() : kClosedScale;
    QPointer<GlassContainer> root(m_root);
    Motion::animateScalar(m_root, "osd_vis", 0.0, 1.0, kOpenCloseMs, QEasingCurve::OutCubic,
                          [root, fromOp, fromScale](qreal t) {
                              if (!root) return;
                              root->setOpacity(fromOp + (1.0 - fromOp) * t);
                              root->setScale(fromScale + (1.0 - fromScale) * t);
                          });
}

void OsdWindow::animateClose() {
    if (!m_root || !isVisible() || m_closing) return;
    Motion::stop(m_root, "osd_vis");
    Motion::stop(m_root, "osd_seg");
    m_showing = false;
    m_closing = true;
    if (policy::isReduceMotion(m_ctx)) {
        m_closing = false;
        hideRootGlass(m_root);
        hideAndTrim();
        return;
    }
    const qreal fromOp = m_root->opacity();
    const qreal fromScale = m_root->scale();
    QPointer<OsdWindow> self(this);
    QPointer<GlassContainer> root(m_root);
    Motion::animateScalar(m_root, "osd_vis", 0.0, 1.0, kOpenCloseMs, QEasingCurve::OutCubic,
                          [root, fromOp, fromScale](qreal t) {
                              if (!root) return;
                              root->setOpacity(fromOp * (1.0 - t));
                              root->setScale(fromScale + (kClosedScale - fromScale) * t);
                          },
                          [self]() {
                              OsdWindow* w = self.data();
                              if (!w || !w->m_closing) return;
                              w->m_closing = false;
                              hideRootGlass(w->m_root);
                              if (w->isVisible()) w->hideAndTrim();
                          });
}

void OsdWindow::present(const QString& glyphKind,
                        const QString& labelText,
                        double progressValue,
                        bool showProgress,
                        bool dimmed,
                        qreal glyphLevel,
                        bool glyphFlag) {
    if (QScreen* targetScr = sys::focusedScreen(m_ctx.hypr)) {
        const int scrH = targetScr->size().height();
        if (targetScr->name() != m_currentScreenName || scrH != m_currentScreenH) {
            m_currentScreenName = targetScr->name();
            m_currentScreenH = scrH;
            setScreen(targetScr);
            applySurfaceConfig(m_currentScreenName, m_currentScreenH);
        }
    }

    const bool wasProgress = m_showProgress.peek();
    const double target = std::clamp(progressValue, 0.0, kMaxOverampVolume);
    const bool boosted = showProgress && !dimmed && target > kBoostThreshold;
    m_boosted = boosted;
    {
        BatchScope batch;
        m_glyphKind.set(glyphKind);
        m_glyphLevel.set(glyphLevel);
        m_glyphFlag.set(glyphFlag);
        m_dimmed.set(dimmed);
        m_showProgress.set(showProgress);
        m_labelText.set(labelText);
    }

    if (m_boostLabel) {
        m_boostLabel->setVisible(boosted);
        if (boosted) {
            const qreal stackH = kBoostLabelH + T::Space::Xs + kSegHeight;
            const qreal topY = (kCapsuleHeight - stackH) * 0.5;
            m_boostLabel->setPosition(QPointF(kContentX, topY));
            m_boostLabel->setText(QStringLiteral("%1%").arg(qRound(target * 100.0)));
        }
    }
    if (m_segmentsRow) {
        const qreal segY = boosted
            ? ((kCapsuleHeight - (kBoostLabelH + T::Space::Xs + kSegHeight)) * 0.5 + kBoostLabelH + T::Space::Xs)
            : ((kCapsuleHeight - kSegHeight) * 0.5);
        m_segmentsRow->setPosition(QPointF(kContentX, segY));
        m_segmentsRow->setVisible(showProgress);
    }
    if (m_pluginLabel) {
        m_pluginLabel->setVisible(!showProgress);
        m_pluginLabel->setText(labelText);
    }

    if (showProgress) {
        m_targetValue = target;
        const bool snap = !isVisible() || !wasProgress || policy::isReduceMotion(m_ctx);
        Motion::stop(m_root, "osd_seg");
        if (snap) {
            m_animValue = target;
            updateSegments(target, dimmed);
        } else {
            const double fromVal = m_animValue;
            QPointer<OsdWindow> self(this);
            Motion::animateScalar(m_root, "osd_seg", 0.0, 1.0, kSegAnimMs, QEasingCurve::OutCubic,
                                  [self, fromVal, target, dimmed](qreal t) {
                                      OsdWindow* w = self.data();
                                      if (!w) return;
                                      w->m_animValue = fromVal + (target - fromVal) * t;
                                      w->updateSegments(w->m_animValue, dimmed);
                                  });
        }
    }

    if (!isVisible()) show();
    syncTheme();
    (void)setWindowInputRegion(this, QRegion());
    animateOpen();
    m_hideTimer.start(kAutoHideMs);
}

void OsdWindow::showOsd(const QString& kind, double value, bool muted) {
    const QString normalized = kind.trimmed().toLower();
    const double maxVal = (normalized == QLatin1StringView("volume")) ? kMaxOverampVolume : 1.0;
    const double clamped = std::clamp(std::isfinite(value) ? value : 0.0, 0.0, maxVal);

    QString glyphKind;
    qreal glyphLevel = 3.0;
    double barTarget = muted ? 0.0 : clamped;
    bool showProgress = true;
    QString labelText;
    bool dimmed = muted;

    if (normalized == QLatin1StringView("volume")) {
        glyphKind = QStringLiteral("speaker");
        glyphLevel = sys::speakerGlyphLevel(clamped, muted);
    } else if (normalized == QLatin1StringView("mic")) {
        glyphKind = QStringLiteral("mic");
    } else if (normalized == QLatin1StringView("brightness")) {
        glyphKind = QStringLiteral("sun");
        glyphLevel = clamped > 0.5 ? 3.0 : 1.5;
    } else if (normalized == QLatin1StringView("keyboard")) {
        glyphKind = QStringLiteral("keyboard");
    } else if (normalized == QLatin1StringView("capslock")) {
        glyphKind = QStringLiteral("lock");
        const bool capsOn = !muted && (clamped > 0.5);
        showProgress = false;
        labelText = capsOn ? QStringLiteral("Caps Lock On") : QStringLiteral("Caps Lock Off");
        dimmed = !capsOn;
    } else {
        glyphKind = SystemGlyph::isKnownKind(normalized) ? normalized : QStringLiteral("dots");
    }

    present(glyphKind, labelText, barTarget, showProgress, dimmed, glyphLevel, muted);
}

void OsdWindow::showPluginOsd(const QString& icon, const QString& label, double value) {
    const QString trimmedIcon = icon.trimmed();
    const QString glyphKind = (!trimmedIcon.isEmpty() && SystemGlyph::isKnownKind(trimmedIcon))
        ? trimmedIcon
        : QStringLiteral("bolt");
    const bool showProgress = std::isfinite(value) && value >= 0.0;
    const double clamped = showProgress ? std::clamp(value, 0.0, 1.0) : 0.0;
    present(glyphKind, label, clamped, showProgress, /*dimmed=*/false);
}

void OsdWindow::hideOsd() {
    m_hideTimer.stop();
    animateClose();
}

void OsdWindow::flashVisualAlert(QScreen* screen, const QRect& activeWindowRect) {
    if (!m_ctx.settings || !m_ctx.settings->accessibility().visualAlerts.get()) {
        return;
    }
    if (m_visualAlertCooldown.isValid() && m_visualAlertCooldown.elapsed() < kVisualAlertCooldownMs) {
        return;
    }

    QScreen* targetScr = screen ? screen : sys::focusedScreen(m_ctx.hypr);
    if (!targetScr) return;

    m_visualAlertCooldown.restart();
    if (!m_visualAlert) {
        m_visualAlert = std::make_unique<VisualAlertWindow>(m_ctx);
    }
    const bool windowArea = m_ctx.settings->accessibility().visualAlertArea.get().trimmed().toLower()
        == QLatin1StringView("window");
    m_visualAlert->flash(targetScr, activeWindowRect, windowArea);
}

void OsdWindow::exposeEvent(QExposeEvent* ev) {
    ShellLayerWindow::exposeEvent(ev);
    if (isExposed()) (void)setWindowInputRegion(this, QRegion());
}

void OsdWindow::resizeEvent(QResizeEvent* ev) {
    ShellLayerWindow::resizeEvent(ev);
    if (m_root) {
        m_root->setPosition(QPointF((static_cast<qreal>(width()) - kCapsuleWidth) * 0.5,
                                    (static_cast<qreal>(height()) - kCapsuleHeight) * 0.5));
    }
}

} // namespace lerp::shell

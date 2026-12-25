#pragma once

#include "ShellContext.hpp"
#include "panels/PanelConfig.hpp"
#include "panels/PanelModule.hpp"
#include "platform/WallpaperContrast.hpp"
#include "surfaces/BarItems.hpp"
#include "ui/ShellGlass.hpp"
#include "ui/ShellWindow.hpp"

#include <QElapsedTimer>
#include <QPointer>
#include <QRegion>
#include <QTimer>

#include <array>
#include <functional>
#include <memory>
#include <vector>

class QEvent;
class QQuickItem;
class QResizeEvent;
class QScreen;
class QShowEvent;

namespace lerp::kit {
class FlexItem;
}

namespace lerp::shell {

class PanelWindow final : public ShellLayerWindow {
    Q_OBJECT

public:
    using ExclusiveZoneProbe = std::function<bool(const PanelConfig&, QScreen*)>;

    PanelWindow(const ShellContext& ctx,
                const PanelConfig& config,
                QScreen* screen,
                ExclusiveZoneProbe reserveProbe,
                QWindow* parent = nullptr);
    ~PanelWindow() override;

    [[nodiscard]] const PanelConfig& config() const noexcept { return m_cfg; }
    [[nodiscard]] QString screenName() const;
    [[nodiscard]] int reservedThicknessPx() const noexcept;
    [[nodiscard]] int visibleThicknessPx() const noexcept;
    [[nodiscard]] QRect capsuleRect() const noexcept { return m_capsuleRect; }

    void applyConfig(const PanelConfig& nextConfig);
    void refreshExclusiveZone();
    void refreshVisibility();

signals:
    void actionTriggered(const QString& action, QScreen* screen, const QPoint& anchorScreenLocal, PanelEdge edge);

protected:
    bool event(QEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;
    void showEvent(QShowEvent* ev) override;

private:
    enum SlotIndex : std::size_t { StartSlot = 0, CenterSlot = 1, EndSlot = 2 };

    template <typename Fn>
    void forEachModule(Fn&& fn) const {
        for (const auto& bucket : m_slots) {
            for (const auto& m : bucket) fn(*m);
        }
    }

    void buildScene();
    void rebuildModules();
    void bindServices();
    void syncLayerConfig();
    void deactivateGlass();
    void syncTheme();
    void syncHostStates();
    void layoutModules();
    void updateInputRegion();
    void refreshAdaptiveTone(bool resetHysteresis = false);
    void refreshMaximizeState();
    void updateAutoHideTarget(bool immediate = false);
    void stepHideAnimation();
    void syncHotCorner();
    void onHotCornerTriggered();

    [[nodiscard]] bool effectiveDarkTone() const noexcept;
    [[nodiscard]] bool effectiveFloating() const noexcept;
    [[nodiscard]] int effectiveEdgeMargin() const noexcept;
    [[nodiscard]] int effectiveCornerRadius() const noexcept;
    [[nodiscard]] int maxCrossOverflowPx() const noexcept;
    [[nodiscard]] bool anyModulePreventsAutoHide() const noexcept;
    [[nodiscard]] bool isWindowOverlapping() const;
    [[nodiscard]] bool isOccludedByFullscreen() const;
    [[nodiscard]] bool shouldAutoHideNow() const;
    [[nodiscard]] QPointF clampFittsPoint(const QPointF& pos) const noexcept;

    const ShellContext& m_ctx;
    PanelConfig m_cfg;
    QPointer<QScreen> m_screen;
    QString m_screenName;
    ExclusiveZoneProbe m_reserveProbe;

    GlassSurface m_glass;
    lerp::kit::FlexItem* m_surface = nullptr;
    lerp::kit::FlexItem* m_edgeDivider = nullptr;
    QQuickItem* m_contentLayer = nullptr;
    HotCornerSensor* m_hotCorner = nullptr;

    std::array<std::vector<std::unique_ptr<PanelModule>>, 3> m_slots;

    QTimer m_hideDelayTimer;
    QTimer m_unhideDelayTimer;
    QTimer m_hideAnimTimer;
    QTimer m_hotCornerTimer;
    QElapsedTimer m_animClock;
    QElapsedTimer m_hotCornerClock;
    qint64 m_hotCornerCooldownUntilMs = 0;

    bool m_pointerInside = false;
    bool m_maximizedFlush = false;
    bool m_lastReservedZone = false;
    contrast::SurfaceContrastTracker m_contrastTracker;
    bool m_barToneFallback = true;
    bool m_barTextDark = false;

    qreal m_hideProgress = 0.0;
    qreal m_hideTarget = 0.0;
    int m_lastCrossOverflow = 0;
    QRect m_capsuleRect;
    QRect m_unslidCapsuleRect;
    QRegion m_lastInputRegion;
};

} // namespace lerp::shell

#pragma once

#include "ShellContext.hpp"
#include "panels/PanelConfig.hpp"

#include <QRect>
#include <QRectF>
#include <QSize>
#include <QString>

#include <optional>
#include <utility>

class QScreen;

namespace lerp::shell {

class HyprClient;

// Shared edge-surface occlusion, monitor logical geometry, window-overlap detection,
// and auto-hide reveal-strip math used by PanelWindow, DockWindow, DesktopWindow, and SwitcherWindow.
namespace edge_vis {

// True when gaming mode is active or the screen's active workspace has a fullscreen window.
[[nodiscard]] bool isScreenOccluded(const ShellContext& ctx, const QString& screenName);

// Logical monitor bounding rectangle in compositor global coordinates (handles HiDPI scale cleanly).
[[nodiscard]] QRectF monitorLogicalBounds(const HyprClient* hypr,
                                          const QString& screenName,
                                          const QScreen* fallbackScreen = nullptr);

// Global bounding rectangle for a panel/dock band along any screen edge.
// When mainSpan (start, length) is set (e.g. FitContent capsule), restricts the check to that span.
[[nodiscard]] QRectF edgeBandGlobalRect(const QRectF& monBounds,
                                        PanelEdge edge,
                                        int thicknessPx,
                                        std::optional<std::pair<int, int>> mainSpan = std::nullopt) noexcept;

// True if any visible, non-minimized window on screenName's active workspace intersects globalBand.
[[nodiscard]] bool hasOverlappingWindow(const HyprClient* hypr,
                                        const QString& screenName,
                                        const QRectF& globalBand);

// Thin edge input strip rect for revealing an auto-hidden surface.
// When capsuleRect is valid, restricts the strip to capsuleRect's main-axis span.
[[nodiscard]] QRect edgeRevealStripRect(const QSize& winSize,
                                        PanelEdge edge,
                                        int stripPx,
                                        const QRect& capsuleRect = {}) noexcept;

} // namespace edge_vis

} // namespace lerp::shell

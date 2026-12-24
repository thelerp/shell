#pragma once

#include "ShellContext.hpp"
#include "panels/PanelConfig.hpp"

#include <lerp/kit/ShellSurface.hpp>

#include <QPoint>
#include <QSize>
#include <QString>

class QQuickItem;
class QScreen;

namespace lerp::shell {

struct EdgeMargins {
    int top = 0;
    int bottom = 0;
    int left = 0;
    int right = 0;
};

[[nodiscard]] EdgeMargins overlayEdgeMargins(const ShellContext& ctx, const QScreen* screen);

// Anchors an overlay surface to any of the 7 OverlayAnchor positions (ControlCenter,
// Notifications, Spotlight) with automatic panel clearance and stage transform origin.
void applyAnchoredLayer(lerp::kit::LayerSurfaceConfig& cfg,
                        OverlayAnchor anchor,
                        const EdgeMargins& edges,
                        int vGap,
                        int hGap,
                        QQuickItem* stageForOrigin = nullptr);

// Anchors a popup/popover surface adjacent to a panel on any of the 4 screen edges
// (BarPopoverWindow, PluginPanelWindow, PluginMenuWindow).
// Pass anchorLocal with negative coordinates when no pointer/button anchor is available.
void applyEdgePopoverLayer(lerp::kit::LayerSurfaceConfig& cfg,
                           PanelEdge edge,
                           const QPoint& anchorLocal,
                           const QSize& popupSize,
                           const QScreen* screen,
                           const EdgeMargins& edges,
                           int edgeMargin,
                           int gap,
                           QQuickItem* stageForOrigin = nullptr,
                           bool startAlignDefault = false,
                           int defaultEndMargin = -1);

// Configures a full-edge strip layer surface (PanelWindow, DockWindow).
void applyEdgeStripLayer(lerp::kit::LayerSurfaceConfig& cfg,
                         PanelEdge edge,
                         int thicknessPx,
                         int exclusiveZone,
                         const QString& screenName,
                         const QString& layerNamespace);

} // namespace lerp::shell

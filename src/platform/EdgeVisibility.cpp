#include "platform/EdgeVisibility.hpp"

#include "platform/HyprClient.hpp"
#include "platform/ShellSystemUtils.hpp"

#include <QScreen>

#include <algorithm>
#include <cmath>

namespace lerp::shell::edge_vis {

bool isScreenOccluded(const ShellContext& ctx, const QString& screenName) {
    if (ctx.gamingActive && ctx.gamingActive()) return true;
    const MonitorState* mon = sys::monitorForScreen(ctx.hypr, screenName);
    return mon && mon->activeWorkspaceHasFullscreen;
}

QRectF monitorLogicalBounds(const HyprClient* hypr,
                            const QString& screenName,
                            const QScreen* fallbackScreen) {
    if (const MonitorState* mon = sys::monitorForScreen(hypr, screenName);
        mon && mon->width > 0 && mon->height > 0) {
        const qreal sc = mon->scale > 0.1 ? mon->scale : 1.0;
        const qreal w = (fallbackScreen && fallbackScreen->size().width() > 0)
            ? static_cast<qreal>(fallbackScreen->size().width())
            : (static_cast<qreal>(mon->width) / sc);
        const qreal h = (fallbackScreen && fallbackScreen->size().height() > 0)
            ? static_cast<qreal>(fallbackScreen->size().height())
            : (static_cast<qreal>(mon->height) / sc);
        return QRectF(static_cast<qreal>(mon->x), static_cast<qreal>(mon->y), w, h);
    }
    if (fallbackScreen && fallbackScreen->size().isValid()) {
        const QRect g = fallbackScreen->geometry();
        return QRectF(static_cast<qreal>(g.x()), static_cast<qreal>(g.y()),
                      static_cast<qreal>(g.width()), static_cast<qreal>(g.height()));
    }
    return QRectF(0.0, 0.0, 1920.0, 1080.0);
}

QRectF edgeBandGlobalRect(const QRectF& monBounds,
                          PanelEdge edge,
                          int thicknessPx,
                          std::optional<std::pair<int, int>> mainSpan) noexcept {
    const qreal band = static_cast<qreal>(std::max(1, thicknessPx));
    const qreal mx = monBounds.x();
    const qreal my = monBounds.y();
    const qreal mw = monBounds.width();
    const qreal mh = monBounds.height();

    if (edge == PanelEdge::Top || edge == PanelEdge::Bottom) {
        const qreal sx = mainSpan ? (mx + static_cast<qreal>(mainSpan->first)) : mx;
        const qreal sw = mainSpan ? static_cast<qreal>(std::max(1, mainSpan->second)) : mw;
        const qreal sy = (edge == PanelEdge::Top) ? my : (my + mh - band);
        return QRectF(sx, sy, sw, band);
    }
    const qreal sy = mainSpan ? (my + static_cast<qreal>(mainSpan->first)) : my;
    const qreal sh = mainSpan ? static_cast<qreal>(std::max(1, mainSpan->second)) : mh;
    const qreal sx = (edge == PanelEdge::Left) ? mx : (mx + mw - band);
    return QRectF(sx, sy, band, sh);
}

bool hasOverlappingWindow(const HyprClient* hypr,
                          const QString& screenName,
                          const QRectF& globalBand) {
    if (!hypr || !globalBand.isValid()) return false;
    const MonitorState* mon = sys::monitorForScreen(hypr, screenName);
    if (!mon) return false;
    for (const WindowState& w : hypr->windows()) {
        if (w.minimized || w.width <= 0 || w.height <= 0 || !isWindowOnMonitorWorkspace(*mon, w)) continue;
        if (QRectF(w.x, w.y, w.width, w.height).intersects(globalBand)) return true;
    }
    return false;
}

QRect edgeRevealStripRect(const QSize& winSize,
                          PanelEdge edge,
                          int stripPx,
                          const QRect& capsuleRect) noexcept {
    const int w = std::max(0, winSize.width());
    const int h = std::max(0, winSize.height());
    if (w <= 0 || h <= 0) return {};
    const bool fit = capsuleRect.isValid() && !capsuleRect.isEmpty();

    if (edge == PanelEdge::Top || edge == PanelEdge::Bottom) {
        const int sh = std::clamp(stripPx, 1, h);
        const int x0 = fit ? std::clamp(capsuleRect.left(), 0, w) : 0;
        const int x1 = fit ? std::clamp(capsuleRect.left() + capsuleRect.width(), x0, w) : w;
        const int y = (edge == PanelEdge::Bottom) ? std::max(0, h - sh) : 0;
        return QRect(x0, y, std::max(0, x1 - x0), sh);
    }
    const int sw = std::clamp(stripPx, 1, w);
    const int y0 = fit ? std::clamp(capsuleRect.top(), 0, h) : 0;
    const int y1 = fit ? std::clamp(capsuleRect.top() + capsuleRect.height(), y0, h) : h;
    const int x = (edge == PanelEdge::Right) ? std::max(0, w - sw) : 0;
    return QRect(x, y0, sw, std::max(0, y1 - y0));
}

} // namespace lerp::shell::edge_vis

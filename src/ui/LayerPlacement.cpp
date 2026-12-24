#include "ui/LayerPlacement.hpp"

#include "ui/ShellGlass.hpp"

#include <QQuickItem>
#include <QScreen>

#include <algorithm>

namespace lerp::shell {

EdgeMargins overlayEdgeMargins(const ShellContext& ctx, const QScreen* screen) {
    const auto& probe = ctx.visibleEdgePx ? ctx.visibleEdgePx : ctx.reservedEdgePx;
    if (probe) {
        return {
            .top = probe(screen, static_cast<int>(PanelEdge::Top)),
            .bottom = probe(screen, static_cast<int>(PanelEdge::Bottom)),
            .left = probe(screen, static_cast<int>(PanelEdge::Left)),
            .right = probe(screen, static_cast<int>(PanelEdge::Right)),
        };
    }
    return {};
}

void applyAnchoredLayer(lerp::kit::LayerSurfaceConfig& cfg,
                        OverlayAnchor anchor,
                        const EdgeMargins& edges,
                        int vGap,
                        int hGap,
                        QQuickItem* stageForOrigin) {
    if (anchor == OverlayAnchor::Center) {
        cfg.anchorTop = false;
        cfg.anchorBottom = false;
        cfg.anchorLeft = false;
        cfg.anchorRight = false;
        cfg.marginTop = 0;
        cfg.marginBottom = 0;
        cfg.marginLeft = 0;
        cfg.marginRight = 0;
        if (stageForOrigin) stageForOrigin->setTransformOrigin(QQuickItem::Center);
        return;
    }

    const bool isBottom = (anchor == OverlayAnchor::BottomStart
                           || anchor == OverlayAnchor::BottomCenter
                           || anchor == OverlayAnchor::BottomEnd);
    const bool isStart = (anchor == OverlayAnchor::TopStart || anchor == OverlayAnchor::BottomStart);
    const bool isCenterH = (anchor == OverlayAnchor::TopCenter
                            || anchor == OverlayAnchor::BottomCenter);

    cfg.anchorTop = !isBottom;
    cfg.anchorBottom = isBottom;
    cfg.anchorLeft = isStart;
    cfg.anchorRight = !isStart && !isCenterH;

    if (cfg.anchorTop) cfg.marginTop = std::max(0, edges.top + vGap);
    if (cfg.anchorBottom) cfg.marginBottom = std::max(0, edges.bottom + vGap);
    if (cfg.anchorLeft) cfg.marginLeft = std::max(0, edges.left + hGap);
    if (cfg.anchorRight) cfg.marginRight = std::max(0, edges.right + hGap);

    if (stageForOrigin) {
        if (isBottom) {
            if (isStart) stageForOrigin->setTransformOrigin(QQuickItem::BottomLeft);
            else if (isCenterH) stageForOrigin->setTransformOrigin(QQuickItem::Bottom);
            else stageForOrigin->setTransformOrigin(QQuickItem::BottomRight);
        } else {
            if (isStart) stageForOrigin->setTransformOrigin(QQuickItem::TopLeft);
            else if (isCenterH) stageForOrigin->setTransformOrigin(QQuickItem::Top);
            else stageForOrigin->setTransformOrigin(QQuickItem::TopRight);
        }
    }
}

void applyEdgePopoverLayer(lerp::kit::LayerSurfaceConfig& cfg,
                           PanelEdge edge,
                           const QPoint& anchorLocal,
                           const QSize& popupSize,
                           const QScreen* screen,
                           const EdgeMargins& edges,
                           int edgeMargin,
                           int gap,
                           QQuickItem* stageForOrigin,
                           bool startAlignDefault,
                           int defaultEndMargin) {
    const int scrW = (screen && screen->size().width() > 0) ? screen->size().width() : 1920;
    const int scrH = (screen && screen->size().height() > 0) ? screen->size().height() : 1080;
    const int widthPx = std::max(1, popupSize.width());
    const int heightPx = std::max(1, popupSize.height());

    cfg.exclusiveZone = -1;
    cfg.explicitSize = QSize(widthPx, heightPx);

    if (edge == PanelEdge::Left || edge == PanelEdge::Right) {
        const bool isLeft = (edge == PanelEdge::Left);
        const int minY = edges.top + edgeMargin;
        const int maxY = std::max(minY, scrH - edges.bottom - heightPx - edgeMargin);
        cfg.anchorTop = true;
        cfg.anchorBottom = false;
        cfg.anchorLeft = isLeft;
        cfg.anchorRight = !isLeft;
        cfg.marginTop = (anchorLocal.y() >= 0)
            ? std::clamp(anchorLocal.y() - heightPx / 2, minY, maxY)
            : minY;
        if (isLeft) cfg.marginLeft = edges.left + gap;
        else cfg.marginRight = edges.right + gap;
        if (stageForOrigin) stageForOrigin->setTransformOrigin(isLeft ? QQuickItem::TopLeft : QQuickItem::TopRight);
        return;
    }

    const bool anchorBottom = (edge == PanelEdge::Bottom);
    cfg.anchorTop = !anchorBottom;
    cfg.anchorBottom = anchorBottom;
    if (anchorBottom) cfg.marginBottom = edges.bottom + gap;
    else cfg.marginTop = edges.top + gap;

    const int minLeft = edges.left + edgeMargin;
    const int minRight = edges.right + edgeMargin;
    if (startAlignDefault) {
        cfg.anchorLeft = true;
        cfg.anchorRight = false;
        const int maxLeft = std::max(minLeft, scrW - minRight - widthPx);
        cfg.marginLeft = (anchorLocal.x() >= 0)
            ? std::clamp(anchorLocal.x() - widthPx / 2, minLeft, maxLeft)
            : minLeft;
        if (stageForOrigin) {
            stageForOrigin->setTransformOrigin(anchorBottom ? QQuickItem::BottomLeft : QQuickItem::TopLeft);
        }
    } else {
        cfg.anchorLeft = false;
        cfg.anchorRight = true;
        const int maxRight = std::max(minRight, scrW - minLeft - widthPx);
        int rightMargin = (defaultEndMargin >= 0) ? std::max(minRight, defaultEndMargin) : minRight;
        if (anchorLocal.x() >= 0) {
            rightMargin = std::clamp(scrW - anchorLocal.x() - widthPx / 2, minRight, maxRight);
        }
        cfg.marginRight = rightMargin;
        if (stageForOrigin) {
            stageForOrigin->setTransformOrigin(anchorBottom ? QQuickItem::Bottom : QQuickItem::Top);
        }
    }
}

void applyEdgeStripLayer(lerp::kit::LayerSurfaceConfig& cfg,
                         PanelEdge edge,
                         int thicknessPx,
                         int exclusiveZone,
                         const QString& screenName,
                         const QString& layerNamespace) {
    const bool vert = isVerticalEdge(edge);
    cfg.layer = lerp::kit::LayerSurfaceConfig::Layer::Top;
    cfg.layerNamespace = layerNamespace;
    cfg.screenName = screenName;
    cfg.anchorTop = (edge == PanelEdge::Top) || vert;
    cfg.anchorBottom = (edge == PanelEdge::Bottom) || vert;
    cfg.anchorLeft = (edge == PanelEdge::Left) || !vert;
    cfg.anchorRight = (edge == PanelEdge::Right) || !vert;
    cfg.exclusiveZone = exclusiveZone;
    cfg.keyboard = lerp::kit::LayerSurfaceConfig::KeyboardMode::None;
    cfg.explicitSize = vert ? QSize(thicknessPx, 0) : QSize(0, thicknessPx);
}

} // namespace lerp::shell

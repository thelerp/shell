#pragma once

#include "ShellContext.hpp"
#include "panels/PanelConfig.hpp"
#include "panels/PanelManager.hpp"
#include "surfaces/BarItems.hpp"

#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRect>
#include <QRectF>
#include <QScreen>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>

namespace lerp::shell {

enum class ModuleSizePolicy : std::uint8_t {
    Fixed = 0,
    Shrinkable,
    Fill,
};

struct PanelHostState {
    QString panelId;
    QString screenName;
    QPointer<QScreen> screen;
    PanelEdge edge = PanelEdge::Top;
    FormFactor formFactor = FormFactor::Horizontal;
    int thicknessPx = 28;
    int spacingPx = 6;
    qreal hideProgress = 0.0;
    bool darkTone = false;
    bool floating = false;
    bool maximizedMode = false;
};

struct PanelModuleCallbacks {
    std::function<void()> onGeometryChanged;
    std::function<void()> onOverflowChanged;
    std::function<void()> onKeepVisibleChanged;
    std::function<void()> onRequestAnimationFrame;
    std::function<void(const QString& action, const QPoint& anchorScreenLocal, PanelEdge edge)> onAction;
};

// Computes accurate screen-local coordinates for an item inside a Wayland layer-shell panel
// by querying PanelManager's live resolved panel origin on demand.
[[nodiscard]] inline QPoint panelScreenLocalPos(const QQuickItem* item,
                                                const QPointF& localPos,
                                                const PanelHostState& host,
                                                const PanelManager* panels = nullptr) {
    if (!item) return {};
    const QPointF scenePos = item->mapToScene(localPos);
    const int x = qRound(scenePos.x());
    const int y = qRound(scenePos.y());
    const QQuickWindow* win = item->window();
    const QScreen* scr = host.screen ? host.screen.data() : (win ? win->screen() : nullptr);
    if (panels && !host.panelId.isEmpty()) {
        const QPoint origin = panels->panelOriginPx(host.panelId, scr);
        return QPoint(origin.x() + x, origin.y() + y);
    }
    int ox = 0;
    int oy = 0;
    if (win && scr) {
        if (host.edge == PanelEdge::Bottom) oy = std::max(0, scr->size().height() - win->height());
        else if (host.edge == PanelEdge::Right) ox = std::max(0, scr->size().width() - win->width());
    }
    return QPoint(ox + x, oy + y);
}

// Base unit hosted inside PanelWindow slots (start, center, end).
// Intrinsic visibility (m_intrinsicVisible) is strictly decoupled from layout clipping so
// transient narrow resizes can never permanently latch a module hidden.
class PanelModule : public QObject {
    Q_OBJECT

public:
    PanelModule(QString id, QObject* parent = nullptr)
        : QObject(parent), m_id(std::move(id)) {}
    ~PanelModule() override = default;

    [[nodiscard]] const QString& moduleId() const noexcept { return m_id; }
    [[nodiscard]] virtual QQuickItem* item() const = 0;
    [[nodiscard]] bool isModuleVisible() const noexcept { return m_intrinsicVisible; }
    [[nodiscard]] virtual ModuleSizePolicy sizePolicy() const noexcept { return ModuleSizePolicy::Fixed; }

    [[nodiscard]] virtual qreal preferredMainExtent(qreal crossAxisPx) const = 0;
    [[nodiscard]] virtual qreal minMainExtent() const noexcept { return 0.0; }

    void setClippedByLayout(bool clipped) {
        m_clippedByLayout = clipped;
        if (auto* it = item()) it->setVisible(m_intrinsicVisible && !m_clippedByLayout);
    }

    virtual void setBounds(const QRectF& rect) {
        if (auto* it = item()) {
            it->setPosition(rect.topLeft());
            it->setSize(rect.size());
        }
    }

    virtual void syncHostState(const PanelHostState& state) { m_host = state; }
    virtual void syncTheme(const BarPalette& pal, bool dark) {
        Q_UNUSED(pal);
        Q_UNUSED(dark);
    }

    // Optional hooks for rich interactive / overflowing modules (e.g., DockAppsModule).
    [[nodiscard]] virtual int crossOverflowPx() const noexcept { return 0; }
    [[nodiscard]] virtual QRect extraInputRect() const noexcept { return {}; }
    [[nodiscard]] virtual bool preventsAutoHide() const noexcept { return false; }
    [[nodiscard]] virtual bool handlesWindowEvents() const noexcept { return false; }
    virtual void handleWindowPointerMove(const QPointF&) {}
    virtual void handleWindowPointerLeave() {}
    virtual bool handleWindowPointerPress(const QPointF&, Qt::MouseButton) { return false; }
    virtual bool handleWindowPointerRelease(const QPointF&, Qt::MouseButton) { return false; }
    virtual void handleWindowDragMove(QDragMoveEvent*) {}
    virtual void handleWindowDragLeave(QDragLeaveEvent*) {}
    virtual void handleWindowDrop(QDropEvent*) {}
    virtual void handleWindowUngrab() {}
    virtual void handleWindowDprChanged() {}
    virtual void handleSurfaceCreated() {}
    virtual void handleSurfaceAboutToDestroy() {}
    virtual void onHostVisibilityChanged(bool) {}
    virtual bool onHostStepFrame() { return false; }

protected:
    bool setIntrinsicVisible(bool vis) {
        if (m_intrinsicVisible == vis) return false;
        m_intrinsicVisible = vis;
        if (auto* it = item()) it->setVisible(m_intrinsicVisible && !m_clippedByLayout);
        return true;
    }

    QString m_id;
    PanelHostState m_host;
    bool m_intrinsicVisible = true;
    bool m_clippedByLayout = false;
};

[[nodiscard]] std::unique_ptr<PanelModule> createPanelModule(const PanelModuleConfig& cfg,
                                                             const ShellContext& ctx,
                                                             QQuickItem* parentItem,
                                                             PanelModuleCallbacks callbacks);

} // namespace lerp::shell

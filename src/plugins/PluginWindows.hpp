#pragma once

#include "plugins/PluginTypes.hpp"
#include "ui/ShellWindow.hpp"

#include <QEasingCurve>
#include <QPoint>
#include <QPointer>
#include <QQuickItem>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QVector>

#include <functional>
#include <vector>

class QKeyEvent;
class QResizeEvent;
class QScreen;

namespace lerp::kit {
class Button;
class FlexItem;
class InteractiveArea;
class Label;
class ScrollView;
} // namespace lerp::kit

namespace lerp::shell::plugin {

// Shared base for managed plugin overlay surfaces (Panel, Menu, Overlay).
// Unifies stage animation, Liquid Glass sync, close-once notification, deferred vs
// synchronous content teardown, and multi-monitor screen-local coordinate conversion.
class PluginSurfaceWindowBase : public lerp::shell::OverlayWindowBase {
    Q_OBJECT

public:
    [[nodiscard]] const QString& pluginId() const noexcept { return m_pluginId; }

protected:
    PluginSurfaceWindowBase(const ShellContext& ctx, QString pluginId, bool useDismissLayer,
                            bool useGlass, std::function<void()> onCloseCallback,
                            QWindow* parent = nullptr);
    ~PluginSurfaceWindowBase() override;

    void initStage(QQuickItem::TransformOrigin origin, int openMs, QEasingCurve::Type openCurve,
                   int closeMs, QEasingCurve::Type closeCurve, qreal minScale = 1.0);
    void attachGlass(const QRectF& rect, qreal radius);
    void finishOpenSurface(bool resume, QQuickItem* focusItem = nullptr);
    void closeSurface();
    void stopTransitionAndNotify();
    void notifyClosedOnce();
    void syncGlass();
    void applyStageAnim(qreal t);
    void ensureManagedContent(QPointer<QQuickItem>& contentItem, QQuickItem* host,
                              const std::function<QQuickItem*(QQuickItem*)>& createFn);
    void destroyManagedContent(QPointer<QQuickItem>& contentItem, bool deferred);

    void onBeforeClose() override;
    void onFinishClose() override;
    virtual void onCleanupAfterClose() {}

    [[nodiscard]] static QScreen* findScreenByName(const QString& name);
    [[nodiscard]] static QPoint toScreenLocal(const QScreen* scr, int x, int y) noexcept;
    [[nodiscard]] static int screenEdgeMargin() noexcept;
    [[nodiscard]] static int barTopOffset(int barHeight) noexcept;
    [[nodiscard]] lerp::kit::LayerSurfaceConfig makeOverlayConfig(const QString& nsPrefix,
                                                                  const QScreen* scr) const;

    QString m_pluginId;
    QQuickItem* m_stage = nullptr;
    GlassSurface m_glass;
    bool m_useGlass = false;
    bool m_closeNotified = true;
    qreal m_stageMinScale = 1.0;
    std::function<void()> m_onCloseCallback;
    QVector<QPointer<QQuickItem>> m_deferredDestroys;
};

// Managed Liquid Glass panel surface for plugins declaring PluginKind::Panel.
class PluginPanelWindow final : public PluginSurfaceWindowBase {
    Q_OBJECT

public:
    struct Callbacks {
        std::function<QQuickItem*(QQuickItem* parent)> createContent;
        std::function<void(const QString& payload)> onOpen;
        std::function<void()> onClose;
    };

    PluginPanelWindow(const ShellContext& ctx, QString pluginId, PluginManifest manifest,
                      Callbacks callbacks, QWindow* parent = nullptr);
    ~PluginPanelWindow() override;

    void updateManifest(PluginManifest manifest);
    void openPanel(const QString& payload = {}, const SurfaceAnchor& anchor = {});
    void togglePanel(const QString& payload = {}, const SurfaceAnchor& anchor = {});
    void closePanel() { closeSurface(); }
    void destroyContent(bool deferred = false) { destroyManagedContent(m_contentItem, deferred); }

    [[nodiscard]] QQuickItem* pluginContent() const noexcept { return m_contentItem.data(); }

protected:
    void onAppearanceChanged() override;
    void onCleanupAfterClose() override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    [[nodiscard]] bool isPopoverStyle() const noexcept;
    [[nodiscard]] QScreen* resolveAnchorScreen(const SurfaceAnchor& anchor) const;
    [[nodiscard]] QSize resolvedPanelSize(const QScreen* target) const noexcept;
    void ensureChrome();
    void rebuildChromeHeader();
    void layoutChildren(qreal w, qreal h);
    void applySurfaceGeometry(QScreen* target, int widthPx, int heightPx);

    PluginManifest m_manifest;
    Callbacks m_callbacks;
    SurfaceAnchor m_anchor;
    qreal m_cornerRadius = 0.0;

    QQuickItem* m_headerHost = nullptr;
    lerp::kit::Label* m_titleLabel = nullptr;
    lerp::kit::Button* m_closeBtn = nullptr;
    lerp::kit::FlexItem* m_headerDivider = nullptr;
    QQuickItem* m_contentHost = nullptr;
    QPointer<QQuickItem> m_contentItem;
};

// Managed 264px-wide Liquid Glass menu surface for plugins declaring PluginKind::Menu.
class PluginMenuWindow final : public PluginSurfaceWindowBase {
    Q_OBJECT

public:
    struct Callbacks {
        std::function<void(const QString& payload)> onOpen;
        std::function<void()> onClose;
        std::function<void(const QString& itemId)> onSelect;
    };

    PluginMenuWindow(const ShellContext& ctx, QString pluginId, Callbacks callbacks,
                     QWindow* parent = nullptr);
    ~PluginMenuWindow() override;

    void openMenu(const QVector<PluginMenuItem>& items, const QString& payload = {},
                  const SurfaceAnchor& anchor = {});
    void refreshItems(const QVector<PluginMenuItem>& items);
    void closeMenu() { closeSurface(); }

protected:
    void onAppearanceChanged() override;
    void onCleanupAfterClose() override;
    void keyPressEvent(QKeyEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    struct RowUi {
        QString id;
        bool separator = false;
        bool enabled = true;
        lerp::kit::InteractiveArea* hit = nullptr;
        lerp::kit::FlexItem* hoverBg = nullptr;
        lerp::kit::Label* titleLbl = nullptr;
        lerp::kit::Label* subLbl = nullptr;
        lerp::kit::Icon* iconItem = nullptr;
        lerp::kit::SystemGlyph* glyphItem = nullptr;
        lerp::kit::Icon* checkIcon = nullptr;
    };

    struct PositionHint {
        bool hasX = false;
        bool hasY = false;
        bool screenLocal = false;
        int x = 0;
        int y = 0;
        int edge = -1;
        QString screenName;
    };

    [[nodiscard]] PositionHint parsePositionHint(const QString& payload, const SurfaceAnchor& anchor) const;
    [[nodiscard]] QScreen* resolveMenuScreen(const PositionHint& hint) const;
    [[nodiscard]] int maxMenuHeight(const QScreen* scr) const;
    [[nodiscard]] QString currentSelectedId() const;
    void clearRows();
    void rebuildContent(const QString& preserveSelectedId = {});
    void layoutMenuChildren(qreal w, qreal h);
    void updateRowHoverVisuals();
    void stepSelection(int delta);
    void activateRow(int index);
    void applySurfaceGeometry(int heightPx);

    Callbacks m_callbacks;
    QVector<PluginMenuItem> m_items;
    PositionHint m_posHint;
    int m_selectedIndex = -1;

    QQuickItem* m_body = nullptr;
    lerp::kit::ScrollView* m_scroll = nullptr;
    std::vector<RowUi> m_rows;
};

// Managed fullscreen Layer::Overlay surface for plugins declaring PluginKind::Overlay.
class PluginOverlayWindow final : public PluginSurfaceWindowBase {
    Q_OBJECT

public:
    struct Callbacks {
        std::function<QQuickItem*(QQuickItem* parent)> createContent;
        std::function<void(const QString& payload)> onOpen;
        std::function<void()> onClose;
    };

    PluginOverlayWindow(const ShellContext& ctx, QString pluginId, PluginManifest manifest,
                        Callbacks callbacks, QWindow* parent = nullptr);
    ~PluginOverlayWindow() override;

    void updateManifest(PluginManifest manifest) { m_manifest = std::move(manifest); }
    void openOverlay(const QString& payload = {});
    void closeOverlay() { closeSurface(); }
    void destroyContent(bool deferred = false) { destroyManagedContent(m_contentItem, deferred); }

    [[nodiscard]] QQuickItem* pluginContent() const noexcept { return m_contentItem.data(); }

protected:
    void onAppearanceChanged() override;
    void onCleanupAfterClose() override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    void syncContentSize();

    PluginManifest m_manifest;
    Callbacks m_callbacks;
    QQuickItem* m_contentHost = nullptr;
    QPointer<QQuickItem> m_contentItem;
};

} // namespace lerp::shell::plugin

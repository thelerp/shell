#pragma once

#include "ShellContext.hpp"
#include "overlays/OverlayUtils.hpp"
#include "platform/HyprClient.hpp"
#include "ui/ShellGlass.hpp"
#include "ui/ShellWindow.hpp"

#include <QImage>
#include <QRectF>
#include <QString>
#include <QVector>

#include <vector>

class QKeyEvent;
class QQuickItem;
class QResizeEvent;
class QScreen;

namespace lerp::kit {
class FlexItem;
class Icon;
class ImageView;
class Label;
} // namespace lerp::kit

namespace lerp::shell {

// Native C++23 Alt+Tab / Super+Tab Liquid Glass Window Switcher overlay.
// Lazy-allocated on first open; releases its swapchain immediately on close.
class SwitcherWindow : public OverlayWindowBase {
    Q_OBJECT

public:
    explicit SwitcherWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~SwitcherWindow() override;

    void openOrStep(QScreen* screen, int delta = 1);
    void commitSelection();
    void closeOverlay();

protected:
    void onAppearanceChanged() override;
    void onBeforeClose() override;
    void onFinishClose() override;
    void keyPressEvent(QKeyEvent* ev) override;
    void keyReleaseEvent(QKeyEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    struct TileView {
        InteractiveItem* hit = nullptr;
        lerp::kit::FlexItem* pill = nullptr;
        lerp::kit::ImageView* icon = nullptr;
        lerp::kit::Label* caption = nullptr;
        bool hovered = false;
    };

    void ensureBuilt();
    void clearTiles();
    void rebuildTiles();
    void stepSelection(int delta);
    void syncSurfaceAndLayout();
    void syncSelectionVisuals();
    void applyStageProgress(qreal t);
    void finishClose();

    bool m_built = false;
    int m_selected = 0;
    int m_scrollStart = 0;
    qreal m_tileW = 92.0;

    QVector<WindowState> m_windows;
    OverlayPalette m_pal;

    QQuickItem* m_stage = nullptr;
    GlassSurface m_glass;
    lerp::kit::Label* m_titleLabel = nullptr;
    std::vector<TileView> m_tiles;
};

// Native C++23 Mission Control Overview overlay (top Spaces strip + current-workspace window spread).
// Lazy-allocated on first open; releases its swapchain immediately on close.
class OverviewWindow : public OverlayWindowBase {
    Q_OBJECT

public:
    explicit OverviewWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~OverviewWindow() override;

    void openOn(QScreen* screen);
    void closeOverlay();

protected:
    void onAppearanceChanged() override;
    void onBeforeClose() override;
    void onFinishClose() override;
    void keyPressEvent(QKeyEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    struct MiniWindowView {
        QRectF relRect; // Normalized [0,1] bounds inside workspace monitor
        lerp::kit::FlexItem* frame = nullptr;
        lerp::kit::FlexItem* titleBar = nullptr;
        lerp::kit::ImageView* icon = nullptr;
    };

    struct WorkspaceCard {
        WorkspaceState workspace;
        InteractiveItem* hit = nullptr;
        lerp::kit::FlexItem* thumbBody = nullptr;
        lerp::kit::ImageView* wallImage = nullptr;
        lerp::kit::FlexItem* thumbRing = nullptr;
        lerp::kit::Label* titleLabel = nullptr;
        std::vector<MiniWindowView> miniWindows;
        bool hovered = false;
    };

    struct WindowCard {
        QString address;
        qreal aspect = 1.6;
        InteractiveItem* hit = nullptr;
        lerp::kit::FlexItem* bg = nullptr;
        lerp::kit::FlexItem* titleBar = nullptr;
        lerp::kit::ImageView* miniIcon = nullptr;
        lerp::kit::Label* titleLabel = nullptr;
        InteractiveItem* closeHit = nullptr;
        lerp::kit::FlexItem* closeBg = nullptr;
        lerp::kit::Icon* closeIcon = nullptr;
        lerp::kit::ImageView* heroIcon = nullptr;
        lerp::kit::Label* appLabel = nullptr;
        lerp::kit::Label* dimLabel = nullptr;
        bool hasDims = false;
        bool hovered = false;
        bool closeHovered = false;
    };

    void ensureBuilt();
    void clearCards();
    void refreshWallpaperThumb();
    void applyWallpaperThumbToCards();
    void refreshTitlesOrRebuild();
    void rebuildContent();
    void layoutAll();
    void syncCardVisuals();
    void stepSelection(int delta);
    void focusWindowAndClose(const QString& address);
    void switchWorkspaceAndClose(int wsId);
    void switchWorkspaceTargetAndClose(const WorkspaceState& ws);
    void applyStageProgress(qreal t);
    void finishClose();

    bool m_built = false;
    int m_activeWorkspaceId = 1;
    QString m_activeWorkspaceKey;
    int m_highestWorkspaceId = 1;
    int m_selectedCard = -1;
    int m_gridCols = 1;
    bool m_addWsHovered = false;

    QString m_wallpaperPath;
    QImage m_wallpaperThumb;
    QImage m_wallpaperFull;
    QVector<WindowState> m_windows;
    OverlayPalette m_pal;

    QQuickItem* m_stage = nullptr;
    lerp::kit::FlexItem* m_scrim = nullptr;
    lerp::kit::ImageView* m_bgWall = nullptr;
    InteractiveItem* m_bgDismiss = nullptr;
    lerp::kit::FlexItem* m_topShelf = nullptr;
    lerp::kit::FlexItem* m_shelfHairline = nullptr;
    InteractiveItem* m_addWsHit = nullptr;
    lerp::kit::FlexItem* m_addWsPeekCard = nullptr;
    lerp::kit::ImageView* m_addWsPeekWall = nullptr;
    lerp::kit::FlexItem* m_addWsBg = nullptr;
    lerp::kit::Icon* m_addWsIcon = nullptr;
    lerp::kit::Label* m_emptyLabel = nullptr;
    std::vector<WorkspaceCard> m_wsCards;
    std::vector<WindowCard> m_winCards;
};

} // namespace lerp::shell

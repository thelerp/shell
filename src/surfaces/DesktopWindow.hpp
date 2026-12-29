#pragma once

#include "ShellContext.hpp"
#include "platform/WallpaperContrast.hpp"
#include "surfaces/DesktopLayout.hpp"
#include "surfaces/DesktopSheets.hpp"
#include "surfaces/DesktopStateStore.hpp"
#include "ui/ShellWindow.hpp"

#include <QFileSystemWatcher>
#include <QHash>
#include <QImage>
#include <QPointF>
#include <QPointer>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

class QEvent;
class QHideEvent;
class QKeyEvent;
class QMouseEvent;
class QQuickItem;
class QResizeEvent;
class QScreen;

namespace lerp::kit {
class FlexItem;
class Icon;
class ImageView;
class Label;
class TextField;
} // namespace lerp::kit

namespace lerp::shell {

class ContextMenuWindow;

// Full-screen Layer::Bottom desktop file surface (~/Desktop) with right-to-left
// macOS-style column layout, drag-to-reposition, folder colors/badges, inline
// rename, Quick Look/Info/Customize/Link sheets, rubber-band marquee selection,
// full keyboard navigation, and automatic 4K swapchain reclamation while occluded.
class DesktopWindow : public ShellLayerWindow {
    Q_OBJECT

public:
    explicit DesktopWindow(const ShellContext& ctx, DesktopStateStore* state, QScreen* screen, QWindow* parent = nullptr);
    ~DesktopWindow() override;

    void setDockRectProvider(std::function<QRectF()> fn);

    // Re-evaluates fullscreen / gaming / desktop-icons occlusion and hides/shows
    // the window so SharedRhiRenderLoop frees the 4K swapchain while occluded.
    void updateOcclusion();

    // Reloads ~/Desktop entries and re-applies layout & persisted positions.
    void refreshDesktop();

    [[nodiscard]] QScreen* targetScreen() const noexcept { return m_targetScreen; }
    [[nodiscard]] QString screenName() const noexcept { return m_screenName; }
    [[nodiscard]] int itemCount() const noexcept { return static_cast<int>(m_tiles.size()); }
    [[nodiscard]] QStringList selectedPaths() const;

protected:
    bool event(QEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;
    void mousePressEvent(QMouseEvent* ev) override;
    void mouseMoveEvent(QMouseEvent* ev) override;
    void mouseReleaseEvent(QMouseEvent* ev) override;
    void mouseDoubleClickEvent(QMouseEvent* ev) override;
    void keyPressEvent(QKeyEvent* ev) override;

private:
    struct DesktopEntry {
        QString path;
        QString fileName;
        QString displayName;
        QString desktopIconName;
        QString mimeType;
        bool isDir = false;
        bool isApp = false;
        bool isLink = false;
        bool isImage = false;
    };

    struct TileVisual {
        DesktopEntry entry;
        QPointF placedPos;
        QRectF rect;
        lerp::kit::FlexItem* root = nullptr;
        lerp::kit::FlexItem* outerBorder = nullptr;
        lerp::kit::FlexItem* selBox = nullptr;
        lerp::kit::FlexItem* picShadow = nullptr;
        lerp::kit::FlexItem* picFrame = nullptr;
        lerp::kit::ImageView* iconImage = nullptr;
        lerp::kit::Label* badgeEmoji = nullptr;
        lerp::kit::Icon* badgeIcon = nullptr;
        lerp::kit::FlexItem* fallbackCard = nullptr;
        lerp::kit::FlexItem* labelPill = nullptr;
        lerp::kit::FlexItem* tagDot = nullptr;
        lerp::kit::Label* label = nullptr;
        QImage cachedIconImage;
        bool hasIcon = false;
    };

    struct PluginDesktopWidget;
    class EmptyDesktopCatcher;

    void resolveDesktopDir();
    void updateDirectoryWatch();
    void connectSettingsSignals();
    void updateKeyboardMode();

    [[nodiscard]] bool isPrimaryScreen() const noexcept;
    [[nodiscard]] bool desktopIconsEnabled() const noexcept;
    [[nodiscard]] desktop::Metrics currentMetrics() const noexcept;
    [[nodiscard]] desktop::LayoutContext currentLayoutContext() const;
    [[nodiscard]] bool isInteractiveOpen() const noexcept;
    [[nodiscard]] bool isSheetOpen() const noexcept;
    [[nodiscard]] bool isContextMenuOpen() const noexcept;

    void clearTiles();
    void clearPluginWidgets();
    void rebuildPluginWidgets();
    void layoutPluginWidgets();
    void syncPluginWidgetsTheme();
    [[nodiscard]] bool hitPluginWidget(const QPointF& pos) const noexcept;

    void populateTileIcon(int index, std::uint64_t generation);
    void populateFolderBadge(TileVisual& tile, int iconSize);
    [[nodiscard]] QImage resolveFolderImage(const QString& colorName, const QString& glyphValue, int physPx) const;
    void layoutTiles();
    void updateTileVisual(int index);
    void updateAllTileVisuals();
    void syncTheme();

    [[nodiscard]] int tileIndexAt(const QPointF& pos) const noexcept;
    [[nodiscard]] int tileIndexForPath(const QString& path) const noexcept;
    [[nodiscard]] QVector<int> selectedIndicesOrdered() const;
    [[nodiscard]] QStringList selectedDirPaths() const;
    [[nodiscard]] QStringList selectedFileNames() const;
    [[nodiscard]] desktop::SheetItemInfo makeSheetItemInfo(const TileVisual& tile) const;

    void openEntry(const DesktopEntry& entry) const;
    void openSelectedEntries() const;
    void openContextMenu(const QPointF& pos, int hitIndex);
    void openPreviewForTile(int index);
    void openQuickLookForTile(int index);
    void openCustomizeForDirs(const QStringList& dirs);
    void openLinkSheet();

    void beginInlineRename(int index);
    void commitInlineRename();
    void cancelInlineRename();
    void updateInlineRenameGeometry();

    void stepFocus(int dx, int dy);
    void cycleFocus(int delta);

    void createNewFolder();
    void moveSelectedToTrash();
    void duplicateSelected();
    void makeAliasesSelected();
    void compressSelected();
    void copySelectedPaths() const;
    void shareSelected();
    void movePathsIntoFolder(const QStringList& paths, const QString& folderPath);
    void combineEntries(const QString& firstPath, const QString& secondPath);
    void renamePath(const QString& oldPath, const QString& newName);
    void linkFolderPath(const QString& srcPath);
    void setFolderColorFor(const QStringList& dirs, const QString& colorName);
    void setFolderGlyphFor(const QStringList& dirs, const QString& glyphValue);

    void beginDrag(int hitIndex, const QPointF& pos);
    void updateDrag(const QPointF& pos);
    void finishDrag(const QPointF& pos);
    void cancelDrag();
    void cancelMarquee();
    void closeAllSheets(bool immediate = false);

    const ShellContext& m_ctx;
    DesktopStateStore* m_state = nullptr;
    QPointer<QScreen> m_targetScreen;
    QString m_screenName;
    QString m_desktopDir;
    std::function<QRectF()> m_dockRectProvider;

    QFileSystemWatcher m_watcher;
    QTimer m_refreshDebounce;
    QHash<QString, QPointF> m_layoutMap;

    QQuickItem* m_gridLayer = nullptr;
    QQuickItem* m_pluginWidgetsLayer = nullptr;
    lerp::kit::FlexItem* m_marqueeRect = nullptr;

    // Inline rename editor
    lerp::kit::FlexItem* m_renameBox = nullptr;
    lerp::kit::TextField* m_renameInput = nullptr;
    bool m_renameOpen = false;
    QString m_renamePath;
    QString m_renameOrigName;

    std::vector<TileVisual> m_tiles;
    std::vector<std::unique_ptr<PluginDesktopWidget>> m_pluginWidgets;
    std::unique_ptr<EmptyDesktopCatcher> m_emptyCatcher;
    std::unique_ptr<ContextMenuWindow> m_contextMenu;
    std::unique_ptr<desktop::DesktopSheetHost> m_sheets;

    QSet<QString> m_selectedPaths;
    QSet<QString> m_preMarqueeSelection;
    QString m_anchorPath;
    int m_focusIndex = -1;
    int m_hoveredIndex = -1;
    std::uint64_t m_generation = 0;

    // Pointer / drag / marquee state
    bool m_pickingFolder = false;
    bool m_trackingDrag = false;
    bool m_dragActive = false;
    bool m_trackingMarquee = false;
    bool m_marqueeActive = false;
    bool m_addMode = false;
    QPointF m_pressPos;
    QPointF m_dragDelta;
    QString m_pressedPath;
    QString m_collapsePath;
    QString m_dropPath;
    Qt::KeyboardModifiers m_pressMods = Qt::NoModifier;
    bool m_lastExclusiveKb = false;
    lerp::kit::LayerSurfaceConfig m_layerCfg;
    contrast::SurfaceContrastTracker m_contrastTracker;
    bool m_lightWallpaper = false;
    int m_lastWorkspaceId = -1;
};

} // namespace lerp::shell

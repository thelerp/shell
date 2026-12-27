#pragma once

#include "ShellContext.hpp"
#include "overlays/OverlayUtils.hpp"
#include "ui/ShellGlass.hpp"
#include "ui/ShellWindow.hpp"

#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>
#include <memory>
#include <unordered_set>

class QKeyEvent;
class QQuickItem;
class QResizeEvent;
class QScreen;

namespace lerp::kit {
class FlexItem;
class ImageView;
class Label;
class ScrollView;
class TextField;
} // namespace lerp::kit

namespace lerp::shell {

class CoalescedProcess;

class WallpaperWindow : public OverlayWindowBase {
    Q_OBJECT
public:
    explicit WallpaperWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~WallpaperWindow() override;

    void openOn(QScreen* screen);
    void closeOverlay();

protected:
    void onAppearanceChanged() override;
    bool handleEscape() override;
    void onBeforeClose() override;
    void onFinishClose() override;
    void keyPressEvent(QKeyEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    struct WallpaperEntry {
        QString path;
        QString canonicalPath;
        QString fileName;
        QString displayName;
        bool favorite = false;
    };

    struct CardRefs {
        QString path;
        QString canonicalPath;
        QString displayName;
        bool favorite = false;
        lerp::kit::FlexItem* bg = nullptr;
        lerp::kit::ImageView* img = nullptr;
        lerp::kit::FlexItem* captionBar = nullptr;
        lerp::kit::Label* captionLabel = nullptr;
        lerp::kit::FlexItem* ring = nullptr;
        lerp::kit::FlexItem* favBtn = nullptr;
        lerp::kit::Label* favLabel = nullptr;
        bool hovered = false;
        bool favHovered = false;
    };

    void buildUi();
    void applySurfaceConfig(QScreen* screen, const QSize& sz);
    void applyStageProgress(qreal t);
    void finishClose();
    void syncTheme();
    void syncGlass();
    void syncHeaderVisuals(const OverlayPalette& pal);
    void updateHintLabel(int shownCount, const OverlayPalette& pal);
    void loadFavoritesFromSettings();
    void scanWallpapers();
    void rebuildGallery();
    void updateCardVisual(int idx, const OverlayPalette& pal);
    void setSelectedIndex(int idx, bool ensureVisible);
    void moveSelection(int delta);
    void ensureCardVisible(int idx);
    void applySelected();
    void toggleSelectedFavorite();
    void toggleFavorite(const QString& path);
    void applyWallpaper(const QString& path);
    void pickFolder();
    void requestCardThumbnail(lerp::kit::ImageView* imgView, const QString& path,
                              const QString& canonicalPath, bool priority, std::uint64_t gen);
    [[nodiscard]] int computeColumns() const noexcept;
    [[nodiscard]] QString primaryWallpaperDir() const;
    [[nodiscard]] QString currentWallpaperPath() const;

    CoalescedProcess* m_folderProc = nullptr;

    QQuickItem* m_stage = nullptr;
    GlassSurface m_glass;
    lerp::kit::FlexItem* m_root = nullptr;
    lerp::kit::Label* m_titleLabel = nullptr;
    lerp::kit::FlexItem* m_pathBox = nullptr;
    lerp::kit::Label* m_pathLabel = nullptr;
    InteractiveItem* m_pathHit = nullptr;
    lerp::kit::FlexItem* m_chooseBtn = nullptr;
    lerp::kit::Label* m_chooseLabel = nullptr;
    InteractiveItem* m_chooseHit = nullptr;
    lerp::kit::TextField* m_searchField = nullptr;
    lerp::kit::Label* m_hintLabel = nullptr;
    lerp::kit::ScrollView* m_scroll = nullptr;

    QVector<WallpaperEntry> m_entries;
    QVector<CardRefs> m_cards;
    QStringList m_favorites;
    std::unordered_set<QString> m_favCanonicalSet;
    QString m_overrideDir;
    QString m_primaryDir;
    QString m_activePath;
    QString m_activeCanonical;
    QString m_filterQuery;
    QString m_statusError;
    qreal m_cardHeight = 150.0;
    int m_selectedIdx = 0;
    int m_lastColumns = 0;
    int m_lastGalleryWidth = 0;
    std::uint64_t m_galleryGen = 0;
    bool m_chooseHovered = false;
    bool m_pathHovered = false;
    bool m_pickingFolder = false;
    bool m_suppressFilter = false;
};

} // namespace lerp::shell

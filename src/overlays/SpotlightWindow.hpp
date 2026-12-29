#pragma once

#include "platform/SystemActions.hpp"
#include "ui/ShellWindow.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QRegion>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <functional>
#include <vector>

class QKeyEvent;
class QPauseAnimation;
class QQuickItem;
class QResizeEvent;
class QScreen;
class QSequentialAnimationGroup;
class QTimer;
class QVariantAnimation;

namespace lerp::kit {
class FlexItem;
class ImageItem;
class Label;
class ScrollView;
class TextField;
class ZStackItem;
} // namespace lerp::kit

namespace lerp::shell {

class EmojiGlyphItem;

class SpotlightWindow final : public OverlayWindowBase {
    Q_OBJECT
public:
    explicit SpotlightWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~SpotlightWindow() override;

    void openOn(QScreen* screen, const QString& initialMode = {});
    void closeOverlay();

signals:
    void actionTriggered(const QString& action);

protected:
    void onAppearanceChanged() override;
    void onBeforeClose() override;
    void onFinishClose() override;
    void keyPressEvent(QKeyEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    static constexpr int kAppsColumns = 7;
    static constexpr int kHomeCircleCount = 4;
    static constexpr int kMaxCategories = 9;

    enum class Mode { All = 0, Apps = 1, Files = 2, Actions = 3, Clipboard = 4, Emoji = 5 };
    enum class ResultKind { Math, App, File, Action, Clipboard, Emoji, PluginCommand, PluginSearch };
    enum class VisualState { None = 0, HomeSplit = 1, ResultsPanel = 2, AppsPanel = 3 };

    struct EmojiEntry {
        QString glyph;
        QString name;
        QString keywords;
    };

    struct FileEntry {
        QString name;
        QString fullPath;
        QString displayPath;
        qint64 modifiedMs = 0;
        bool isDir = false;
        bool isImage = false;
    };

    struct ResultItem {
        ResultKind kind = ResultKind::Action;
        QString title;
        QString subtitle;
        QString trailing;
        QString glyphKind;
        QString payload;
        QString imagePath;
        QString pluginId;
        QString pluginItemId;
        int appIndex = -1;
        qint64 clipId = 0;
        int score = 0;
    };

    struct HomeCircleUi {
        QQuickItem* container = nullptr;
        lerp::kit::BackdropBlur* backdrop = nullptr;
        lerp::kit::FlexItem* fallbackBg = nullptr;
        lerp::kit::FlexItem* hoverBg = nullptr;
        lerp::kit::SystemGlyph* glyph = nullptr;
        lerp::kit::InteractiveArea* hit = nullptr;
        bool hovered = false;
    };

    struct CategoryPillUi {
        lerp::kit::ZStackItem* root = nullptr;
        lerp::kit::FlexItem* pill = nullptr;
        lerp::kit::Label* label = nullptr;
        lerp::kit::InteractiveArea* hit = nullptr;
        QString category;
        bool hovered = false;
    };

    struct AppTileUi {
        lerp::kit::ZStackItem* root = nullptr;
        lerp::kit::FlexItem* bg = nullptr;
        lerp::kit::ImageItem* icon = nullptr;
        lerp::kit::FlexItem* fallbackBox = nullptr;
        lerp::kit::Label* fallbackInitial = nullptr;
        lerp::kit::Label* nameLabel = nullptr;
        lerp::kit::InteractiveArea* hit = nullptr;
        int appIndex = -1;
        int filteredIdx = -1;
        bool hovered = false;
    };

    struct AppGridRowUi {
        lerp::kit::FlexItem* row = nullptr;
        std::array<AppTileUi, kAppsColumns> tiles{};
    };

    struct AppListRowUi {
        lerp::kit::ZStackItem* root = nullptr;
        lerp::kit::FlexItem* bg = nullptr;
        lerp::kit::InteractiveArea* hit = nullptr;
        lerp::kit::ImageItem* icon = nullptr;
        lerp::kit::FlexItem* fallbackBox = nullptr;
        lerp::kit::Label* fallbackInitial = nullptr;
        lerp::kit::Label* nameLabel = nullptr;
        lerp::kit::Label* categoryLabel = nullptr;
        int filteredIdx = -1;
        bool hovered = false;
    };

    struct ResultRowUi {
        lerp::kit::ZStackItem* root = nullptr;
        lerp::kit::FlexItem* bg = nullptr;
        lerp::kit::InteractiveArea* hit = nullptr;
        lerp::kit::ImageItem* appIcon = nullptr;
        lerp::kit::FlexItem* badgeBox = nullptr;
        lerp::kit::SystemGlyph* glyph = nullptr;
        lerp::kit::Label* glyphText = nullptr;
        EmojiGlyphItem* emojiGlyph = nullptr;
        lerp::kit::Label* title = nullptr;
        lerp::kit::Label* subtitle = nullptr;
        lerp::kit::Label* trailing = nullptr;
    };

    void buildUi();
    void buildHomeSplitBar();
    void buildResultsCard();
    void buildAppsCard();
    AppTileUi makeAppTile(std::function<void(bool hovered)> onHover,
                          std::function<void()> onClick);
    void initAnimations();
    [[nodiscard]] bool analyticalGlassEnabled() const;
    [[nodiscard]] bool isClosingOverlay() const noexcept;
    [[nodiscard]] VisualState currentVisualState() const noexcept;
    void finishClose();
    void startSplitMorph(bool withHold);
    void stopSplitMorph(bool reset);
    void startPanelSizeAnim(qreal targetW, qreal targetH, qreal targetR, bool animate);
    void startCrossfade(qreal homeTo, qreal resultsTo, qreal appsTo, bool animate);
    void applyStageTransform();
    void applySplitMorph();
    void applyPanelGeometry();
    void applyCrossfade();
    void updateInputRegion();
    void deactivateAllBackdrops();
    void stopAnimationsForReduceMotion();
    void applySurfaceConfig(QScreen* screen);
    void syncTheme();
    void styleSearchField();
    void updateSearchPlaceholder();
    void setMode(Mode mode, bool clearQuery = false);
    void cycleMode(int delta);
    [[nodiscard]] Mode parseMode(const QString& name) const noexcept;
    [[nodiscard]] bool isHomeSplitState() const noexcept;
    void refreshView();
    void refreshResults();
    void refreshAppsGrid();
    void populateAllResults(const QString& query);
    void populateMathResult(const QString& query);
    void populateAppResults(const QString& query, int maxResults);
    void populateFileResults(const QString& query, int maxResults);
    void populateActionResults(const QString& query);
    void populatePluginSearchResults(const QString& query);
    void populateClipboardResults(const QString& query);
    void populateEmojiResults(const QString& query);
    void ensureAppsLoaded();
    void ensureEmojisLoaded();
    void ensureFilesScanned();
    void categorizeInstalledApps();
    void rebuildAppCategories();
    void rebuildSuggestedApps();
    [[nodiscard]] bool shouldShowSuggestedRow() const noexcept;
    void rebuildResultRows();
    ResultRowUi& ensureRowPool(size_t index);
    void populateAppTile(AppTileUi& tile, int appIndex, int filteredIdx);
    void rebuildAppsGrid();
    AppGridRowUi& ensureAppsRowPool(size_t rowIndex);
    void rebuildAppsList();
    AppListRowUi& ensureAppsListRowPool(size_t rowIndex);
    void toggleAppsViewMode();
    void updateHomeCircleVisuals();
    void updateCategoryPillVisuals();
    void updateAppsDotsVisuals();
    void updateAppTileVisuals();
    void updateAppListVisuals();
    void updateSelectionVisuals();
    [[nodiscard]] int clipThumbnailDim() const noexcept;
    void syncLayout(bool snapPanel = true);
    void scrollCategoryStrip(int wheelDeltaY);
    void ensureSelectedVisible();
    void ensureSelectedAppVisible();
    void moveSelection(int delta);
    void moveAppSelection(int delta);
    void activateIndex(int index);
    void activateSelected();
    void launchAppIndex(int appIndex);
    void launchFilteredApp(int filteredIdx);
    void executeSystemAction(const QString& actionId);
    void copyTextToClipboard(const QString& text);
    [[nodiscard]] QImage cachedAppIcon(const InstalledApp& app, qreal logicalSize);

    OverlayPalette m_pal;

    // Animated stage & state containers
    QQuickItem* m_stage = nullptr;
    QQuickItem* m_homeGroup = nullptr;
    QQuickItem* m_homePill = nullptr;
    QQuickItem* m_panelGroup = nullptr;

    // Motion controllers (exact Spotlight timing & metaball morph)
    QSequentialAnimationGroup* m_splitAnim = nullptr;
    QPauseAnimation* m_splitPause = nullptr;
    QVariantAnimation* m_splitProgress = nullptr;
    QVariantAnimation* m_panelSizeAnim = nullptr;
    QVariantAnimation* m_crossfadeAnim = nullptr;
    QTimer* m_hoverClearTimer = nullptr;

    qreal m_openT = 0.0;
    bool m_splitMorphActive = false;
    qreal m_splitT = 1.0;

    qreal m_panelFromW = 680.0;
    qreal m_panelFromH = 58.0;
    qreal m_panelFromR = 29.0;
    qreal m_panelCurW = 680.0;
    qreal m_panelCurH = 58.0;
    qreal m_panelCurR = 29.0;
    qreal m_panelTargetW = 680.0;
    qreal m_panelTargetH = 58.0;
    qreal m_panelTargetR = 29.0;

    qreal m_homeOpacityFrom = 1.0;
    qreal m_homeOpacityTarget = 1.0;
    qreal m_homeOpacity = 1.0;
    qreal m_resultsOpacityFrom = 0.0;
    qreal m_resultsOpacityTarget = 0.0;
    qreal m_resultsOpacity = 0.0;
    qreal m_appsOpacityFrom = 0.0;
    qreal m_appsOpacityTarget = 0.0;
    qreal m_appsOpacity = 0.0;

    VisualState m_visualState = VisualState::None;
    Mode m_lastVisualMode = Mode::All;
    QRegion m_lastInputRegion;

    // Shared glass surfaces (Home split pill + 4 circles, or unified Results/Apps panel)
    lerp::kit::BackdropBlur* m_homePillBackdrop = nullptr;
    lerp::kit::FlexItem* m_homePillFallback = nullptr;
    lerp::kit::SystemGlyph* m_homeSearchGlyph = nullptr;
    std::array<HomeCircleUi, kHomeCircleCount> m_homeCircles{};

    lerp::kit::BackdropBlur* m_panelBackdrop = nullptr;
    lerp::kit::FlexItem* m_panelFallbackBg = nullptr;

    // Shared borderless search input mounted over whichever header is active
    lerp::kit::TextField* m_searchField = nullptr;

    // Results / Files / Actions / Clipboard / Emoji card (680px wide)
    lerp::kit::FlexItem* m_resultsCard = nullptr;
    QQuickItem* m_resultsHeader = nullptr;
    lerp::kit::SystemGlyph* m_resultsHeaderGlyph = nullptr;
    lerp::kit::InteractiveArea* m_resultsBackHit = nullptr;
    lerp::kit::FlexItem* m_resultsDivider = nullptr;
    lerp::kit::ScrollView* m_resultsScroll = nullptr;
    lerp::kit::Label* m_resultsEmptyLabel = nullptr;
    quint64 m_clipThumbGen = 0;

    // Apps Grid card (792x560)
    lerp::kit::FlexItem* m_appsCard = nullptr;
    QQuickItem* m_appsHeader = nullptr;
    lerp::kit::SystemGlyph* m_appsHeaderGlyph = nullptr;
    lerp::kit::InteractiveArea* m_appsBackHit = nullptr;
    lerp::kit::FlexItem* m_appsDotsBg = nullptr;
    lerp::kit::SystemGlyph* m_appsDotsGlyph = nullptr;
    lerp::kit::InteractiveArea* m_appsDotsHit = nullptr;
    lerp::kit::FlexItem* m_appsDivider = nullptr;
    QQuickItem* m_appsCatClip = nullptr;
    lerp::kit::InteractiveArea* m_appsCatWheelHit = nullptr;
    lerp::kit::FlexItem* m_appsCatRow = nullptr;
    std::array<CategoryPillUi, kMaxCategories> m_appsCatPills{};
    lerp::kit::ScrollView* m_appsScroll = nullptr;
    lerp::kit::FlexItem* m_appsSuggestedWrap = nullptr;
    AppGridRowUi m_appsSuggestedRow{};
    lerp::kit::FlexItem* m_appsSuggestedSep = nullptr;
    lerp::kit::FlexItem* m_appsSuggestedSepLine = nullptr;
    lerp::kit::Label* m_appsEmptyLabel = nullptr;

    std::vector<ResultRowUi> m_rowPool;
    std::vector<ResultItem> m_results;
    std::vector<AppGridRowUi> m_appsRowPool;
    std::vector<AppListRowUi> m_appsListPool;
    std::vector<int> m_suggestedApps;
    std::vector<int> m_filteredApps;

    QVector<InstalledApp> m_apps;
    QElapsedTimer m_appsScanTimer;
    bool m_appsLoaded = false;
    QVector<QString> m_appCategories;
    QStringList m_availableCategories;
    QHash<QString, QImage> m_iconCache;
    QVector<EmojiEntry> m_emojis;
    QString m_emojiFontFamily;
    bool m_emojisLoaded = false;
    QVector<FileEntry> m_files;
    bool m_filesScanned = false;

    Mode m_mode = Mode::All;
    QString m_selectedCategory;
    QString m_homeHoverLabel;
    int m_selectedIndex = -1;
    int m_appsSelectedIndex = -1;
    int m_homeW = 680;
    int m_appsGridW = 792;
    int m_winWidth = 856;
    int m_contentHeight = 560;
    int m_stageTopPad = 28;
    int m_winHeight = 612;
    int m_resultsCardHeight = 58;
    qreal m_catScrollX = 0.0;
    [[nodiscard]] qreal anchoredX(qreal w) const noexcept;
    [[nodiscard]] qreal anchoredY(qreal h) const noexcept;

    bool m_anchorBottom = false;
    int m_anchorHAlign = 0; // -1 = start, 0 = center, +1 = end
    bool m_appsListView = false;
    bool m_appsDotsHovered = false;
    bool m_suppressTextSignal = false;
};

} // namespace lerp::shell

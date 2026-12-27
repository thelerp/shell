#pragma once

#include "overlays/ControlCenterLayout.hpp"
#include "plugins/PluginTypes.hpp"
#include "ui/ShellWindow.hpp"

#include <QHash>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <optional>

class QResizeEvent;
class QScreen;

namespace lerp::shell {

class ControlCenterGalleryWindow;
namespace cc_internal {
struct GlassTileShell;
}

class ControlCenterWindow final : public OverlayWindowBase {
    Q_OBJECT

public:
    explicit ControlCenterWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~ControlCenterWindow() override;

    void openOn(QScreen* screen);
    void openEditModeOn(QScreen* screen);
    void setEditMode(bool enabled);
    void closeOverlay();
    void closeImmediately();
    [[nodiscard]] bool isEditMode() const noexcept { return m_editMode; }

signals:
    void openSubPopover(const QString& kind);

protected:
    void onAppearanceChanged() override;
    bool handleEscape() override;
    void onBeforeClose() override;
    void onFinishClose() override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    struct Ui;

    void buildScene();
    void rebuildTiles();
    void dismissSizeMenu();
    void attachTileEditChrome(cc_internal::GlassTileShell& shell);
    void attachTileResizeHandle(cc_internal::GlassTileShell& shell, const QString& tid);
    void buildNowPlayingTile(const PlacedControl& spec, const QRectF& r, qreal rad);
    void buildSoundTile(const PlacedControl& spec, const QRectF& r, qreal rad);
    void buildDisplayTile(const PlacedControl& spec, const QRectF& r, qreal rad);
    void buildPluginSliderTile(const PlacedControl& spec, const ControlSpec& specDef,
                               const QRectF& r, qreal rad);
    void buildToggleTile(const PlacedControl& spec, const ControlSpec* specDef,
                         const QRectF& r, qreal rad);
    void buildEditPill(const ControlLayoutPlan& plan);
    void handleToggleTileClick(const QString& tileId);
    void refreshStaggerEntries();
    bool applyCommittedLayoutInPlace();
    void relayoutTile(const QString& id, qreal rw, qreal rh);
    void bindServices();
    void applyLayerConfig(QScreen* screen);
    void updateWindowGeometryAndMask();
    void syncTheme();
    void syncAllStates();
    void syncNowPlaying();
    void syncToggleTiles();
    void syncSoundTiles();
    void syncDisplayTiles();
    void syncPluginSliderTiles();
    void syncEditPill();
    void syncEditOverlays();
    void syncSizeMenu();
    void applyPreviewLayout();
    void syncGalleryState();
    void refreshPluginSpecs();
    void handlePluginTilesChanged();
    [[nodiscard]] bool activePlanMatchesBuiltShells() const;

    void clearEditPreview();
    void commitControls(const QStringList& nextControls);
    void handleAddControl(const QString& id);
    void handleAddControlAt(const QString& id, int col, int row);
    void handleRemoveControl(const QString& id);
    void handleCycleResizeControl(const QString& id);
    void handleSetSizeControl(const QString& id, int w, int h);
    void handleResetControls();

    void startExternalAddDrag(const ControlSpec& spec, const QPointF& ccLocalPos);
    void updateExternalAddDrag(const QPointF& ccLocalPos);
    void endExternalAddDrag(const QString& id, const QPointF& ccLocalPos);

    void applyStageAnim(qreal openT, bool closing);

    void refreshAirplane();
    void toggleAirplane();
    void toggleNightShift();
    void toggleRecord();
    void triggerSubPopover(const QString& kind);

    [[nodiscard]] bool hasHardwareFor(const QString& id) const;
    [[nodiscard]] cc_layout::VisibilityFilter hardwareFilter() const;
    [[nodiscard]] QVector<ControlSpec> galleryCatalog() const;
    [[nodiscard]] QSet<QString> placedControlIds() const;
    [[nodiscard]] ControlLayoutPlan computeActivePlan() const;
    [[nodiscard]] QStringList resolvedControls() const;
    [[nodiscard]] bool isKeepAwake() const;
    [[nodiscard]] bool isDnd() const;
    [[nodiscard]] bool isGaming() const;
    [[nodiscard]] bool hasBrightness() const;

    std::unique_ptr<ControlCenterGalleryWindow> m_gallery;
    std::unique_ptr<Ui> m_ui;

    bool m_editMode = false;
    int m_panelHeight = 410;
    int m_gridRows = 5;
    QStringList m_builtControls;
    QVector<ControlSpec> m_pluginSpecs;
    QHash<QString, plugin::ControlTileState> m_pluginTileCache;

    // Live edit-mode preview state (not persisted until mouse release).
    std::optional<QStringList> m_previewControls;
    QString m_movingId;
    QString m_resizingId;
    std::optional<QRectF> m_resizingRect;
    QString m_addingId;
    std::optional<ControlSpec> m_addingSpec;
    struct DropSlot {
        int col = 0;
        int row = 0;
        int w = 1;
        int h = 1;
        QString id;
    };
    std::optional<DropSlot> m_dropSlot;
    QString m_sizeMenuTileId;

    bool m_airplaneOn = false;
    bool m_preAirplaneWifi = false;
    bool m_volumeDragging = false;

    double m_displayPreview = 0.80;
    QString m_lastArtPath;
};

} // namespace lerp::shell

#include "overlays/ControlCenterInternal.hpp"

#include "ShellSystemState.hpp"

#include "overlays/ControlCenterGalleryWindow.hpp"
#include "overlays/OverlayUtils.hpp"
#include "panels/PanelManager.hpp"
#include "platform/MprisClient.hpp"
#include "platform/NotifDaemon.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "plugins/PluginHost.hpp"

#include <lerp/core/AudioBridge.h>
#include <lerp/core/BluetoothBridge.h>
#include <lerp/core/Brightness.h>
#include <lerp/core/NetworkBridge.h>
#include <lerp/core/RecorderBridge.h>
#include <lerp/core/SystemInhibitor.h>
#include <lerp/core/SystemTypes.hpp>
#include <lerp/core/TypedSettings.h>
#include <lerp/kit/ShellSurface.hpp>

#include <QEasingCurve>
#include <QRect>
#include <QRegion>
#include <QResizeEvent>
#include <QScreen>

#include <algorithm>
#include <cmath>

namespace lerp::shell {

using namespace cc_internal;

ControlCenterWindow::ControlCenterWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, /*useDismissLayer=*/true, parent)
    , m_gallery(std::make_unique<ControlCenterGalleryWindow>(ctx))
    , m_ui(std::make_unique<Ui>()) {

    connect(m_gallery.get(), &ControlCenterGalleryWindow::controlAdded,
            this, &ControlCenterWindow::handleAddControl);
    connect(m_gallery.get(), &ControlCenterGalleryWindow::dragStarted,
            this, &ControlCenterWindow::startExternalAddDrag);
    connect(m_gallery.get(), &ControlCenterGalleryWindow::dragMoved,
            this, &ControlCenterWindow::updateExternalAddDrag);
    connect(m_gallery.get(), &ControlCenterGalleryWindow::dragEnded,
            this, &ControlCenterWindow::endExternalAddDrag);
    connect(m_gallery.get(), &ControlCenterGalleryWindow::dragCanceled,
            this, &ControlCenterWindow::clearEditPreview);
    connect(m_gallery.get(), &ControlCenterGalleryWindow::resetClicked,
            this, &ControlCenterWindow::handleResetControls);
    connect(m_gallery.get(), &ControlCenterGalleryWindow::doneClicked,
            this, [this]() { setEditMode(false); });

    buildScene();
    bindServices();
    refreshPluginSpecs();
    rebuildTiles();
    syncTheme();
}

ControlCenterWindow::~ControlCenterWindow() {
    closeImmediately();
}

void ControlCenterWindow::onAppearanceChanged() {
    syncTheme();
}

bool ControlCenterWindow::handleEscape() {
    if (!m_sizeMenuTileId.isEmpty()) {
        m_sizeMenuTileId.clear();
        syncSizeMenu();
        return true;
    }
    if (!m_movingId.isEmpty() || !m_resizingId.isEmpty() || !m_addingId.isEmpty()) {
        clearEditPreview();
        return true;
    }
    if (m_editMode) {
        setEditMode(false);
        return true;
    }
    if (m_open) {
        closeOverlay();
        return true;
    }
    return false;
}

void ControlCenterWindow::onBeforeClose() {
    closeOverlay();
}

void ControlCenterWindow::onFinishClose() {
    closeImmediately();
}

void ControlCenterWindow::buildScene() {
    auto& u = *m_ui;
    u.stage = new QQuickItem(contentItem());
    u.stage->setZ(1.0);
    u.stage->setTransformOrigin(QQuickItem::TopRight);

    u.gridRoot = new QQuickItem(u.stage);
    u.gridRoot->setZ(1.0);
    ui::place(u.gridRoot, static_cast<qreal>(kStagePad), static_cast<qreal>(kStagePad),
              static_cast<qreal>(kPanelWidth), 380.0);

    u.slotLayer = new QQuickItem(u.gridRoot);
    u.slotLayer->setZ(0.0);

    u.dropGuide = ui::Box(u.gridRoot)
        .rect(0.0, 0.0, kCell, kCell)
        .curve(lerp::kit::CornerCurve::Continuous)
        .z(2.0)
        .visible(false);

    u.tileLayer = new QQuickItem(u.gridRoot);
    u.tileLayer->setZ(5.0);

    auto dismissSizeMenu = [this]() {
        m_sizeMenuTileId.clear();
        syncSizeMenu();
    };
    u.sizeMenuScrim = ui::HitArea(u.stage)
        .z(75.0)
        .visible(false)
        .onClick(dismissSizeMenu)
        .onRightClick(dismissSizeMenu);

    m_transition->setOpenTiming(kPanelOpenMs, QEasingCurve::OutExpo);
    m_transition->setCloseTiming(kPanelCloseMs, QEasingCurve::OutCubic);
    m_transition->onStep = [this](qreal t, bool closing) { applyStageAnim(t, closing); };

    u.stagger = new StaggerChoreographer(this);
}

void ControlCenterWindow::refreshStaggerEntries() {
    auto& u = *m_ui;
    if (!u.stagger) return;
    u.stagger->clear();
    for (const auto& [id, sh] : u.tileShells) {
        Q_UNUSED(id);
        if (!sh || !sh->root) continue;
        u.stagger->add({
            sh->root, sh->rect.y(),
            sh->placed.row * kTileRowStaggerMs, kTileOpenMs, kTileSlidePx, true
        });
    }
    if (u.editPill.shell.root) {
        u.stagger->add({
            u.editPill.shell.root, u.editPill.restY,
            kEditPillDelayMs, kEditPillOpenMs, kEditPillSlidePx, false
        });
    }
}

void ControlCenterWindow::updateWindowGeometryAndMask() {
    auto& u = *m_ui;
    const qreal gridH = m_gridRows > 0
        ? (static_cast<qreal>(m_gridRows) * kCell + static_cast<qreal>(m_gridRows - 1) * kGap)
        : 0.0;
    qreal bottom = static_cast<qreal>(kStagePad) + gridH + static_cast<qreal>(kStagePad);
    if (!m_editMode && u.editPill.shell.root) {
        bottom = std::max(bottom, u.editPill.restY + kEditPillH + kAnimBottomPad);
    } else {
        // Reserve 1 extra transparent row in Edit Mode so resizing tiles up/down never reallocates the Wayland surface mid-gesture.
        bottom += kStep + kAnimBottomPad;
    }
    if (!u.sizeMenuRect.isEmpty()) {
        bottom = std::max(bottom, u.sizeMenuRect.bottom() + 10.0);
    }

    const EdgeMargins edges = overlayEdgeMargins(m_ctx, m_screen);
    const int maxScreenH = m_screen ? std::max(400, m_screen->size().height() - edges.top - edges.bottom - 16) : 1200;
    int newH = std::min(maxScreenH, static_cast<int>(std::ceil(bottom)));
    // Latch surface height while in Edit Mode so shrinking a tile never flashes the compositor swapchain.
    if (m_editMode && m_open) {
        newH = std::max(newH, m_panelHeight);
    }
    const bool heightChanged = (newH != m_panelHeight);
    m_panelHeight = newH;

    ui::place(u.stage, 0.0, u.stage->y(), static_cast<qreal>(kWindowWidth), static_cast<qreal>(m_panelHeight));
    ui::place(u.sizeMenuScrim, 0.0, 0.0, static_cast<qreal>(kWindowWidth), static_cast<qreal>(m_panelHeight));

    QRegion reg;
    if (m_editMode) {
        // In edit mode, cover the entire padded grid + any open size menu so empty drop slots and -3px badges receive input.
        reg += QRect(0, 0, kWindowWidth, static_cast<int>(std::ceil(gridH + 2.0 * kStagePad)));
        if (!u.sizeMenuRect.isEmpty()) {
            reg += u.sizeMenuRect.toAlignedRect().adjusted(-2, -2, 2, 2);
        }
    } else {
        for (const auto& [id, sh] : u.tileShells) {
            Q_UNUSED(id);
            if (!sh || !sh->root) continue;
            reg += QRect(qRound(sh->rect.x()) + kStagePad, qRound(sh->rect.y()) + kStagePad,
                         qRound(sh->rect.width()), qRound(sh->rect.height()));
        }
        if (u.editPill.shell.root && u.editPill.shell.root->isVisible()) {
            reg += QRect(qRound(u.editPill.restX), qRound(u.editPill.restY),
                         qRound(kEditPillW), qRound(kEditPillH));
        }
    }

    if (m_open && heightChanged) {
        applyLayerConfig(m_screen);
        resize(kWindowWidth, m_panelHeight);
    }
    setInputMaskRegion(reg);
}

void ControlCenterWindow::setEditMode(bool enabled) {
    if (enabled && !m_open) {
        openEditModeOn(m_screen);
        return;
    }
    if (m_editMode == enabled) return;

    clearEditPreview();
    m_editMode = enabled;
    if (m_ui && m_ui->stagger) {
        m_ui->stagger->setRestScale(enabled ? 0.985 : 1.0);
        if (enabled && m_ui->stagger->isRunning()) {
            m_ui->stagger->stop();
            m_ui->stagger->snapToRest();
        }
    }
    applyLayerConfig(m_screen);
    syncEditOverlays();
    syncSizeMenu();
    syncAllStates();
    updateWindowGeometryAndMask();

    if (m_editMode) {
        const EdgeMargins edges = overlayEdgeMargins(m_ctx, m_screen);
        m_gallery->openOn(m_screen, edges.top, galleryCatalog(), placedControlIds());
    } else {
        m_gallery->closeGallery();
    }
}

void ControlCenterWindow::openEditModeOn(QScreen* screen) {
    openOn(screen);
    if (!m_editMode) {
        setEditMode(true);
    }
}

void ControlCenterWindow::clearEditPreview() {
    const bool hadPreview = m_previewControls.has_value() || !m_movingId.isEmpty()
        || !m_resizingId.isEmpty() || !m_addingId.isEmpty() || m_dropSlot.has_value()
        || m_resizingRect.has_value();
    m_previewControls.reset();
    m_movingId.clear();
    m_resizingId.clear();
    m_resizingRect.reset();
    m_addingId.clear();
    m_addingSpec.reset();
    m_dropSlot.reset();
    if (hadPreview) {
        applyPreviewLayout();
    }
}

void ControlCenterWindow::commitControls(const QStringList& nextControls) {
    if (m_ctx.settings) {
        m_ctx.settings->set(QStringLiteral("bar.ccControls"), nextControls);
    }
    if (resolvedControls() != m_builtControls) {
        if (!applyCommittedLayoutInPlace()) {
            rebuildTiles();
            syncTheme();
        }
    }
    syncGalleryState();
}

void ControlCenterWindow::handleAddControl(const QString& id) {
    if (!hasHardwareFor(id)) return;
    m_sizeMenuTileId.clear();
    syncSizeMenu();
    const auto next = cc_layout::add(resolvedControls(), id, hardwareFilter(), m_pluginSpecs);
    if (next.has_value()) {
        commitControls(*next);
    }
}

void ControlCenterWindow::handleAddControlAt(const QString& id, int col, int row) {
    if (!hasHardwareFor(id)) return;
    const auto next = cc_layout::addAt(resolvedControls(), id, col, row, hardwareFilter(), m_pluginSpecs);
    if (next.has_value()) {
        commitControls(cc_layout::compactEmptyRows(*next, hardwareFilter(), m_pluginSpecs));
    }
}

void ControlCenterWindow::handleRemoveControl(const QString& id) {
    commitControls(cc_layout::remove(resolvedControls(), id, hardwareFilter(), m_pluginSpecs));
}

void ControlCenterWindow::handleCycleResizeControl(const QString& id) {
    const auto next = cc_layout::resize(resolvedControls(), id, hardwareFilter(), m_pluginSpecs);
    if (next.has_value()) {
        commitControls(cc_layout::compactEmptyRows(*next, hardwareFilter(), m_pluginSpecs));
    }
}

void ControlCenterWindow::handleSetSizeControl(const QString& id, int w, int h) {
    const auto next = cc_layout::setSize(resolvedControls(), id, w, h, hardwareFilter(), m_pluginSpecs);
    if (next.has_value()) {
        commitControls(cc_layout::compactEmptyRows(*next, hardwareFilter(), m_pluginSpecs));
    }
}

void ControlCenterWindow::handleResetControls() {
    clearEditPreview();
    m_sizeMenuTileId.clear();
    syncSizeMenu();
    commitControls(cc_layout::defaultControls());
}

void ControlCenterWindow::startExternalAddDrag(const ControlSpec& spec, const QPointF& ccLocalPos) {
    m_sizeMenuTileId.clear();
    syncSizeMenu();
    m_addingSpec = spec;
    m_addingId = spec.id;
    updateExternalAddDrag(ccLocalPos);
}

void ControlCenterWindow::updateExternalAddDrag(const QPointF& ccLocalPos) {
    if (!m_addingSpec.has_value()) return;
    const ControlSpec& spec = *m_addingSpec;
    const qreal gridH = m_gridRows > 0
        ? (static_cast<qreal>(m_gridRows) * kCell + static_cast<qreal>(m_gridRows - 1) * kGap)
        : 0.0;
    const bool overGrid = ccLocalPos.x() >= -28.0 && ccLocalPos.x() <= static_cast<qreal>(kPanelWidth) + 28.0
        && ccLocalPos.y() >= -28.0 && ccLocalPos.y() <= gridH + 28.0;
    if (!overGrid) {
        if (m_previewControls.has_value() || m_dropSlot.has_value()) {
            m_previewControls.reset();
            m_dropSlot.reset();
            applyPreviewLayout();
        }
        return;
    }

    const qreal tw = spec.defaultW * kCell + std::max(0, spec.defaultW - 1) * kGap;
    const qreal th = spec.defaultH * kCell + std::max(0, spec.defaultH - 1) * kGap;
    const int tCol = std::clamp(qRound((ccLocalPos.x() - tw * 0.5) / kStep), 0, kCols - spec.defaultW);
    const int tRow = std::clamp(qRound((ccLocalPos.y() - th * 0.5) / kStep), 0, std::max(0, m_gridRows - 1));
    if (m_dropSlot.has_value() && m_dropSlot->col == tCol && m_dropSlot->row == tRow
        && m_dropSlot->w == spec.defaultW && m_dropSlot->h == spec.defaultH) {
        return;
    }

    m_previewControls = cc_layout::addAt(resolvedControls(), spec.id, tCol, tRow, hardwareFilter(), m_pluginSpecs);
    m_dropSlot = DropSlot{tCol, tRow, spec.defaultW, spec.defaultH, spec.id};
    applyPreviewLayout();
}

void ControlCenterWindow::endExternalAddDrag(const QString& id, const QPointF& ccLocalPos) {
    updateExternalAddDrag(ccLocalPos);
    const auto slot = m_dropSlot;
    clearEditPreview();
    if (slot.has_value()) {
        handleAddControlAt(id, slot->col, slot->row);
    }
}

void ControlCenterWindow::syncGalleryState() {
    if (m_gallery && m_gallery->isOpen()) {
        m_gallery->setCatalogAndPlaced(galleryCatalog(), placedControlIds());
    }
}

void ControlCenterWindow::bindServices() {
    bindAppearanceSignals();

    if (m_ctx.panels) {
        connect(&m_ctx.panels->store(), &PanelLayoutStore::layoutChanged, this, [this]() {
            if (m_open) applyLayerConfig(m_screen);
        });
    }
    if (m_ctx.settings) {
        auto& bar = m_ctx.settings->bar();
        bar.ccControls.observe(this, [this]() {
            if (!m_movingId.isEmpty() || !m_resizingId.isEmpty() || !m_addingId.isEmpty()) return;
            if (resolvedControls() == m_builtControls) {
                syncGalleryState();
                return;
            }
            if (!applyCommittedLayoutInPlace()) {
                rebuildTiles();
                syncTheme();
            }
            syncGalleryState();
        });
        m_ctx.settings->power().keepAwake.observe(this, [this]() { syncToggleTiles(); });
        m_ctx.settings->notifications().notifDnd.observe(this, [this]() { syncToggleTiles(); });
        auto& sys = m_ctx.settings->system();
        sys.nightOn.observe(this, [this]() { syncToggleTiles(); });
        sys.gamingMode.observe(this, [this]() { syncToggleTiles(); });
    }

    if (m_ctx.mpris) {
        connect(m_ctx.mpris, &MprisClient::stateChanged, this, &ControlCenterWindow::syncNowPlaying);
    }
    if (m_ctx.systemState) {
        connect(m_ctx.systemState, &ShellSystemState::audioChanged, this, [this](bool) {
            if (!m_volumeDragging) syncSoundTiles();
        });
        connect(m_ctx.systemState, &ShellSystemState::networkChanged, this, [this](bool hwChanged) {
            if (hwChanged) {
                rebuildTiles();
                syncTheme();
                syncGalleryState();
            } else {
                syncToggleTiles();
            }
        });
        connect(m_ctx.systemState, &ShellSystemState::bluetoothChanged, this, [this](bool hwChanged) {
            if (hwChanged) {
                rebuildTiles();
                syncTheme();
                syncGalleryState();
            } else {
                syncToggleTiles();
            }
        });
    }
    if (m_ctx.inhibitor) {
        connect(m_ctx.inhibitor, &SystemInhibitor::activeChanged,
                this, &ControlCenterWindow::syncToggleTiles);
    }
    if (m_ctx.notif) {
        connect(m_ctx.notif, &NotifDaemon::dndChanged, this, &ControlCenterWindow::syncToggleTiles);
    }
    if (m_ctx.recorder) {
        connect(m_ctx.recorder, &RecorderBridge::runningChanged,
                this, &ControlCenterWindow::syncToggleTiles);
    }
    if (m_ctx.brightness) {
        connect(m_ctx.brightness, &Brightness::changed, this, &ControlCenterWindow::syncDisplayTiles);
    }
    if (m_ctx.plugins) {
        connect(m_ctx.plugins, &plugin::PluginHost::controlTilesChanged,
                this, &ControlCenterWindow::handlePluginTilesChanged);
    }
}

void ControlCenterWindow::refreshPluginSpecs() {
    m_pluginSpecs.clear();
    m_pluginTileCache.clear();
    if (!m_ctx.plugins) return;
    const QVector<plugin::ControlTileState> tiles = m_ctx.plugins->controlTiles();
    m_pluginSpecs.reserve(tiles.size());
    m_pluginTileCache.reserve(tiles.size());
    for (const plugin::ControlTileState& tile : tiles) {
        if (tile.pluginId.isEmpty()) continue;
        m_pluginTileCache.insert(tile.pluginId, tile);
        m_pluginSpecs.push_back(cc_layout::makePluginSpec(tile));
    }
}

bool ControlCenterWindow::activePlanMatchesBuiltShells() const {
    const ControlLayoutPlan plan = computeActivePlan();
    if (static_cast<std::size_t>(plan.items.size()) != m_ui->tileShells.size()) return false;
    for (const PlacedControl& item : plan.items) {
        if (!m_ui->tileShells.contains(item.id)) return false;
        if (cc_layout::isPluginControlId(item.id)) {
            const ControlSpec* def = cc_layout::findDef(item.id, m_pluginSpecs);
            const bool wantSlider = def && def->isSlider;
            const bool hasSlider = std::any_of(
                m_ui->pluginSliders.cbegin(), m_ui->pluginSliders.cend(),
                [&](const auto& ps) { return ps->id == item.id; });
            if (wantSlider != hasSlider) return false;
        }
    }
    return true;
}

void ControlCenterWindow::handlePluginTilesChanged() {
    const QVector<ControlSpec> prevSpecs = m_pluginSpecs;
    refreshPluginSpecs();

    bool structureChanged = (prevSpecs.size() != m_pluginSpecs.size());
    bool metadataChanged = structureChanged;
    if (!structureChanged) {
        for (qsizetype i = 0; i < m_pluginSpecs.size(); ++i) {
            const ControlSpec& a = prevSpecs[i];
            const ControlSpec& b = m_pluginSpecs[i];
            if (a.id != b.id || a.isSlider != b.isSlider
                || a.defaultW != b.defaultW || a.defaultH != b.defaultH || a.sizes != b.sizes) {
                structureChanged = true;
                metadataChanged = true;
                break;
            }
            if (a.label != b.label || a.glyph != b.glyph || a.category != b.category) {
                metadataChanged = true;
            }
        }
    }

    const bool editGestureActive = !m_movingId.isEmpty() || !m_resizingId.isEmpty() || !m_addingId.isEmpty();
    if (!editGestureActive && (structureChanged || !activePlanMatchesBuiltShells())) {
        rebuildTiles();
        syncTheme();
        syncGalleryState();
        return;
    }

    syncToggleTiles();
    syncPluginSliderTiles();
    if (metadataChanged) {
        syncGalleryState();
    }
}

void ControlCenterWindow::openOn(QScreen* screen) {
    m_screen = resolveTargetScreen(screen);
    const bool resumeFromClose = m_transition->isClosing() && isVisible();
    const qreal priorT = m_transition->value();

    if (m_ui->stagger) m_ui->stagger->stop();

    refreshPluginSpecs();
    if (resolvedControls() != m_builtControls || !activePlanMatchesBuiltShells()) {
        rebuildTiles();
    }

    if (m_ctx.systemState) {
        m_ctx.systemState->refreshNetwork(false);
        m_ctx.systemState->refreshBluetooth();
        m_ctx.systemState->refreshAudio();
    }
    refreshAirplane();
    if (m_ctx.brightness) m_ctx.brightness->refresh();

    if (m_screen) setScreen(m_screen);
    applyLayerConfig(m_screen);
    resize(kWindowWidth, m_panelHeight);
    openDismissLayer(m_screen, QStringLiteral("lerp-bar-dismiss"));

    syncTheme();

    m_open = true;
    updateWindowGeometryAndMask();

    const bool reduceMotion = isReduceMotion();
    m_transition->open(reduceMotion, resumeFromClose);
    if (m_ui->stagger) {
        m_ui->stagger->setRestScale(m_editMode ? 0.985 : 1.0);
        if (resumeFromClose && priorT >= 0.05) {
            m_ui->stagger->snapToRest();
        } else {
            m_ui->stagger->start(reduceMotion);
        }
    }

    if (!isVisible()) show();
    requestActivate();
}

void ControlCenterWindow::closeOverlay() {
    const bool wasOpen = m_open;
    if (!wasOpen && !isVisible()) return;
    if (!wasOpen && m_transition->isClosing()) return;

    if (m_editMode) {
        m_editMode = false;
        m_sizeMenuTileId.clear();
        clearEditPreview();
        if (m_gallery) m_gallery->closeGallery();
    }

    m_open = false;
    if (m_ui && m_ui->stagger) m_ui->stagger->stop();
    m_transition->close(isReduceMotion() || !isVisible());
    if (wasOpen) emit closed();
}

void ControlCenterWindow::closeImmediately() {
    m_open = false;
    m_editMode = false;
    m_sizeMenuTileId.clear();
    m_previewControls.reset();
    m_movingId.clear();
    m_resizingId.clear();
    m_resizingRect.reset();
    m_addingId.clear();
    m_addingSpec.reset();
    m_dropSlot.reset();

    if (m_gallery) m_gallery->closeImmediately();
    if (m_transition) m_transition->snap(0.0);

    if (m_ui) {
        auto& u = *m_ui;
        if (u.stagger) u.stagger->stop();

        for (auto& np : u.nowPlaying) np->shell.deactivate();
        for (auto& tt : u.toggles) tt->shell.deactivate();
        for (auto& st : u.sounds) st->shell.deactivate();
        for (auto& dt : u.displays) dt->shell.deactivate();
        for (auto& ps : u.pluginSliders) ps->shell.deactivate();
        u.editPill.shell.deactivate();
    }

    closeDismissLayer();
    hideAndTrim();
}

void ControlCenterWindow::applyStageAnim(qreal openT, bool closing) {
    const qreal t = motion::clamp01(openT);
    if (!m_ui || !m_ui->stage) return;

    const OverlayAnchor anchor = m_ctx.panels
        ? m_ctx.panels->overlayLayout().controlCenterAnchor
        : OverlayAnchor::TopEnd;
    const bool fromBottom = (anchor == OverlayAnchor::BottomStart
                             || anchor == OverlayAnchor::BottomCenter
                             || anchor == OverlayAnchor::BottomEnd);
    const qreal slideDir = fromBottom ? 1.0 : -1.0;

    m_ui->stage->setOpacity(t);
    if (closing) {
        m_ui->stage->setScale(0.96 + 0.04 * t);
        m_ui->stage->setY(slideDir * 6.0 * (1.0 - t));
    } else {
        m_ui->stage->setScale(0.95 + 0.05 * t);
        m_ui->stage->setY(slideDir * 8.0 * (1.0 - t));
    }
}

void ControlCenterWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    if (m_ui && m_ui->stage) {
        m_ui->stage->setSize(QSizeF(static_cast<qreal>(width()), static_cast<qreal>(height())));
    }
}

void ControlCenterWindow::applyLayerConfig(QScreen* screen) {
    const OverlayAnchor anchor = m_ctx.panels
        ? m_ctx.panels->overlayLayout().controlCenterAnchor
        : OverlayAnchor::TopEnd;
    const EdgeMargins edges = overlayEdgeMargins(m_ctx, screen);

    lerp::kit::LayerSurfaceConfig cfg;
    cfg.layer = lerp::kit::LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = QStringLiteral("lerp-bar");
    cfg.screenName = screen ? screen->name() : QString();
    applyAnchoredLayer(cfg, anchor, edges, kTopGap - kStagePad, kRightMargin - kStagePad,
                       m_ui ? m_ui->stage : nullptr);
    cfg.exclusiveZone = -1;
    cfg.keyboard = m_editMode
        ? lerp::kit::LayerSurfaceConfig::KeyboardMode::OnDemand
        : lerp::kit::LayerSurfaceConfig::KeyboardMode::Exclusive;
    cfg.explicitSize = QSize(kWindowWidth, m_panelHeight);
    setLayerConfig(cfg);
}

void ControlCenterWindow::triggerSubPopover(const QString& kind) {
    closeOverlay();
    emit openSubPopover(kind);
}

} // namespace lerp::shell

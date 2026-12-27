#include "overlays/ControlCenterInternal.hpp"

#include "ShellSystemState.hpp"

#include "overlays/OverlayUtils.hpp"
#include "platform/MprisClient.hpp"
#include "platform/NotifDaemon.hpp"
#include "platform/SystemActions.hpp"
#include "plugins/PluginHost.hpp"

#include <lerp/core/Brightness.h>
#include <lerp/core/NetworkBridge.h>
#include <lerp/core/SystemInhibitor.h>
#include <lerp/core/TypedSettings.h>

#include <QEasingCurve>
#include <QPointer>

#include <algorithm>
#include <cmath>
#include <functional>

namespace lerp::shell {

using namespace cc_internal;

void ControlCenterWindow::dismissSizeMenu() {
    if (!m_sizeMenuTileId.isEmpty()) {
        m_sizeMenuTileId.clear();
        syncSizeMenu();
    }
}

void ControlCenterWindow::attachTileEditChrome(GlassTileShell& shell) {
    const QString tid = shell.id;
    const ControlSpec* def = cc_layout::findDef(tid, m_pluginSpecs);
    const bool resizable = def && def->sizes.size() > 1;

    shell.editDrag = new DragGestureArea(m_ui->gridRoot, shell.root);
    shell.editDrag->setZ(kZEditDrag);
    shell.editDrag->setAcceptRightClick(true);
    shell.editDrag->setThresholdPx(4.0);
    shell.editDrag->setIdleCursor(Qt::OpenHandCursor);
    shell.editDrag->setDragCursor(Qt::ClosedHandCursor);
    ui::place(shell.editDrag, 0.0, 0.0, shell.rect.width(), shell.rect.height());
    shell.editDrag->setVisible(m_editMode);

    shell.editDrag->onRightClick = [this, tid]() {
        m_sizeMenuTileId = (m_sizeMenuTileId == tid) ? QString() : tid;
        syncSizeMenu();
    };
    shell.editDrag->onPressed = [this, tid](const QPointF&) {
        dismissSizeMenu();
        auto it = m_ui->tileShells.find(tid);
        if (it == m_ui->tileShells.end()) return;
        GlassTileShell* sh = it->second;
        lerp::kit::Motion::stop(sh->root, "ccTileMove");
        lerp::kit::Motion::stop(sh->root, "ccTileMorph");
        m_ui->drag.startPos = sh->root->position();
        m_ui->drag.baseControls = resolvedControls();
        m_ui->drag.lastDropCol = sh->placed.col;
        m_ui->drag.lastDropRow = sh->placed.row;
    };
    shell.editDrag->onDragMove = [this, tid](const QPointF&, const QPointF& delta) {
        auto it = m_ui->tileShells.find(tid);
        if (it == m_ui->tileShells.end()) return;
        GlassTileShell* sh = it->second;
        if (m_movingId != tid) {
            m_movingId = tid;
            sh->root->setZ(kZTileDragging);
            sh->root->setScale(1.04);
            if (sh->editChrome) sh->editChrome->setVisible(false);
        }
        const QPointF curPos = m_ui->drag.startPos + delta;
        sh->root->setPosition(curPos);

        const int tCol = std::clamp(qRound(curPos.x() / kStep), 0, kCols - sh->placed.w);
        const int tRow = std::clamp(qRound(curPos.y() / kStep), 0, std::max(0, m_gridRows - 1));
        if (tCol != m_ui->drag.lastDropCol || tRow != m_ui->drag.lastDropRow || !m_dropSlot.has_value()) {
            m_ui->drag.lastDropCol = tCol;
            m_ui->drag.lastDropRow = tRow;
            const auto next = cc_layout::moveTo(
                m_ui->drag.baseControls, tid, tCol, tRow, hardwareFilter(), m_pluginSpecs);
            m_previewControls = next;
            m_dropSlot = DropSlot{tCol, tRow, sh->placed.w, sh->placed.h, tid};
            applyPreviewLayout();
        }
    };
    auto finishTileDrag = [this, tid](bool commit) {
        const auto toSave = commit ? m_previewControls : std::nullopt;
        if (auto it = m_ui->tileShells.find(tid); it != m_ui->tileShells.end()) {
            it->second->root->setZ(kZTileRest);
            it->second->root->setScale(m_editMode ? 0.985 : 1.0);
            if (it->second->editChrome) it->second->editChrome->setVisible(m_editMode);
        }
        clearEditPreview();
        if (toSave.has_value()) {
            commitControls(cc_layout::compactEmptyRows(*toSave, hardwareFilter(), m_pluginSpecs));
        }
    };
    shell.editDrag->onReleased = [finishTileDrag](const QPointF&, bool dragged, bool) {
        if (dragged) finishTileDrag(true);
    };
    shell.editDrag->onCanceled = [finishTileDrag](bool wasDragged) {
        if (wasDragged) finishTileDrag(false);
    };

    shell.editChrome = new QQuickItem(shell.root);
    shell.editChrome->setZ(kZEditChrome);
    ui::place(shell.editChrome, 0.0, 0.0, shell.rect.width(), shell.rect.height());
    shell.editChrome->setVisible(m_editMode);

    shell.removeBtn = new RemoveBadgeButton(shell.editChrome);
    shell.removeBtn->setZ(kZRemoveBtn);
    ui::place(shell.removeBtn, -6.0, -6.0, 28.0, 28.0);
    shell.removeBtn->onClick = [this, tid]() {
        dismissSizeMenu();
        handleRemoveControl(tid);
    };

    if (resizable) {
        attachTileResizeHandle(shell, tid);
    }
}

void ControlCenterWindow::attachTileResizeHandle(GlassTileShell& shell, const QString& tid) {
    shell.resizeArc = new ResizeArcItem(shell.editChrome);
    shell.resizeArc->setZ(kZResizeArc);
    ui::place(shell.resizeArc, shell.rect.width() - 36.0, shell.rect.height() - 36.0, 36.0, 36.0);
    shell.resizeArc->setState(false, shell.onLightSurface, shell.radius);

    shell.resizeArea = new DragGestureArea(m_ui->gridRoot, shell.editChrome);
    shell.resizeArea->setZ(kZResizeArea);
    shell.resizeArea->setThresholdPx(5.0);
    shell.resizeArea->setIdleCursor(Qt::SizeFDiagCursor);
    shell.resizeArea->setDragCursor(Qt::SizeFDiagCursor);
    ui::place(shell.resizeArea, shell.rect.width() - 28.0, shell.rect.height() - 28.0, 28.0, 28.0);

    shell.resizeArea->onVisualState = [this, tid](bool hovered, bool pressed) {
        auto it = m_ui->tileShells.find(tid);
        if (it == m_ui->tileShells.end()) return;
        const bool active = hovered || pressed;
        it->second->resizeHandleActive = active;
        if (it->second->resizeArc) {
            const bool light = it->second->onLightSurface || !isCcGlassDark();
            it->second->resizeArc->setState(active, light, it->second->radius);
        }
    };
    shell.resizeArea->onPressed = [this, tid](const QPointF&) {
        dismissSizeMenu();
        auto it = m_ui->tileShells.find(tid);
        if (it == m_ui->tileShells.end()) return;
        GlassTileShell* sh = it->second;
        lerp::kit::Motion::stop(sh->root, "ccTileMove");
        lerp::kit::Motion::stop(sh->root, "ccTileMorph");
        m_ui->drag.resizeStartW = sh->root->width();
        m_ui->drag.resizeStartH = sh->root->height();
        m_ui->drag.baseControls = resolvedControls();
        m_ui->drag.resizeSnapW = sh->placed.w;
        m_ui->drag.resizeSnapH = sh->placed.h;
    };
    shell.resizeArea->onDragMove = [this, tid](const QPointF&, const QPointF& delta) {
        auto it = m_ui->tileShells.find(tid);
        if (it == m_ui->tileShells.end()) return;
        GlassTileShell* sh = it->second;
        const ControlSpec* spec = cc_layout::findDef(tid, m_pluginSpecs);
        if (!spec) return;

        if (m_resizingId != tid) {
            m_resizingId = tid;
            sh->root->setZ(kZTileDragging);
        }

        int minW = 4, maxW = 1, minH = 2, maxH = 1;
        for (const ControlSize& s : spec->sizes) {
            minW = std::min(minW, s.w);
            maxW = std::max(maxW, s.w);
            minH = std::min(minH, s.h);
            maxH = std::max(maxH, s.h);
        }
        const qreal minPxW = minW * kCell + std::max(0, minW - 1) * kGap;
        const qreal maxPxW = maxW * kCell + std::max(0, maxW - 1) * kGap;
        const qreal minPxH = minH * kCell + std::max(0, minH - 1) * kGap;
        const qreal maxPxH = maxH * kCell + std::max(0, maxH - 1) * kGap;

        const qreal dx = delta.x();
        const qreal dy = delta.y();
        const qreal rw = std::max<qreal>(52.0, rubberClamp(m_ui->drag.resizeStartW + dx, minPxW, maxPxW));
        const qreal rh = std::max<qreal>(52.0, rubberClamp(m_ui->drag.resizeStartH + dy, minPxH, maxPxH));
        relayoutTile(tid, rw, rh);

        const qreal biasC = dx > 12.0 ? 0.18 : (dx < -12.0 ? -0.18 : 0.0);
        const qreal biasR = dy > 12.0 ? 0.18 : (dy < -12.0 ? -0.18 : 0.0);
        const qreal desiredCols = (m_ui->drag.resizeStartW + dx + kGap) / kStep + biasC;
        const qreal desiredRows = (m_ui->drag.resizeStartH + dy + kGap) / kStep + biasR;
        const ControlSize snapped = cc_layout::nearestSize(tid, desiredCols, desiredRows, m_pluginSpecs);
        if (snapped.w != m_ui->drag.resizeSnapW || snapped.h != m_ui->drag.resizeSnapH) {
            m_ui->drag.resizeSnapW = snapped.w;
            m_ui->drag.resizeSnapH = snapped.h;
            m_previewControls = cc_layout::setSize(
                m_ui->drag.baseControls, tid, snapped.w, snapped.h, hardwareFilter(), m_pluginSpecs);
        }
        m_resizingRect = QRectF(sh->root->x(), sh->root->y(), rw, rh);
        applyPreviewLayout();
    };
    shell.resizeArea->onReleased = [this, tid](const QPointF&, bool dragged, bool inside) {
        const auto toSave = dragged ? m_previewControls : std::nullopt;
        if (auto it = m_ui->tileShells.find(tid); it != m_ui->tileShells.end()) {
            it->second->root->setZ(kZTileRest);
        }
        clearEditPreview();
        if (toSave.has_value()) {
            commitControls(cc_layout::compactEmptyRows(*toSave, hardwareFilter(), m_pluginSpecs));
        } else if (dragged) {
            if (!applyCommittedLayoutInPlace()) {
                rebuildTiles();
                syncTheme();
            }
        } else if (inside) {
            dismissSizeMenu();
            handleCycleResizeControl(tid);
        }
    };
    shell.resizeArea->onCanceled = [this, tid](bool wasDragged) {
        if (!wasDragged) return;
        if (auto it = m_ui->tileShells.find(tid); it != m_ui->tileShells.end()) {
            it->second->root->setZ(kZTileRest);
        }
        clearEditPreview();
        if (!applyCommittedLayoutInPlace()) {
            rebuildTiles();
            syncTheme();
        }
    };
}

void ControlCenterWindow::buildNowPlayingTile(const PlacedControl& spec, const QRectF& r, qreal rad) {
    auto& u = *m_ui;
    using namespace lerp::kit;

    auto npPtr = std::make_unique<NowPlayingTile>();
    NowPlayingTile& np = *npPtr;
    np.shell.init(u.tileLayer, spec, rad);
    u.tileShells[spec.id] = &np.shell;

    np.artBg = ui::Box(np.shell.root)
        .curve(CornerCurve::Continuous)
        .z(kZTileContent)
        .clip(true);

    np.artImg = new ImageView(np.artBg);
    np.artImg->setFit(ImageFit::Cover);
    np.artImg->setRadius(kArtRadius);
    np.artImg->setVisible(false);

    np.title = ui::Text(QStringLiteral("Not Playing"), np.shell.root)
        .font(13, QFont::Medium)
        .mono(false)
        .align(TextAlign::Start)
        .elide(TextElide::Right)
        .maxLines(1)
        .z(kZTileContent);
    np.artist = ui::Text(QString(), np.shell.root)
        .font(11, QFont::Normal)
        .mono(false)
        .align(TextAlign::Start)
        .elide(TextElide::Right)
        .maxLines(1)
        .z(kZTileContent);

    const std::size_t npIdx = u.nowPlaying.size();
    auto buildMedia = [&](MediaButton& btn, const QString& kind, int which, std::function<void()> cb) {
        btn.bg = ui::Box(np.shell.root)
            .size(kMediaBtnW, kMediaBtnH)
            .curve(CornerCurve::Circular)
            .z(kZTileGlyph);
        btn.glyph = ui::Glyph(kind, 16.0, btn.bg)
            .pos((kMediaBtnW - 16.0) * 0.5, (kMediaBtnH - 16.0) * 0.5)
            .z(kZTileGlyphTop);
        ui::HitArea(btn.bg)
            .rect(0.0, 0.0, kMediaBtnW, kMediaBtnH)
            .z(kZTileActionHit)
            .cursor(Qt::PointingHandCursor)
            .onHover([this, npIdx, which](bool h) {
                if (m_editMode || npIdx >= m_ui->nowPlaying.size()) return;
                auto& item = *m_ui->nowPlaying[npIdx];
                (which == 0 ? item.prev : (which == 1 ? item.play : item.next)).hovered = h;
                syncNowPlaying();
            })
            .onClick(std::move(cb));
    };
    buildMedia(np.prev, QStringLiteral("prev"), 0,
               [this]() { if (!m_editMode && m_ctx.mpris) m_ctx.mpris->previous(); });
    buildMedia(np.play, QStringLiteral("play"), 1,
               [this]() { if (!m_editMode && m_ctx.mpris) m_ctx.mpris->playPause(); });
    buildMedia(np.next, QStringLiteral("next"), 2,
               [this]() { if (!m_editMode && m_ctx.mpris) m_ctx.mpris->next(); });

    attachTileEditChrome(np.shell);
    u.nowPlaying.push_back(std::move(npPtr));
    relayoutTile(spec.id, r.width(), r.height());
}

void ControlCenterWindow::buildSoundTile(const PlacedControl& spec, const QRectF& r, qreal rad) {
    auto& u = *m_ui;
    using namespace lerp::kit;

    auto stPtr = std::make_unique<SoundTile>();
    SoundTile& st = *stPtr;
    st.shell.init(u.tileLayer, spec, rad);
    u.tileShells[spec.id] = &st.shell;

    auto onVolDrag = [this](bool dragging) { m_volumeDragging = dragging; };
    auto onVolChange = [this](double v) {
        if (m_editMode || !m_ctx.systemState) return;
        const double vol = std::clamp(v, 0.0, 1.0) * policy::maxSinkVolume(m_ctx);
        m_ctx.systemState->setVolume(vol, vol <= 0.001);
        syncSoundTiles();
    };
    auto openVolPopover = [this]() {
        if (!m_editMode) triggerSubPopover(QStringLiteral("volume"));
    };

    // Tall (1x2) vertical capsule subtree
    st.tallRoot = new QQuickItem(st.shell.root);
    st.tallRoot->setZ(kZTileContent);
    st.vertSlider = ui::Capsule(ShellSlider::Style::VerticalCapsule, st.tallRoot)
        .radius(kCircleRadius)
        .z(kZTileContent)
        .onDragChanged(onVolDrag)
        .onChanged(onVolChange);
    st.tallGlyph = ui::Glyph(QStringLiteral("speaker"), 20.0, st.tallRoot).z(kZTileHit);
    st.tallAirplayBg = ui::Box(st.tallRoot)
        .rect(0.0, 10.0, 22.0, 22.0)
        .curve(CornerCurve::Circular)
        .z(kZTileHit);
    st.tallAirplayGlyph = ui::Glyph(QStringLiteral("airplayaudio"), 14.0, st.tallAirplayBg)
        .pos(4.0, 4.0)
        .z(kZTileHit + 0.1);
    ui::HitArea(st.tallAirplayBg)
        .rect(0.0, 0.0, 22.0, 22.0)
        .z(kZTileActionHit)
        .cursor(Qt::PointingHandCursor)
        .onClick(openVolPopover);

    // Horizontal (4x1 / 2x1) subtree
    st.horizRoot = new QQuickItem(st.shell.root);
    st.horizRoot->setZ(kZTileContent);
    st.title = ui::Text(QStringLiteral("Sound"), st.horizRoot)
        .font(12, QFont::Medium)
        .mono(false)
        .align(TextAlign::Start)
        .elide(TextElide::Right)
        .maxLines(1)
        .rect(18.0, 11.0, r.width() - 36.0, 17.0)
        .z(kZTileContent);
    st.headerHit = ui::HitArea(st.horizRoot)
        .rect(0.0, 0.0, r.width(), 30.0)
        .z(kZTileHit)
        .cursor(Qt::PointingHandCursor)
        .onClick(openVolPopover);

    constexpr qreal kRowCenterY = 45.0;
    st.lowGlyph = ui::Glyph(QStringLiteral("speaker"), 13.0, st.horizRoot)
        .pos(18.0, kRowCenterY - 6.5)
        .z(kZTileGlyph)
        .level(1.0);
    ui::HitArea(st.horizRoot)
        .rect(12.0, 33.0, 24.0, kSliderHitH)
        .z(kZTileActionHit)
        .cursor(Qt::PointingHandCursor)
        .onClick([this]() {
            if (m_editMode || !m_ctx.systemState) return;
            m_ctx.systemState->toggleMute();
            syncSoundTiles();
        });

    st.slider = ui::Capsule(ShellSlider::Style::SlimHorizontal, st.horizRoot)
        .z(kZTileHit + 0.5)
        .onDragChanged(onVolDrag)
        .onChanged(onVolChange);

    st.highGlyph = ui::Glyph(QStringLiteral("speaker"), 15.0, st.horizRoot)
        .pos(0.0, kRowCenterY - 7.5)
        .z(kZTileGlyph)
        .level(3.0);

    const std::size_t sIdx = u.sounds.size();
    st.airplayBg = ui::Box(st.horizRoot)
        .rect(0.0, 0.0, kAirplaySize, kAirplaySize)
        .curve(CornerCurve::Circular)
        .z(kZTileGlyph);
    st.airplayGlyph = ui::Glyph(QStringLiteral("airplayaudio"), 14.0, st.airplayBg)
        .pos(6.0, 6.0)
        .z(kZTileGlyphTop);
    st.airplayHit = ui::HitArea(st.airplayBg)
        .rect(0.0, 0.0, kAirplaySize, kAirplaySize)
        .z(kZTileActionHit)
        .cursor(Qt::PointingHandCursor)
        .onHover([this, sIdx](bool h) {
            if (m_editMode || sIdx >= m_ui->sounds.size()) return;
            m_ui->sounds[sIdx]->airplayHovered = h;
            syncSoundTiles();
        })
        .onClick(openVolPopover);

    attachTileEditChrome(st.shell);
    u.sounds.push_back(std::move(stPtr));
    relayoutTile(spec.id, r.width(), r.height());
}

void ControlCenterWindow::buildDisplayTile(const PlacedControl& spec, const QRectF& r, qreal rad) {
    auto& u = *m_ui;
    auto dtPtr = std::make_unique<DisplayTile>();
    dtPtr->build(u.tileLayer, spec, rad, r.width(), QStringLiteral("Display"), QStringLiteral("sun"),
                 [this](double v) {
                     if (m_editMode) return;
                     const double clamped = std::clamp(v, 0.0, 1.0);
                     if (hasBrightness()) {
                         m_ctx.brightness->setBrightness(std::clamp(qRound(clamped * 100.0), 1, 100));
                     } else {
                         m_displayPreview = clamped;
                     }
                     syncDisplayTiles();
                 });
    u.tileShells[spec.id] = &dtPtr->shell;
    attachTileEditChrome(dtPtr->shell);
    u.displays.push_back(std::move(dtPtr));
    relayoutTile(spec.id, r.width(), r.height());
}

void ControlCenterWindow::buildPluginSliderTile(const PlacedControl& spec, const ControlSpec& specDef,
                                                const QRectF& r, qreal rad) {
    auto& u = *m_ui;
    auto psPtr = std::make_unique<PluginSliderTile>();
    PluginSliderTile& ps = *psPtr;
    ps.id = spec.id;
    ps.pluginId = cc_layout::pluginIdOf(spec.id);

    const QString glyphKind = specDef.glyph.isEmpty() ? QStringLiteral("bolt") : specDef.glyph;
    const QString titleText = specDef.label.isEmpty() ? ps.pluginId : specDef.label;
    const QString tileId = spec.id;
    const QString pid = ps.pluginId;

    ps.build(
        u.tileLayer, spec, rad, r.width(), titleText, glyphKind,
        [this, tileId, pid](double v) {
            if (m_editMode) return;
            const double clamped = std::clamp(v, 0.0, 1.0);
            for (const auto& item : m_ui->pluginSliders) {
                if (item->id == tileId) {
                    item->localValue = clamped;
                    break;
                }
            }
            if (auto it = m_pluginTileCache.find(pid); it != m_pluginTileCache.end()) {
                it->value = clamped;
            }
            if (m_ctx.plugins) {
                (void)m_ctx.plugins->setControlTileValue(pid, clamped);
            }
            syncPluginSliderTiles();
        },
        [this, tileId](bool dragging) {
            for (const auto& item : m_ui->pluginSliders) {
                if (item->id == tileId) {
                    item->dragging = dragging;
                    break;
                }
            }
        });
    u.tileShells[spec.id] = &ps.shell;
    attachTileEditChrome(ps.shell);
    u.pluginSliders.push_back(std::move(psPtr));
    relayoutTile(spec.id, r.width(), r.height());
}

void ControlCenterWindow::handleToggleTileClick(const QString& tileId) {
    if (m_editMode) return;
    if (tileId == QLatin1String("keepawake")) {
        const bool next = !isKeepAwake();
        if (m_ctx.inhibitor) m_ctx.inhibitor->setActive(next);
        if (m_ctx.settings) m_ctx.settings->set(QStringLiteral("power.keepAwake"), next);
        syncToggleTiles();
    } else if (tileId == QLatin1String("darkmode")) {
        const bool next = !isDark();
        if (m_ctx.settings) {
            m_ctx.settings->set(QStringLiteral("bar.darkMode"), next);
            m_ctx.settings->set(QStringLiteral("bar.appearanceMode"),
                                next ? QStringLiteral("dark") : QStringLiteral("light"));
        } else {
            lerp::kit::Theme::instance().setDark(next);
        }
    } else if (tileId == QLatin1String("nightshift")) {
        toggleNightShift();
    } else if (tileId == QLatin1String("airplane")) {
        toggleAirplane();
    } else if (tileId == QLatin1String("focus")) {
        const bool next = !isDnd();
        if (m_ctx.notif) m_ctx.notif->setDnd(next);
        if (m_ctx.settings) m_ctx.settings->set(QStringLiteral("notifications.notifDnd"), next);
        syncToggleTiles();
    } else if (tileId == QLatin1String("record")) {
        toggleRecord();
    } else if (tileId == QLatin1String("wifi")) {
        if (m_ctx.systemState) {
            m_ctx.systemState->setWifiEnabled(!m_ctx.systemState->wifiOn());
            syncToggleTiles();
        } else {
            triggerSubPopover(QStringLiteral("wifi"));
        }
    } else if (tileId == QLatin1String("bluetooth")) {
        triggerSubPopover(QStringLiteral("bluetooth"));
    } else if (tileId == QLatin1String("gaming")) {
        const bool next = !isGaming();
        if (m_ctx.setGaming) m_ctx.setGaming(next);
        if (m_ctx.settings) m_ctx.settings->set(QStringLiteral("system.gamingMode"), next);
        syncToggleTiles();
    } else if (tileId == QLatin1String("capture")) {
        closeOverlay();
        if (m_ctx.triggerAction) m_ctx.triggerAction(QStringLiteral("screenshot"));
    } else if (tileId == QLatin1String("capture_sel")) {
        closeOverlay();
        if (m_ctx.triggerAction) m_ctx.triggerAction(QStringLiteral("screenshot_selection"));
    } else if (cc_layout::isPluginControlId(tileId)) {
        if (m_ctx.plugins) {
            const QString pid = cc_layout::pluginIdOf(tileId);
            if (m_ctx.plugins->toggleControlTile(pid)) {
                if (auto st = m_ctx.plugins->controlTileFor(pid)) {
                    m_pluginTileCache.insert(pid, *st);
                }
            }
            syncToggleTiles();
        }
    }
}

void ControlCenterWindow::buildToggleTile(const PlacedControl& spec, const ControlSpec* specDef,
                                          const QRectF& r, qreal rad) {
    auto& u = *m_ui;
    using namespace lerp::kit;

    auto ttPtr = std::make_unique<ToggleTile>();
    ToggleTile& tt = *ttPtr;
    tt.id = spec.id;
    tt.shell.init(u.tileLayer, spec, rad);
    u.tileShells[spec.id] = &tt.shell;

    const QString glyphKind = (specDef && !specDef->glyph.isEmpty()) ? specDef->glyph : QStringLiteral("bolt");
    const QString titleText = (specDef && !specDef->label.isEmpty()) ? specDef->label : spec.id;

    tt.badge = ui::Box(tt.shell.root)
        .rect(13.0, 13.0, kBadgeSize, kBadgeSize)
        .curve(CornerCurve::Circular)
        .z(kZTileBadge);
    tt.glyph = ui::Glyph(glyphKind, 16.0, tt.badge)
        .pos((kBadgeSize - 16.0) * 0.5, (kBadgeSize - 16.0) * 0.5)
        .z(kZTileGlyph);

    tt.textCol = ui::VStack(tt.shell.root)
        .z(kZTileGlyph)
        .align(FlexAlign::Start)
        .spacing(1.0)
        .children(
            ui::Text(titleText).ref(tt.title)
                .font(12, QFont::Medium)
                .mono(false)
                .align(TextAlign::Start)
                .elide(TextElide::Right)
                .wrap(true)
                .maxLines(2),
            ui::Text(QStringLiteral("Off")).ref(tt.sub)
                .font(11, QFont::Medium)
                .mono(false)
                .align(TextAlign::Start)
                .elide(TextElide::Right)
                .maxLines(1));

    const std::size_t tIdx = u.toggles.size();
    const QString tileId = spec.id;
    tt.hit = ui::HitArea(tt.shell.root)
        .rect(0.0, 0.0, r.width(), r.height())
        .z(kZTileHit)
        .cursor(Qt::PointingHandCursor)
        .onHover([this, tIdx](bool h) {
            if (m_editMode || tIdx >= m_ui->toggles.size()) return;
            m_ui->toggles[tIdx]->shell.setHovered(h);
            syncToggleTiles();
        })
        .onClick([this, tileId]() { handleToggleTileClick(tileId); });
    if (tileId == QLatin1String("wifi") || tileId == QLatin1String("bluetooth")) {
        tt.hit->onRightClick = [this, tileId]() {
            if (!m_editMode) triggerSubPopover(tileId);
        };
    }

    attachTileEditChrome(tt.shell);
    u.toggles.push_back(std::move(ttPtr));
    relayoutTile(spec.id, r.width(), r.height());
}

void ControlCenterWindow::buildEditPill(const ControlLayoutPlan& plan) {
    auto& u = *m_ui;
    using namespace lerp::kit;

    const qreal gridBottom = plan.rows > 0
        ? (static_cast<qreal>(plan.rows) * kCell + static_cast<qreal>(plan.rows - 1) * kGap)
        : 0.0;
    const QRectF editRect(static_cast<qreal>(kStagePad) + (static_cast<qreal>(kPanelWidth) - kEditPillW) * 0.5,
                          static_cast<qreal>(kStagePad) + gridBottom + kEditPillGap,
                          kEditPillW, kEditPillH);
    PlacedControl editPlaced{QStringLiteral("__edit__"), 0, 0, 1, 1, 0.0, kEditPillH};
    u.editPill.shell.init(u.stage, editPlaced, kEditPillR);
    u.editPill.restX = editRect.x();
    u.editPill.restY = editRect.y();
    ui::place(u.editPill.shell.root, editRect.x(), editRect.y(), editRect.width(), editRect.height());
    u.editPill.shell.resizeVisualRect(editRect.width(), editRect.height(), kEditPillR);
    u.editPill.shell.rect = QRectF(0.0, 0.0, editRect.width(), editRect.height());

    u.editPill.label = ui::Text(QStringLiteral("Edit Controls"), u.editPill.shell.root)
        .font(12, QFont::Medium)
        .mono(false)
        .align(TextAlign::Center)
        .elide(TextElide::None)
        .maxLines(1)
        .rect(0.0, 0.0, kEditPillW, kEditPillH)
        .z(kZTileGlyph);
    ui::HitArea(u.editPill.shell.root)
        .rect(0.0, 0.0, kEditPillW, kEditPillH)
        .z(kZTileHit)
        .cursor(Qt::PointingHandCursor)
        .onHover([this](bool h) {
            m_ui->editPill.shell.setHovered(h);
            syncEditPill();
        })
        .onClick([this]() { setEditMode(true); });
}

void ControlCenterWindow::rebuildTiles() {
    auto& u = *m_ui;

    if (u.stagger) u.stagger->clear();

    const auto oldTiles = u.tileLayer->childItems();
    for (QQuickItem* child : oldTiles) {
        disposeQuickItem(child);
    }
    disposeQuickItem(u.editPill.shell.root);

    u.nowPlaying.clear();
    u.toggles.clear();
    u.sounds.clear();
    u.displays.clear();
    u.pluginSliders.clear();
    u.tileShells.clear();
    u.editPill = {};
    m_lastArtPath.clear();

    m_builtControls = resolvedControls();
    const ControlLayoutPlan plan = computeActivePlan();

    for (const PlacedControl& spec : plan.items) {
        const QRectF r = cc_layout::tileRectFor(spec.col, spec.row, spec.w, spec.h);
        const qreal rad = cc_layout::cornerRadiusFor(spec.id, spec.w, spec.h, m_pluginSpecs);
        const ControlSpec* specDef = cc_layout::findDef(spec.id, m_pluginSpecs);

        if (spec.id == QLatin1String("nowplaying")) {
            buildNowPlayingTile(spec, r, rad);
        } else if (spec.id == QLatin1String("sound")) {
            buildSoundTile(spec, r, rad);
        } else if (spec.id == QLatin1String("display")) {
            buildDisplayTile(spec, r, rad);
        } else if (cc_layout::isPluginControlId(spec.id) && specDef && specDef->isSlider) {
            buildPluginSliderTile(spec, *specDef, r, rad);
        } else {
            buildToggleTile(spec, specDef, r, rad);
        }
    }

    buildEditPill(plan);
    refreshStaggerEntries();
    syncEditOverlays();
    syncSizeMenu();
    updateWindowGeometryAndMask();
}

void ControlCenterWindow::relayoutTile(const QString& id, qreal rw, qreal rh) {
    auto& u = *m_ui;
    using namespace lerp::kit;

    if (id == QLatin1String("nowplaying")) {
        for (const auto& npPtr : u.nowPlaying) {
            NowPlayingTile& np = *npPtr;
            const bool isStrip = (rw > 190.0 && rh < 100.0);
            np.isStrip = isStrip;
            const qreal liveRad = isStrip ? 26.0 : 28.0;
            np.shell.resizeVisualRect(rw, rh, liveRad);

            const qreal artSz = isStrip ? 40.0 : kArtSize;
            const qreal artX = isStrip ? 12.0 : 14.0;
            const qreal artY = isStrip ? (rh - artSz) * 0.5 : 14.0;
            ui::place(np.artBg, artX, artY, artSz, artSz);
            np.artImg->setFixedSize(artSz, artSz);
            ui::place(np.artImg, 0.0, 0.0, artSz, artSz);

            if (isStrip) {
                const qreal textW = std::max<qreal>(40.0, rw - 60.0 - 110.0);
                ui::place(np.title, 60.0, 15.0, textW, 18.0);
                ui::place(np.artist, 60.0, 34.0, textW, 15.0);
            } else {
                const qreal textW = std::max<qreal>(40.0, rw - 28.0);
                ui::place(np.title, 14.0, 68.0, textW, 18.0);
                ui::place(np.artist, 14.0, 86.0, textW, 15.0);
            }

            constexpr qreal kTransportW = 3.0 * kMediaBtnW + 2.0 * kMediaBtnGap;
            const qreal tx = isStrip ? (rw - kTransportW - 10.0) : (rw - kTransportW) * 0.5;
            const qreal ty = isStrip ? (rh - kMediaBtnH) * 0.5 : (rh - kMediaBtnH - 8.0);
            ui::place(np.prev.bg, tx, ty, kMediaBtnW, kMediaBtnH);
            ui::place(np.play.bg, tx + kMediaBtnW + kMediaBtnGap, ty, kMediaBtnW, kMediaBtnH);
            ui::place(np.next.bg, tx + 2.0 * (kMediaBtnW + kMediaBtnGap), ty, kMediaBtnW, kMediaBtnH);
        }
        return;
    }

    if (id == QLatin1String("sound")) {
        for (const auto& stPtr : u.sounds) {
            SoundTile& st = *stPtr;
            const bool tall = (rh > rw && rh > 96.0);
            const bool fullW = (rw > 180.0 && !tall);
            const bool modeChanged = (st.isTall != tall);
            st.isTall = tall;
            const qreal liveRad = fullW ? 26.0 : 32.0;
            st.shell.resizeVisualRect(rw, rh, liveRad);

            ui::place(st.tallRoot, 0.0, 0.0, rw, rh);
            st.tallRoot->setVisible(tall);
            ui::place(st.vertSlider, 0.0, 0.0, rw, rh);
            ui::place(st.tallGlyph, (rw - 20.0) * 0.5, rh - 36.0, 20.0, 20.0);
            ui::place(st.tallAirplayBg, (rw - 22.0) * 0.5, 10.0, 22.0, 22.0);

            ui::place(st.horizRoot, 0.0, 0.0, rw, rh);
            st.horizRoot->setVisible(!tall);
            ui::place(st.title, 18.0, 11.0, std::max<qreal>(24.0, rw - 36.0), 17.0);
            ui::place(st.headerHit, 0.0, 0.0, rw, 30.0);

            constexpr qreal kRowCenterY = 45.0;
            const qreal trackX = 39.0;
            const qreal trackEnd = fullW ? (rw - 67.0) : (rw - 18.0);
            const qreal trackW = std::max<qreal>(24.0, trackEnd - trackX);
            ui::place(st.slider, trackX, kRowCenterY - kSliderHitH * 0.5, trackW, kSliderHitH);

            st.highGlyph->setVisible(fullW);
            ui::place(st.highGlyph, rw - 60.0, kRowCenterY - 7.5, 15.0, 15.0);

            const qreal apSz = fullW ? kAirplaySize : 20.0;
            const qreal apX = fullW ? (rw - 13.0 - apSz) : (rw - 12.0 - apSz);
            const qreal apY = fullW ? (kRowCenterY - apSz * 0.5) : 9.0;
            ui::place(st.airplayBg, apX, apY, apSz, apSz);
            ui::place(st.airplayGlyph, (apSz - 14.0) * 0.5, (apSz - 14.0) * 0.5, 14.0, 14.0);
            ui::place(st.airplayHit, 0.0, 0.0, apSz, apSz);
            if (modeChanged) syncSoundTiles();
        }
        return;
    }

    if (id == QLatin1String("display")) {
        for (const auto& dtPtr : u.displays) {
            if (dtPtr->relayout(rw, rh)) syncDisplayTiles();
        }
        return;
    }

    for (const auto& psPtr : u.pluginSliders) {
        if (psPtr->id != id) continue;
        if (psPtr->relayout(rw, rh)) syncPluginSliderTiles();
        return;
    }

    for (const auto& ttPtr : u.toggles) {
        ToggleTile& tt = *ttPtr;
        if (tt.id != id) continue;
        const bool wide = (rw > 110.0);
        const bool large = (rw > 110.0 && rh > 100.0);
        const bool circleChanged = (tt.isCircle != !wide);
        tt.isCircle = !wide;
        const qreal liveRad = large ? 28.0 : 32.0;
        tt.shell.resizeVisualRect(rw, rh, liveRad);
        if (tt.hit) ui::place(tt.hit, 0.0, 0.0, rw, rh);

        if (!wide) {
            ui::place(tt.badge, (rw - kBadgeSize) * 0.5, (rh - kBadgeSize) * 0.5, kBadgeSize, kBadgeSize);
            ui::place(tt.glyph, (kBadgeSize - 20.0) * 0.5, (kBadgeSize - 20.0) * 0.5, 20.0, 20.0);
            tt.textCol->setVisible(false);
        } else {
            const qreal bx = 13.0;
            const qreal by = large ? 14.0 : (rh - kBadgeSize) * 0.5;
            ui::place(tt.badge, bx, by, kBadgeSize, kBadgeSize);
            ui::place(tt.glyph, (kBadgeSize - 16.0) * 0.5, (kBadgeSize - 16.0) * 0.5, 16.0, 16.0);

            const qreal tx = large ? 14.0 : 58.0;
            const qreal ty = large ? 60.0 : 0.0;
            const qreal tw = std::max<qreal>(44.0, rw - tx - 10.0);
            const qreal th = large ? std::max<qreal>(24.0, rh - 74.0) : rh;
            tt.textCol->setVisible(true);
            tt.textCol->setJustify(large ? FlexJustify::End : FlexJustify::Center);
            tt.title->setFontSize(large ? 13 : 12);
            tt.title->setFixedWidth(tw);
            tt.sub->setFixedWidth(tw);
            ui::place(tt.textCol, tx, ty, tw, th);
            tt.textCol->relayout(true);
        }

        if (circleChanged) syncToggleTiles();
        break;
    }
}

bool ControlCenterWindow::applyCommittedLayoutInPlace() {
    auto& u = *m_ui;
    const ControlLayoutPlan plan = computeActivePlan();
    if (static_cast<std::size_t>(plan.items.size()) != u.tileShells.size()) return false;
    for (const PlacedControl& item : plan.items) {
        if (!u.tileShells.contains(item.id)) return false;
    }

    m_builtControls = resolvedControls();

    for (const PlacedControl& item : plan.items) {
        GlassTileShell* sh = u.tileShells[item.id];
        if (!sh || !sh->root) return false;
        sh->placed = item;
        const QRectF target = cc_layout::tileRectFor(item.col, item.row, item.w, item.h);
        const QRectF from(sh->root->x(), sh->root->y(), sh->root->width(), sh->root->height());

        const bool geomChanged = std::abs(from.x() - target.x()) > 0.5
            || std::abs(from.y() - target.y()) > 0.5
            || std::abs(from.width() - target.width()) > 0.5
            || std::abs(from.height() - target.height()) > 0.5;

        if (!geomChanged) {
            sh->rect = target;
            continue;
        }

        if (isReduceMotion()) {
            sh->root->setPosition(target.topLeft());
            relayoutTile(item.id, target.width(), target.height());
            sh->rect = target;
        } else {
            sh->rect = target;
            QPointer<QQuickItem> itemPtr(sh->root);
            const QString tid = item.id;
            lerp::kit::Motion::animateScalar(
                sh->root, "ccTileMorph", 0.0, 1.0, 180, QEasingCurve::OutCubic,
                [this, itemPtr, tid, from, target](qreal t) {
                    auto* rootItem = itemPtr.data();
                    if (!rootItem) return;
                    const QRectF cur = motion::lerpRect(from, target, t);
                    rootItem->setPosition(cur.topLeft());
                    relayoutTile(tid, cur.width(), cur.height());
                });
        }
    }

    // Reposition Edit Controls pill below updated row count (for when user exits Edit Mode).
    if (u.editPill.shell.root) {
        const qreal gridBottom = plan.rows > 0
            ? (static_cast<qreal>(plan.rows) * kCell + static_cast<qreal>(plan.rows - 1) * kGap)
            : 0.0;
        u.editPill.restY = static_cast<qreal>(kStagePad) + gridBottom + kEditPillGap;
        u.editPill.shell.root->setY(u.editPill.restY);
    }

    refreshStaggerEntries();
    syncAllStates();
    syncEditOverlays();
    updateWindowGeometryAndMask();
    return true;
}

void ControlCenterWindow::syncEditOverlays() {
    auto& u = *m_ui;
    const ControlLayoutPlan plan = computeActivePlan();
    m_gridRows = m_editMode ? std::max(2, plan.rows + 1) : plan.rows;
    const qreal gridH = m_gridRows > 0
        ? (static_cast<qreal>(m_gridRows) * kCell + static_cast<qreal>(m_gridRows - 1) * kGap)
        : 0.0;
    ui::place(u.gridRoot, static_cast<qreal>(kStagePad), static_cast<qreal>(kStagePad),
              static_cast<qreal>(kPanelWidth), gridH);
    ui::place(u.slotLayer, 0.0, 0.0, static_cast<qreal>(kPanelWidth), gridH);
    ui::place(u.tileLayer, 0.0, 0.0, static_cast<qreal>(kPanelWidth), gridH);

    // Sync edit mode scale & chrome visibility on every tile.
    for (auto& [id, sh] : u.tileShells) {
        if (!sh || !sh->root) continue;
        const bool isMoving = (m_movingId == id);
        if (sh->editDrag) sh->editDrag->setVisible(m_editMode);
        if (sh->editChrome) sh->editChrome->setVisible(m_editMode && !isMoving);
        if (!isMoving) {
            sh->root->setScale(m_editMode ? 0.985 : 1.0);
        }
    }

    if (u.editPill.shell.root) {
        u.editPill.shell.root->setVisible(!m_editMode);
        if (m_editMode) u.editPill.shell.deactivate();
    }

    // Build / pool circular empty slot guides behind unoccupied cells in Edit Mode
    // (never deleteLater() mid-drag to avoid frame flashes).
    const int neededSlots = m_editMode ? (m_gridRows * kCols) : 0;
    while (u.slotDots.size() < neededSlots) {
        u.slotDots.push_back(
            ui::Box(u.slotLayer)
                .rect(0.0, 0.0, kCell, kCell)
                .curve(lerp::kit::CornerCurve::Circular)
                .z(0.0)
                .visible(false));
    }
    for (int i = neededSlots; i < u.slotDots.size(); ++i) {
        u.slotDots[i]->setVisible(false);
    }

    const bool dark = isCcGlassDark();
    const OverlayPalette ovPal = overlayPalette(dark);
    const QColor dotBg = withAlpha(ovPal.fg, dark ? 14 : 22);
    const QColor dotBorder = withAlpha(ovPal.fg, dark ? 38 : 26);

    for (int idx = 0; idx < neededSlots; ++idx) {
        const int sCol = idx % kCols;
        const int sRow = idx / kCols;
        const qreal sx = static_cast<qreal>(sCol) * kStep;
        const qreal sy = static_cast<qreal>(sRow) * kStep;

        bool covered = false;
        if (m_resizingRect.has_value()) {
            const QRectF& rr = *m_resizingRect;
            if (sx + kCell * 0.8 > rr.x() && sx + kCell * 0.2 < rr.x() + rr.width()
                && sy + kCell * 0.8 > rr.y() && sy + kCell * 0.2 < rr.y() + rr.height()) {
                covered = true;
            }
        }
        if (!covered) {
            for (const PlacedControl& it : plan.items) {
                if (it.id == m_movingId || it.id == m_addingId) continue;
                if (sCol >= it.col && sCol < it.col + it.w && sRow >= it.row && sRow < it.row + it.h) {
                    covered = true;
                    break;
                }
            }
        }

        auto* dot = u.slotDots[idx];
        ui::place(dot, sx, sy, kCell, kCell);
        dot->setCustomBackground(dotBg, kCircleRadius);
        dot->setCustomBorder(dotBorder, 0.8);
        dot->setVisible(!covered);
    }

    // Drop footprint indicator while dragging a tile or dragging from Controls Gallery.
    if (u.dropGuide) {
        const bool showDrop = m_dropSlot.has_value() && m_resizingId.isEmpty();
        u.dropGuide->setVisible(showDrop);
        if (showDrop) {
            const DropSlot& ds = *m_dropSlot;
            const QRectF dr = cc_layout::tileRectFor(ds.col, ds.row, ds.w, ds.h);
            const qreal rad = cc_layout::cornerRadiusFor(ds.id, ds.w, ds.h, m_pluginSpecs);
            u.dropGuide->setCornerCurve(rad < kCircleRadius ? lerp::kit::CornerCurve::Continuous
                                                            : lerp::kit::CornerCurve::Circular);
            ui::place(u.dropGuide, dr.x(), dr.y(), dr.width(), dr.height());
            u.dropGuide->setCustomBackground(withAlpha(ovPal.fg, dark ? 36 : 22), rad);
            u.dropGuide->setCustomBorder(withAlpha(ovPal.fg, dark ? 108 : 62), 1.5);
        }
    }
}

void ControlCenterWindow::applyPreviewLayout() {
    auto& u = *m_ui;
    const ControlLayoutPlan plan = computeActivePlan();

    // Reposition all non-dragged / non-resized tiles smoothly in place.
    for (const PlacedControl& item : plan.items) {
        if (item.id == m_movingId || item.id == m_resizingId) continue;
        auto it = u.tileShells.find(item.id);
        if (it == u.tileShells.end() || !it->second || !it->second->root) continue;
        GlassTileShell* sh = it->second;
        const QRectF target = cc_layout::tileRectFor(item.col, item.row, item.w, item.h);
        if (std::abs(sh->root->x() - target.x()) > 0.5 || std::abs(sh->root->y() - target.y()) > 0.5) {
            if (isReduceMotion()) {
                sh->root->setPosition(target.topLeft());
            } else {
                const QPointF from = sh->root->position();
                QPointer<QQuickItem> itemPtr(sh->root);
                lerp::kit::Motion::animateScalar(
                    sh->root, "ccTileMove", 0.0, 1.0, 180, QEasingCurve::OutCubic,
                    [itemPtr, from, target](qreal t) {
                        if (auto* rootItem = itemPtr.data()) {
                            rootItem->setPosition(QPointF(motion::lerpVal(from.x(), target.x(), t),
                                                          motion::lerpVal(from.y(), target.y(), t)));
                        }
                    });
            }
        }
    }

    syncEditOverlays();
    updateWindowGeometryAndMask();
}

void ControlCenterWindow::syncSizeMenu() {
    auto& u = *m_ui;
    using namespace lerp::kit;

    if (u.sizeMenu) {
        disposeQuickItem(u.sizeMenu);
        u.sizeMenu = nullptr;
    }
    u.sizeMenuRect = {};

    const bool active = m_editMode && !m_sizeMenuTileId.isEmpty()
        && u.tileShells.contains(m_sizeMenuTileId);
    u.sizeMenuScrim->setVisible(active);
    if (!active) {
        updateWindowGeometryAndMask();
        return;
    }

    GlassTileShell* anchorShell = u.tileShells[m_sizeMenuTileId];
    const ControlSpec* spec = cc_layout::findDef(m_sizeMenuTileId, m_pluginSpecs);
    if (!anchorShell || !spec) return;

    const bool dark = isCcGlassDark();
    const int curW = anchorShell->placed.w;
    const int curH = anchorShell->placed.h;

    const int nSizes = static_cast<int>(spec->sizes.size());
    const qreal menuH = kSizeMenuPad * 2.0
        + (nSizes > 0 ? (20.0 + nSizes * (kSizeMenuRowH + 2.0) + 9.0) : 0.0)
        + kSizeMenuRowH;

    const QRectF aRect(anchorShell->root->x() + kStagePad, anchorShell->root->y() + kStagePad,
                       anchorShell->root->width(), anchorShell->root->height());
    const qreal stageH = std::max<qreal>(static_cast<qreal>(m_panelHeight), aRect.bottom() + menuH + 12.0);
    const qreal mx = std::clamp(aRect.center().x() - kSizeMenuW * 0.5,
                                static_cast<qreal>(kStagePad) + 4.0,
                                static_cast<qreal>(kStagePad + kPanelWidth) - kSizeMenuW - 4.0);
    const qreal belowY = aRect.bottom() + 4.0;
    const qreal aboveY = aRect.top() - menuH - 4.0;
    const qreal my = (belowY + menuH <= stageH - 4.0)
        ? belowY
        : std::max<qreal>(static_cast<qreal>(kStagePad) + 4.0, aboveY);

    u.sizeMenuRect = QRectF(mx, my, kSizeMenuW, menuH);

    const lerp::kit::Palette base = policy::themePalette(dark);
    auto* menu = new QQuickItem(u.stage);
    menu->setZ(kZSizeMenu);
    ui::place(menu, mx, my, kSizeMenuW, menuH);
    u.sizeMenu = menu;

    ui::Box(menu)
        .rect(0.0, 0.0, kSizeMenuW, menuH)
        .curve(CornerCurve::Continuous)
        .bg(withAlpha(base.popoverBg, dark ? 240 : 244), kSizeMenuRadius)
        .border(withAlpha(base.text, dark ? 42 : 28), 0.9)
        .z(1.0);

    const QColor fg = base.text;
    const QColor fg2 = withAlpha(base.text, dark ? 145 : 128);
    const QColor hovBg = withAlpha(base.text, dark ? 36 : 20);
    const qreal innerW = kSizeMenuW - kSizeMenuPad * 2.0;
    const QString tid = m_sizeMenuTileId;
    qreal y = kSizeMenuPad;

    auto addMenuRow = [&](qreal rowY, const QString& labelText, const QColor& labelColor,
                          QFont::Weight weight, bool checked, const QColor& rowHoverBg,
                          std::function<void()> onClick) {
        FlexItem* rowBg = ui::Box(menu)
            .rect(kSizeMenuPad, rowY, innerW, kSizeMenuRowH)
            .curve(CornerCurve::Continuous)
            .bg(QColor(Qt::transparent), 8.0)
            .z(2.0);
        if (checked) {
            ui::Icon(IconId::Check, rowBg)
                .iconSize(12.0)
                .stroke(2.4)
                .color(labelColor)
                .pos(8.0, (kSizeMenuRowH - 12.0) * 0.5)
                .width(12.0)
                .height(12.0);
        }
        ui::Text(labelText, rowBg)
            .font(12, weight)
            .mono(false)
            .align(TextAlign::Start)
            .elide(TextElide::Right)
            .maxLines(1)
            .color(labelColor)
            .rect(26.0, 0.0, innerW - 34.0, kSizeMenuRowH);
        ui::HitArea(rowBg)
            .rect(0.0, 0.0, innerW, kSizeMenuRowH)
            .z(4.0)
            .cursor(Qt::PointingHandCursor)
            .onHover([rowBg, rowHoverBg](bool h) {
                rowBg->setCustomBackground(h ? rowHoverBg : QColor(Qt::transparent), 8.0);
            })
            .onClick(std::move(onClick));
    };

    if (nSizes > 0) {
        ui::Text(QStringLiteral("Size"), menu)
            .font(11, QFont::Medium)
            .mono(false)
            .align(TextAlign::Start)
            .elide(TextElide::Right)
            .maxLines(1)
            .color(fg2)
            .rect(kSizeMenuPad + 10.0, y + 2.0, innerW - 12.0, 16.0)
            .z(2.0);
        y += 20.0;

        for (const ControlSize& s : spec->sizes) {
            const bool selected = (s.w == curW && s.h == curH);
            const int sw = s.w;
            const int sh = s.h;
            addMenuRow(y, cc_layout::sizeLabel(sw, sh), fg,
                       selected ? QFont::DemiBold : QFont::Medium, selected, hovBg,
                       [this, tid, sw, sh]() {
                           m_sizeMenuTileId.clear();
                           syncSizeMenu();
                           handleSetSizeControl(tid, sw, sh);
                       });
            y += kSizeMenuRowH + 2.0;
        }

        ui::makeHairline(menu, kSizeMenuPad + 6.0, y + 3.0, innerW - 12.0,
                         withAlpha(base.text, dark ? 28 : 22));
        y += 9.0;
    }

    const QColor danger = recordRed();
    addMenuRow(y, QStringLiteral("Remove"), danger, QFont::Medium, false,
               withAlpha(danger, 46), [this, tid]() {
                   m_sizeMenuTileId.clear();
                   syncSizeMenu();
                   handleRemoveControl(tid);
               });

    updateWindowGeometryAndMask();
}

} // namespace lerp::shell

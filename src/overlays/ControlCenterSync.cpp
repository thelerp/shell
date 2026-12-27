#include "overlays/ControlCenterInternal.hpp"

#include "ShellSystemState.hpp"

#include "platform/HyprClient.hpp"
#include "platform/MprisClient.hpp"
#include "platform/NotifDaemon.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"

#include <lerp/core/AudioBridge.h>
#include <lerp/core/BluetoothBridge.h>
#include <lerp/core/Brightness.h>
#include <lerp/core/NetworkBridge.h>
#include <lerp/core/NetworkHelpers.h>
#include <lerp/core/RecorderBridge.h>
#include <lerp/core/SystemInhibitor.h>
#include <lerp/core/TypedSettings.h>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScreen>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>

namespace lerp::shell {

using namespace cc_internal;

void ControlCenterWindow::syncTheme() {
    syncAllStates();
    syncEditOverlays();
    if (!m_sizeMenuTileId.isEmpty()) syncSizeMenu();
}

void ControlCenterWindow::syncAllStates() {
    syncNowPlaying();
    syncToggleTiles();
    syncSoundTiles();
    syncDisplayTiles();
    syncPluginSliderTiles();
    syncEditPill();
}

void ControlCenterWindow::syncNowPlaying() {
    auto& u = *m_ui;
    const OverlayPalette pal = currentPalette(true);
    const bool dark = pal.dark;
    const bool glassEnabled = isGlassEnabled();
    const bool reduceTransp = isReduceTransparency();

    const bool hasPlayer = m_ctx.mpris && m_ctx.mpris->hasPlayer();
    const PlayerState st = hasPlayer ? m_ctx.mpris->activePlayer() : PlayerState{};
    const bool playing = hasPlayer && m_ctx.mpris->isPlaying();

    QString artPath;
    if (hasPlayer && !st.artUrl.isEmpty()) {
        const QUrl url(st.artUrl);
        const QString local = url.isLocalFile() ? url.toLocalFile() : st.artUrl;
        if (QDir::isAbsolutePath(local) && QFileInfo::exists(local)) artPath = local;
    }
    const bool artChanged = (artPath != m_lastArtPath);
    if (artChanged) m_lastArtPath = artPath;
    const bool hasArt = !artPath.isEmpty();

    const QColor fg = pal.fg;
    const QColor fg2 = withAlpha(fg, dark ? 166 : 145);
    const QColor artFill = withAlpha(fg, dark ? 31 : 22);

    for (const auto& npPtr : u.nowPlaying) {
        NowPlayingTile& np = *npPtr;
        np.shell.syncGlass(glassEnabled, reduceTransp, pal);
        np.artBg->setCustomBackground(artFill, kArtRadius);
        if (hasArt) {
            np.artBg->setCustomBorder(withAlpha(fg, dark ? 36 : 26), 1.0);
        } else {
            np.artBg->setCustomBorder(QColor(Qt::transparent), 0.0);
        }
        if (artChanged || np.artImg->isVisible() != hasArt) {
            if (hasArt) np.artImg->setFilePath(artPath);
            else np.artImg->clear();
            np.artImg->setVisible(hasArt);
        }

        np.title->setText(!st.title.trimmed().isEmpty() ? st.title.trimmed() : QStringLiteral("Not Playing"));
        np.title->setCustomColor(fg);

        const QString artistText = hasPlayer ? st.artist.trimmed() : QString();
        np.artist->setText(artistText);
        np.artist->setCustomColor(fg2);
        np.artist->setVisible(!artistText.isEmpty());

        np.play.glyph->setKind(playing ? QStringLiteral("pause") : QStringLiteral("play"));
        np.prev.sync(dark, hasPlayer);
        np.play.sync(dark, hasPlayer);
        np.next.sync(dark, hasPlayer);
    }
}

void ControlCenterWindow::syncToggleTiles() {
    auto& u = *m_ui;
    const OverlayPalette pal = currentPalette(true);
    const bool dark = pal.dark;
    const bool appDark = isDark();
    const bool glassEnabled = isGlassEnabled();
    const bool reduceTransp = isReduceTransparency();

    const QColor fg = pal.fg;
    const QColor fg2 = withAlpha(fg, dark ? 166 : 145);
    const QColor badgeOff = withAlpha(fg, dark ? 41 : 28);

    const bool keepAwake = isKeepAwake();
    const bool dnd = isDnd();
    const bool nightOn = m_ctx.settings && m_ctx.settings->system().nightOn.get();
    const bool rec = m_ctx.recorder && m_ctx.recorder->running();
    const bool gaming = isGaming();
    const auto* st = m_ctx.systemState;
    const bool wifiOn = st && st->wifiOn();
    const QString wifiSsid = st ? st->wifiSsid() : QString();
    const qreal wifiLevel = st ? sys::wifiSignalLevel(st->wifiSignal(), wifiOn && !wifiSsid.isEmpty()) : 0.0;
    const bool btOn = st && st->btOn();
    const bool showEth = (st && st->ethernetUp()) && wifiSsid.isEmpty();

    for (const auto& ttPtr : u.toggles) {
        ToggleTile& tt = *ttPtr;
        bool active = false;
        QString subtitle = QStringLiteral("Off");
        QColor badgeOnBg = solidWhiteOn();
        QColor badgeOnGlyph = darkGlyphOnWhite();
        QColor solidOnBg = solidWhiteOn();
        QColor solidOnHover = solidWhiteHover();
        QColor solidOnGlyph = darkGlyphOnWhite();

        if (tt.id == QLatin1String("keepawake")) {
            active = keepAwake;
            subtitle = active ? QStringLiteral("On") : QStringLiteral("Off");
        } else if (tt.id == QLatin1String("darkmode")) {
            active = appDark;
            subtitle = active ? QStringLiteral("On") : QStringLiteral("Off");
        } else if (tt.id == QLatin1String("nightshift")) {
            active = nightOn;
            subtitle = active ? QStringLiteral("On") : QStringLiteral("Off");
        } else if (tt.id == QLatin1String("airplane")) {
            active = m_airplaneOn;
            subtitle = active ? QStringLiteral("On") : QStringLiteral("Off");
        } else if (tt.id == QLatin1String("focus")) {
            active = dnd;
            subtitle = active ? QStringLiteral("On") : QStringLiteral("Off");
            badgeOnBg = focusIndigo();
            badgeOnGlyph = lerp::kit::Theme::readableOn(badgeOnBg);
        } else if (tt.id == QLatin1String("record")) {
            active = rec;
            subtitle = active ? QStringLiteral("Recording") : QStringLiteral("Off");
            tt.glyph->setKind(active ? QStringLiteral("stoprec") : QStringLiteral("record"));
            badgeOnBg = recordRed();
            badgeOnGlyph = lerp::kit::Theme::readableOn(badgeOnBg);
            solidOnBg = recordRed();
            solidOnHover = solidOnBg.lighter(108);
            solidOnGlyph = badgeOnGlyph;
        } else if (tt.id == QLatin1String("wifi")) {
            active = wifiOn || showEth;
            tt.glyph->setKind(showEth ? QStringLiteral("ethernet") : QStringLiteral("wifi"));
            tt.glyph->setLevel(wifiOn ? (wifiLevel > 0.0 ? wifiLevel : 1.0) : 3.0);
            tt.glyph->setFlag(!wifiOn && !showEth);
            if (tt.title) tt.title->setText(showEth ? QStringLiteral("Ethernet") : QStringLiteral("Wi-Fi"));
            subtitle = showEth ? QStringLiteral("Connected")
                : (!wifiOn ? QStringLiteral("Off")
                    : (!wifiSsid.isEmpty() ? wifiSsid : QStringLiteral("Not Connected")));
            badgeOnBg = solidWhiteOn();
            badgeOnGlyph = pal.accent;
        } else if (tt.id == QLatin1String("bluetooth")) {
            active = btOn;
            tt.glyph->setFlag(!btOn);
            subtitle = active ? QStringLiteral("On") : QStringLiteral("Off");
            badgeOnBg = solidWhiteOn();
            badgeOnGlyph = pal.accent;
        } else if (tt.id == QLatin1String("gaming")) {
            active = gaming;
            subtitle = active ? QStringLiteral("On") : QStringLiteral("Off");
            badgeOnBg = gamingGreen();
            badgeOnGlyph = lerp::kit::Theme::readableOn(badgeOnBg);
            solidOnBg = gamingGreen();
            solidOnHover = solidOnBg.lighter(108);
            solidOnGlyph = badgeOnGlyph;
        } else if (tt.id == QLatin1String("capture") || tt.id == QLatin1String("capture_sel")) {
            active = false;
            subtitle.clear();
        } else if (cc_layout::isPluginControlId(tt.id)) {
            const QString pid = cc_layout::pluginIdOf(tt.id);
            const auto it = m_pluginTileCache.constFind(pid);
            if (it != m_pluginTileCache.cend()) {
                const plugin::ControlTileState& state = it.value();
                active = state.active;
                if (tt.glyph) {
                    tt.glyph->setKind(state.icon.isEmpty() ? QStringLiteral("bolt") : state.icon);
                    tt.glyph->setFlag(false);
                }
                if (tt.title) {
                    tt.title->setText(state.title.isEmpty() ? pid : state.title);
                }
                subtitle = !state.subtitle.isEmpty()
                    ? state.subtitle
                    : (active ? QStringLiteral("On") : QStringLiteral("Off"));
            } else {
                active = false;
                subtitle = QStringLiteral("Off");
            }
            badgeOnBg = pal.accent;
            badgeOnGlyph = lerp::kit::Theme::readableOn(pal.accent);
            solidOnBg = pal.accent;
            solidOnHover = pal.accent.lighter(108);
            solidOnGlyph = lerp::kit::Theme::readableOn(pal.accent);
        }

        if (tt.isCircle) {
            tt.shell.syncGlass(glassEnabled, reduceTransp, pal, active, solidOnBg, solidOnHover);
            if (tt.badge) {
                tt.badge->setCustomBackground(QColor(Qt::transparent), kBadgeSize * 0.5);
            }
            tt.glyph->setColor(active ? solidOnGlyph : fg);
        } else {
            tt.shell.syncGlass(glassEnabled, reduceTransp, pal, false);
            if (tt.badge) {
                tt.badge->setCustomBackground(active ? badgeOnBg : badgeOff, kBadgeSize * 0.5);
            }
            tt.glyph->setColor(active ? badgeOnGlyph : fg);
            if (tt.title) tt.title->setCustomColor(fg);
            if (tt.sub) {
                tt.sub->setText(subtitle);
                tt.sub->setCustomColor(fg2);
                tt.sub->setVisibleInLayout(!subtitle.isEmpty());
            }
        }
    }
}

void ControlCenterWindow::syncSoundTiles() {
    auto& u = *m_ui;
    const OverlayPalette pal = currentPalette(true);
    const bool dark = pal.dark;
    const bool glassEnabled = isGlassEnabled();
    const bool reduceTransp = isReduceTransparency();

    const QColor fg = pal.fg;
    const QColor trackBg = withAlpha(fg, dark ? 56 : 41);
    const QColor vertFill = withAlpha(dark ? solidWhiteOn() : QColor(Qt::white), dark ? 235 : 242);
    const QColor apBg = withAlpha(fg, dark ? 41 : 28);
    const QColor apHover = withAlpha(fg, dark ? 66 : 46);
    const double maxVol = policy::maxSinkVolume(m_ctx);
    const double curVol = m_ctx.systemState ? m_ctx.systemState->volume() : 0.41;
    const bool muted = m_ctx.systemState ? m_ctx.systemState->muted() : false;
    const double shown = muted ? 0.0 : std::clamp(curVol / maxVol, 0.0, 1.0);

    for (const auto& stPtr : u.sounds) {
        SoundTile& st = *stPtr;
        st.shell.syncGlass(glassEnabled, reduceTransp, pal);
        if (st.vertSlider) {
            st.vertSlider->setColors(QColor(), vertFill);
            st.vertSlider->setValue(shown);
        }
        if (st.tallGlyph) {
            st.tallGlyph->setLevel(sys::speakerGlyphLevel(curVol, muted));
            st.tallGlyph->setColor(shown > 0.24 ? darkGlyphOnWhite() : fg);
        }
        if (st.tallAirplayBg && st.tallAirplayGlyph) {
            st.tallAirplayBg->setCustomBackground(QColor(Qt::transparent), 11.0);
            st.tallAirplayGlyph->setColor(shown > 0.88 ? darkGlyphOnWhite() : fg);
        }
        if (st.title) st.title->setCustomColor(fg);
        if (st.lowGlyph) {
            st.lowGlyph->setLevel(muted ? 0.0 : 1.0);
            st.lowGlyph->setColor(muted ? withAlpha(fg, dark ? 115 : 96) : fg);
        }
        if (st.slider) {
            st.slider->setColors(trackBg, fg);
            st.slider->setValue(shown);
        }
        if (st.highGlyph) {
            st.highGlyph->setLevel(3.0);
            st.highGlyph->setColor(fg);
        }
        if (st.airplayBg && st.airplayGlyph) {
            const qreal rad = st.airplayBg->width() * 0.5;
            st.airplayBg->setCustomBackground(st.airplayHovered ? apHover : apBg, rad);
            st.airplayGlyph->setColor(fg);
        }
    }
}

void ControlCenterWindow::syncDisplayTiles() {
    auto& u = *m_ui;
    const OverlayPalette pal = currentPalette(true);
    const bool glassEnabled = isGlassEnabled();
    const bool reduceTransp = isReduceTransparency();
    const double val = hasBrightness()
        ? std::clamp(static_cast<double>(m_ctx.brightness->value()), 0.0, 1.0)
        : m_displayPreview;

    for (const auto& dtPtr : u.displays) {
        dtPtr->syncVisuals(glassEnabled, reduceTransp, pal, val);
    }
}

void ControlCenterWindow::syncPluginSliderTiles() {
    auto& u = *m_ui;
    const OverlayPalette pal = currentPalette(true);
    const bool glassEnabled = isGlassEnabled();
    const bool reduceTransp = isReduceTransparency();

    for (const auto& psPtr : u.pluginSliders) {
        PluginSliderTile& ps = *psPtr;
        const auto it = m_pluginTileCache.constFind(ps.pluginId);
        const bool hasState = (it != m_pluginTileCache.cend());
        const double val = ps.dragging
            ? ps.localValue
            : (hasState ? std::clamp(it->value, 0.0, 1.0) : ps.localValue);
        if (!ps.dragging && hasState) {
            ps.localValue = val;
        }
        const QString glyphKind = (hasState && !it->icon.isEmpty()) ? it->icon : QStringLiteral("bolt");
        const QString titleText = (hasState && !it->title.isEmpty()) ? it->title : ps.pluginId;
        ps.syncVisuals(glassEnabled, reduceTransp, pal, val, glyphKind, titleText);
    }
}

void ControlCenterWindow::syncEditPill() {
    auto& pill = m_ui->editPill;
    if (!pill.shell.root || !pill.label) return;
    if (m_editMode) {
        pill.shell.root->setVisible(false);
        pill.shell.deactivate();
        return;
    }
    pill.shell.root->setVisible(true);
    const OverlayPalette pal = currentPalette(true);
    const bool dark = pal.dark;

    pill.shell.syncGlass(isGlassEnabled(), isReduceTransparency(), pal);
    const QColor textCol = pill.shell.isHovered()
        ? pal.fg
        : withAlpha(pal.fg, dark ? 185 : 165);
    pill.label->setCustomColor(textCol);
}

void ControlCenterWindow::refreshAirplane() {
    if (sys::hasRfkillWlanDevice()) {
        m_airplaneOn = m_ctx.actions ? m_ctx.actions->isWifiRfkillBlocked() : false;
    }
    syncToggleTiles();
}

void ControlCenterWindow::toggleAirplane() {
    const bool next = !m_airplaneOn;
    m_airplaneOn = next;
    if (next) {
        m_preAirplaneWifi = m_ctx.systemState && m_ctx.systemState->wifiOn();
        if (m_ctx.systemState && m_preAirplaneWifi) {
            m_ctx.systemState->setWifiEnabled(false);
        }
    } else if (m_ctx.systemState && m_preAirplaneWifi) {
        m_ctx.systemState->setWifiEnabled(true);
    }
    (void)NetworkHelpers::setRfkillDevice(QStringLiteral("wlan"), next, QStringLiteral("/dev/rfkill"));
    (void)NetworkHelpers::setRfkillDevice(QStringLiteral("bluetooth"), next, QStringLiteral("/dev/rfkill"));
    syncToggleTiles();
}

void ControlCenterWindow::toggleNightShift() {
    const bool next = !(m_ctx.settings && m_ctx.settings->system().nightOn.get());
    if (m_ctx.settings) m_ctx.settings->set(QStringLiteral("system.nightOn"), next);
    if (m_ctx.actions) {
        const int temp = m_ctx.settings ? m_ctx.settings->system().nightTemp.get() : 4000;
        m_ctx.actions->setNightLight(next, temp);
    }
    syncToggleTiles();
}

void ControlCenterWindow::toggleRecord() {
    if (m_ctx.triggerAction) {
        m_ctx.triggerAction(QStringLiteral("record"));
    }
    syncToggleTiles();
}

bool ControlCenterWindow::hasHardwareFor(const QString& id) const {
    const QString clean = cc_layout::entryId(id);
    if (clean == QLatin1String("wifi")) return m_ctx.systemState && m_ctx.systemState->wifiPresent();
    if (clean == QLatin1String("bluetooth")) return m_ctx.systemState && m_ctx.systemState->btPresent();
    if (cc_layout::isPluginControlId(clean)) {
        return m_pluginTileCache.contains(cc_layout::pluginIdOf(clean));
    }
    return true;
}

cc_layout::VisibilityFilter ControlCenterWindow::hardwareFilter() const {
    return [this](const QString& id) { return hasHardwareFor(id); };
}

QVector<ControlSpec> ControlCenterWindow::galleryCatalog() const {
    QVector<ControlSpec> out;
    for (const ControlSpec& spec : cc_layout::builtInSpecs()) {
        if (hasHardwareFor(spec.id)) out.push_back(spec);
    }
    for (const ControlSpec& spec : m_pluginSpecs) {
        if (hasHardwareFor(spec.id)) out.push_back(spec);
    }
    return out;
}

QSet<QString> ControlCenterWindow::placedControlIds() const {
    QSet<QString> ids;
    const QStringList visible = [&]() {
        QStringList v;
        for (const QString& e : resolvedControls()) {
            if (hasHardwareFor(e)) v.push_back(e);
        }
        return v;
    }();
    const ControlLayoutPlan plan = cc_layout::layout(visible, kCell, kGap, kGap, m_pluginSpecs);
    for (const PlacedControl& item : plan.items) {
        ids.insert(item.id);
    }
    return ids;
}

ControlLayoutPlan ControlCenterWindow::computeActivePlan() const {
    const QStringList source = m_previewControls.has_value() ? *m_previewControls : resolvedControls();
    QStringList visible;
    visible.reserve(source.size());
    for (const QString& entry : source) {
        if (hasHardwareFor(entry)) visible.push_back(entry);
    }
    return cc_layout::layout(visible, kCell, kGap, kGap, m_pluginSpecs);
}

QStringList ControlCenterWindow::resolvedControls() const {
    if (m_ctx.settings) {
        const QStringList list = m_ctx.settings->bar().ccControls.get();
        if (!list.isEmpty()) return list;
    }
    return cc_layout::defaultControls();
}

bool ControlCenterWindow::isKeepAwake() const {
    return m_ctx.inhibitor
        ? m_ctx.inhibitor->isActive()
        : (m_ctx.settings && m_ctx.settings->power().keepAwake.get());
}

bool ControlCenterWindow::isDnd() const {
    return m_ctx.notif
        ? m_ctx.notif->dnd()
        : (m_ctx.settings && m_ctx.settings->notifications().notifDnd.get());
}

bool ControlCenterWindow::isGaming() const {
    return m_ctx.gamingActive
        ? m_ctx.gamingActive()
        : (m_ctx.settings && m_ctx.settings->system().gamingMode.get());
}

bool ControlCenterWindow::hasBrightness() const {
    return m_ctx.brightness && m_ctx.brightness->available();
}

} // namespace lerp::shell

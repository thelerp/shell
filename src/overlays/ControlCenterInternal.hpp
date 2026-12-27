#pragma once

#include "overlays/ControlCenterWindow.hpp"
#include "ui/ShellWidgets.hpp"

#include <lerp/kit/Declarative.hpp>
#include <lerp/kit/Glyphs.hpp>
#include <lerp/kit/LerpKit.hpp>

#include <QColor>
#include <QHoverEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QQuickItem>
#include <QQuickPaintedItem>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace lerp::shell {

class CoalescedProcess;

namespace cc_internal {

inline constexpr int kCols = cc_layout::kCols;
inline constexpr qreal kCell = cc_layout::kCell;
inline constexpr qreal kGap = cc_layout::kGap;
inline constexpr qreal kStep = cc_layout::kStep;
inline constexpr int kPanelWidth = 292; // 4 * 64 + 3 * 12
inline constexpr int kStagePad = 8;     // transparent margin so -3px remove badges & 1.04x drag scale never clip
inline constexpr int kWindowWidth = kPanelWidth + 2 * kStagePad;
inline constexpr int kTopGap = 8;
inline constexpr int kRightMargin = 12;

inline constexpr qreal kCircleRadius = 32.0;
inline constexpr qreal kEditPillGap = 14.0;
inline constexpr qreal kEditPillW = 102.0;
inline constexpr qreal kEditPillH = 28.0;
inline constexpr qreal kEditPillR = 14.0;
inline constexpr qreal kAnimBottomPad = 20.0;

inline constexpr int kPanelOpenMs = 320;
inline constexpr int kPanelCloseMs = 150;
inline constexpr int kTileOpenMs = 400;
inline constexpr int kTileRowStaggerMs = 20;
inline constexpr qreal kTileSlidePx = 14.0;
inline constexpr int kEditPillDelayMs = 60;
inline constexpr int kEditPillOpenMs = 460;
inline constexpr qreal kEditPillSlidePx = 16.0;

inline constexpr qreal kArtSize = 44.0;
inline constexpr qreal kArtRadius = 10.0;
inline constexpr qreal kBadgeSize = 38.0;
inline constexpr qreal kAirplaySize = 26.0;
inline constexpr qreal kSliderHitH = 24.0;
inline constexpr qreal kMediaBtnW = 30.0;
inline constexpr qreal kMediaBtnH = 28.0;
inline constexpr qreal kMediaBtnGap = 8.0;

inline constexpr qreal kSizeMenuW = 138.0;
inline constexpr qreal kSizeMenuRowH = 30.0;
inline constexpr qreal kSizeMenuPad = 6.0;
inline constexpr qreal kSizeMenuRadius = 14.0;

// Z-ordering layers for Control Center tiles, edit-mode chrome, and menus.
inline constexpr qreal kZTileContent   = 2.0;
inline constexpr qreal kZTileBadge     = 2.2;
inline constexpr qreal kZTileGlyph     = 2.5;
inline constexpr qreal kZTileGlyphTop  = 2.6;
inline constexpr qreal kZTileHit       = 3.0;
inline constexpr qreal kZTileActionHit = 4.0;
inline constexpr qreal kZTileRest      = 5.0;
inline constexpr qreal kZEditDrag      = 10.0;
inline constexpr qreal kZEditChrome    = 20.0;
inline constexpr qreal kZResizeArc     = 21.0;
inline constexpr qreal kZRemoveBtn     = 22.0;
inline constexpr qreal kZResizeArea    = 23.0;
inline constexpr qreal kZTileDragging  = 40.0;
inline constexpr qreal kZSizeMenu      = 80.0;

[[nodiscard]] inline QColor solidWhiteOn() {
    return policy::themePalette(false).surfaceLow;
}
[[nodiscard]] inline QColor solidWhiteHover() {
    return policy::themePalette(false).surfaceActive;
}
[[nodiscard]] inline QColor darkGlyphOnWhite() {
    return policy::themePalette(true).windowBg;
}
[[nodiscard]] inline QColor recordRed() {
    return policy::themePalette(true).danger;
}
[[nodiscard]] inline QColor focusIndigo() {
    return policy::themePalette(true).accent;
}
[[nodiscard]] inline QColor gamingGreen() {
    return policy::themePalette(true).success;
}

[[nodiscard]] inline qreal rubberClamp(qreal v, qreal lo, qreal hi) noexcept {
    if (v < lo) return lo + (v - lo) * 0.2;
    if (v > hi) return hi + (v - hi) * 0.2;
    return v;
}

// Curved bottom-right resize arc handle for Edit Mode tiles.
class ResizeArcItem final : public QQuickPaintedItem {
public:
    explicit ResizeArcItem(QQuickItem* parent = nullptr)
        : QQuickPaintedItem(parent) {
        setAntialiasing(true);
    }

    void setState(bool hovered, bool lightSurface, qreal cornerRadius) {
        if (m_hovered == hovered && m_lightSurface == lightSurface
            && std::abs(m_cornerRadius - cornerRadius) < 0.01) {
            return;
        }
        m_hovered = hovered;
        m_lightSurface = lightSurface;
        m_cornerRadius = cornerRadius;
        update();
    }

    void paint(QPainter* painter) override {
        painter->setRenderHint(QPainter::Antialiasing, true);
        const qreal r = std::clamp(m_cornerRadius, 14.0, 32.0);
        const qreal cx = width() - r;
        const qreal cy = height() - r;
        const qreal arcR = std::max<qreal>(10.0, r - 4.5);

        const QColor ink = m_lightSurface ? policy::themePalette(false).text
                                            : policy::themePalette(true).text;
        const QColor stroke = withAlpha(ink, m_hovered ? (m_lightSurface ? 235 : 245)
                                                       : (m_lightSurface ? 122 : 158));
        QPen pen(stroke, m_hovered ? 3.2 : 2.6, Qt::SolidLine, Qt::RoundCap);
        painter->setPen(pen);
        painter->setBrush(Qt::NoBrush);

        // Qt drawArc uses 1/16th degree CCW from 3 o'clock.
        // 0.13*pi .. 0.37*pi CW from 3 o'clock (bottom-right quadrant) => -66.6 deg to -23.4 deg.
        const QRectF arcRect(cx - arcR, cy - arcR, arcR * 2.0, arcR * 2.0);
        constexpr int startAngle16 = -static_cast<int>(66.6 * 16.0);
        constexpr int spanAngle16 = static_cast<int>(43.2 * 16.0);
        painter->drawArc(arcRect, startAngle16, spanAngle16);
    }

private:
    bool m_hovered = false;
    bool m_lightSurface = false;
    qreal m_cornerRadius = 32.0;
};

// Top-left circular minus button for Edit Mode tiles.
class RemoveBadgeButton final : public QQuickItem {
public:
    explicit RemoveBadgeButton(QQuickItem* parent = nullptr)
        : QQuickItem(parent) {
        setAcceptHoverEvents(true);
        setAcceptedMouseButtons(Qt::LeftButton);
        setCursor(Qt::PointingHandCursor);
        setSize(QSizeF(28.0, 28.0));

        m_circle = ui::Box(this)
            .rect(3.0, 3.0, 22.0, 22.0)
            .curve(lerp::kit::CornerCurve::Circular)
            .scale(1.0, QQuickItem::Center);

        ui::Box(m_circle)
            .rect(6.5, 10.0, 9.0, 2.0)
            .z(kZTileContent)
            .bg(QColor(Qt::white), 1.0)
            .also([](lerp::kit::FlexItem* bar) { bar->relayout(true); });

        syncStyle();
    }

    std::function<void()> onClick;

protected:
    void hoverEnterEvent(QHoverEvent* ev) override {
        m_hovered = true;
        syncStyle();
        ev->accept();
    }

    void hoverLeaveEvent(QHoverEvent* ev) override {
        m_hovered = false;
        syncStyle();
        ev->accept();
    }

    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton) {
            m_pressed = true;
            syncStyle();
            ev->accept();
            return;
        }
        ev->ignore();
    }

    void mouseReleaseEvent(QMouseEvent* ev) override {
        if (m_pressed) {
            const bool inside = contains(ev->position());
            m_pressed = false;
            syncStyle();
            if (inside && onClick) onClick();
            ev->accept();
            return;
        }
        ev->ignore();
    }

    void mouseUngrabEvent() override {
        if (!m_pressed) return;
        m_pressed = false;
        syncStyle();
    }

private:
    void syncStyle() {
        const lerp::kit::Palette base = policy::themePalette(true);
        const QColor bg = m_pressed
            ? withAlpha(base.danger, 245)
            : withAlpha(m_hovered ? base.surfaceHighest : base.surfaceHigh, m_hovered ? 245 : 235);
        m_circle->setCustomBackground(bg, 11.0);
        m_circle->setCustomBorder(withAlpha(QColor(Qt::white), m_hovered ? 87 : 51), 0.9);
        m_circle->setScale(m_pressed ? 0.90 : (m_hovered ? 1.08 : 1.0));
    }

    lerp::kit::FlexItem* m_circle = nullptr;
    bool m_hovered = false;
    bool m_pressed = false;
};

struct GlassTileShell {
    QString id;
    PlacedControl placed;
    QQuickItem* root = nullptr;
    GlassSurface glass;
    DragGestureArea* editDrag = nullptr;
    QQuickItem* editChrome = nullptr;
    RemoveBadgeButton* removeBtn = nullptr;
    ResizeArcItem* resizeArc = nullptr;
    DragGestureArea* resizeArea = nullptr;
    QRectF rect;
    qreal radius = kCircleRadius;
    bool onLightSurface = false;
    bool resizeHandleActive = false;

    void init(QQuickItem* parent, const PlacedControl& p, qreal rad) {
        id = p.id;
        placed = p;
        rect = cc_layout::tileRectFor(p.col, p.row, p.w, p.h);
        radius = rad;
        root = new QQuickItem(parent);
        root->setTransformOrigin(QQuickItem::Center);
        root->setZ(kZTileRest);
        ui::place(root, rect.x(), rect.y(), rect.width(), rect.height());

        glass.attach(root, QRectF(0.0, 0.0, rect.width(), rect.height()), rad,
                     QStringLiteral("liquid_control"), /*withSolidLayer=*/true, /*withHoverLayer=*/true);
    }

    void setHovered(bool h) { glass.setHovered(h); }
    [[nodiscard]] bool isHovered() const noexcept { return glass.isHovered(); }

    void resizeVisualRect(qreal w, qreal h, qreal newRadius = -1.0) {
        rect.setSize(QSizeF(w, h));
        if (newRadius >= 0.0) radius = newRadius;
        root->setSize(QSizeF(w, h));
        glass.setGeometry(QRectF(0.0, 0.0, w, h), newRadius);
        if (editDrag) editDrag->setSize(QSizeF(w, h));
        if (editChrome) editChrome->setSize(QSizeF(w, h));
        if (resizeArc) {
            ui::place(resizeArc, w - 36.0, h - 36.0, 36.0, 36.0);
            if (newRadius >= 0.0) resizeArc->setState(resizeHandleActive, onLightSurface, radius);
        }
        if (resizeArea) ui::place(resizeArea, w - 28.0, h - 28.0, 28.0, 28.0);
    }

    void syncGlass(bool glassEnabled, bool reduceTransp, const OverlayPalette& pal,
                   bool solidActive = false, const QColor& solidColor = {}, const QColor& solidHoverColor = {}) {
        onLightSurface = solidActive && (solidColor == solidWhiteOn());
        glass.sync(glassEnabled, reduceTransp, pal, solidActive, solidColor, solidHoverColor);
        if (resizeArc) {
            resizeArc->setState(resizeHandleActive, solidActive ? onLightSurface : !pal.dark, radius);
        }
    }

    void deactivate() {
        glass.deactivate();
    }
};

struct MediaButton {
    lerp::kit::FlexItem* bg = nullptr;
    lerp::kit::SystemGlyph* glyph = nullptr;
    bool hovered = false;

    void sync(bool dark, bool enabled) const {
        const OverlayPalette pal = overlayPalette(dark);
        const QColor hoverCol = withAlpha(pal.fg, dark ? 31 : 20);
        bg->setCustomBackground(hovered && enabled ? hoverCol : QColor(Qt::transparent), kMediaBtnH * 0.5);
        const QColor mutedFg = withAlpha(pal.fg, dark ? 115 : 96);
        glyph->setColor(enabled ? pal.fg : mutedFg);
    }
};

struct NowPlayingTile {
    GlassTileShell shell;
    bool isStrip = false;
    lerp::kit::FlexItem* artBg = nullptr;
    lerp::kit::ImageView* artImg = nullptr;
    lerp::kit::Label* title = nullptr;
    lerp::kit::Label* artist = nullptr;
    MediaButton prev, play, next;
};

struct ToggleTile {
    QString id;
    GlassTileShell shell;
    bool isCircle = true;
    lerp::kit::FlexItem* badge = nullptr;
    lerp::kit::SystemGlyph* glyph = nullptr;
    lerp::kit::FlexItem* textCol = nullptr;
    lerp::kit::Label* title = nullptr;
    lerp::kit::Label* sub = nullptr;
    InteractiveItem* hit = nullptr;
};

struct SoundTile {
    GlassTileShell shell;
    bool isTall = false;
    QQuickItem* horizRoot = nullptr;
    QQuickItem* tallRoot = nullptr;
    InteractiveItem* headerHit = nullptr;
    lerp::kit::Label* title = nullptr;
    lerp::kit::SystemGlyph* lowGlyph = nullptr;
    lerp::kit::SystemGlyph* highGlyph = nullptr;
    ShellSlider* slider = nullptr;
    lerp::kit::FlexItem* airplayBg = nullptr;
    lerp::kit::SystemGlyph* airplayGlyph = nullptr;
    InteractiveItem* airplayHit = nullptr;
    ShellSlider* vertSlider = nullptr;
    lerp::kit::SystemGlyph* tallGlyph = nullptr;
    lerp::kit::FlexItem* tallAirplayBg = nullptr;
    lerp::kit::SystemGlyph* tallAirplayGlyph = nullptr;
    bool airplayHovered = false;
};

struct BasicSliderTile {
    GlassTileShell shell;
    bool isTall = false;
    QQuickItem* horizRoot = nullptr;
    QQuickItem* tallRoot = nullptr;
    lerp::kit::Label* title = nullptr;
    lerp::kit::SystemGlyph* lowGlyph = nullptr;
    lerp::kit::SystemGlyph* highGlyph = nullptr;
    ShellSlider* slider = nullptr;
    ShellSlider* vertSlider = nullptr;
    lerp::kit::SystemGlyph* tallGlyph = nullptr;

    void build(QQuickItem* parent, const PlacedControl& spec, qreal rad, qreal initW,
               const QString& titleText, const QString& glyphKind,
               const std::function<void(double)>& onChanged,
               const std::function<void(bool)>& onDragChanged = {}) {
        shell.init(parent, spec, rad);

        tallRoot = new QQuickItem(shell.root);
        tallRoot->setZ(2.0);
        vertSlider = ui::Capsule(ShellSlider::Style::VerticalCapsule, tallRoot)
            .radius(kCircleRadius)
            .z(2.0)
            .onDragChanged(onDragChanged)
            .onChanged(onChanged);
        tallGlyph = ui::Glyph(glyphKind, 20.0, tallRoot).z(3.0);

        horizRoot = new QQuickItem(shell.root);
        horizRoot->setZ(2.0);
        title = ui::Text(titleText, horizRoot)
            .font(12, QFont::Medium)
            .mono(false)
            .align(lerp::kit::TextAlign::Start)
            .elide(lerp::kit::TextElide::Right)
            .maxLines(1)
            .rect(18.0, 11.0, initW - 36.0, 17.0)
            .z(2.0);

        constexpr qreal kRowCenterY = 45.0;
        lowGlyph = ui::Glyph(glyphKind, 13.0, horizRoot)
            .pos(18.0, kRowCenterY - 6.5)
            .z(2.5)
            .level(1.0);

        slider = ui::Capsule(ShellSlider::Style::SlimHorizontal, horizRoot)
            .z(3.5)
            .onDragChanged(onDragChanged)
            .onChanged(onChanged);

        highGlyph = ui::Glyph(glyphKind, 16.0, horizRoot)
            .pos(0.0, kRowCenterY - 8.0)
            .z(2.5)
            .level(3.0);
    }

    [[nodiscard]] bool relayout(qreal rw, qreal rh) {
        const bool tall = (rh > rw && rh > 96.0);
        const bool fullW = (rw > 180.0 && !tall);
        const bool modeChanged = (isTall != tall);
        isTall = tall;
        shell.resizeVisualRect(rw, rh, fullW ? 26.0 : 32.0);

        ui::place(tallRoot, 0.0, 0.0, rw, rh);
        tallRoot->setVisible(tall);
        ui::place(vertSlider, 0.0, 0.0, rw, rh);
        ui::place(tallGlyph, (rw - 20.0) * 0.5, rh - 36.0, 20.0, 20.0);

        ui::place(horizRoot, 0.0, 0.0, rw, rh);
        horizRoot->setVisible(!tall);
        ui::place(title, 18.0, 11.0, std::max<qreal>(24.0, rw - 36.0), 17.0);

        constexpr qreal kRowCenterY = 45.0;
        const qreal trackX = 39.0;
        const qreal trackEnd = fullW ? (rw - 41.0) : (rw - 18.0);
        ui::place(slider, trackX, kRowCenterY - kSliderHitH * 0.5,
                  std::max<qreal>(24.0, trackEnd - trackX), kSliderHitH);

        highGlyph->setVisible(fullW);
        ui::place(highGlyph, rw - 17.0 - 16.0, kRowCenterY - 8.0, 16.0, 16.0);
        return modeChanged;
    }

    void syncVisuals(bool glassEnabled, bool reduceTransp, const OverlayPalette& pal,
                     double val, const QString& glyphKind = {}, const QString& titleText = {}) {
        const bool dark = pal.dark;
        const QColor fg = pal.fg;
        const QColor trackBg = withAlpha(fg, dark ? 56 : 41);
        const QColor vertFill = withAlpha(dark ? solidWhiteOn() : QColor(Qt::white), dark ? 235 : 242);

        shell.syncGlass(glassEnabled, reduceTransp, pal);
        if (vertSlider) {
            vertSlider->setColors(QColor(), vertFill);
            vertSlider->setValue(val);
        }
        if (tallGlyph) {
            if (!glyphKind.isEmpty()) tallGlyph->setKind(glyphKind);
            tallGlyph->setLevel(val > 0.66 ? 3.0 : (val > 0.33 ? 2.0 : 1.0));
            tallGlyph->setColor(val > 0.24 ? darkGlyphOnWhite() : fg);
        }
        if (title) {
            if (!titleText.isEmpty()) title->setText(titleText);
            title->setCustomColor(fg);
        }
        if (lowGlyph) {
            if (!glyphKind.isEmpty()) lowGlyph->setKind(glyphKind);
            lowGlyph->setLevel(1.0);
            lowGlyph->setColor(fg);
        }
        if (slider) {
            slider->setColors(trackBg, fg);
            slider->setValue(val);
        }
        if (highGlyph) {
            if (!glyphKind.isEmpty()) highGlyph->setKind(glyphKind);
            highGlyph->setLevel(3.0);
            highGlyph->setColor(fg);
        }
    }
};

using DisplayTile = BasicSliderTile;

struct PluginSliderTile : BasicSliderTile {
    QString id;
    QString pluginId;
    bool dragging = false;
    double localValue = 0.0;
};

struct EditPill {
    GlassTileShell shell;
    lerp::kit::Label* label = nullptr;
    qreal restX = 0.0;
    qreal restY = 0.0;
};

struct DragState {
    QPointF startPos;
    QStringList baseControls;
    int lastDropCol = -1;
    int lastDropRow = -1;
    qreal resizeStartW = 0.0;
    qreal resizeStartH = 0.0;
    int resizeSnapW = 1;
    int resizeSnapH = 1;
};

} // namespace cc_internal

struct ControlCenterWindow::Ui {
    QQuickItem* stage = nullptr;
    QQuickItem* gridRoot = nullptr;
    QQuickItem* slotLayer = nullptr;
    QVector<lerp::kit::FlexItem*> slotDots;
    lerp::kit::FlexItem* dropGuide = nullptr;

    QQuickItem* tileLayer = nullptr;
    StaggerChoreographer* stagger = nullptr;
    std::vector<std::unique_ptr<cc_internal::NowPlayingTile>> nowPlaying;
    std::vector<std::unique_ptr<cc_internal::ToggleTile>> toggles;
    std::vector<std::unique_ptr<cc_internal::SoundTile>> sounds;
    std::vector<std::unique_ptr<cc_internal::DisplayTile>> displays;
    std::vector<std::unique_ptr<cc_internal::PluginSliderTile>> pluginSliders;
    std::unordered_map<QString, cc_internal::GlassTileShell*> tileShells;
    cc_internal::EditPill editPill;

    InteractiveItem* sizeMenuScrim = nullptr;
    QQuickItem* sizeMenu = nullptr;
    QRectF sizeMenuRect;

    cc_internal::DragState drag;
};

} // namespace lerp::shell

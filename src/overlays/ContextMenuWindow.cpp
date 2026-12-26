#include "overlays/ContextMenuWindow.hpp"

#include "overlays/OverlayUtils.hpp"

#include <lerp/kit/Declarative.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QFontMetricsF>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QScreen>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lerp::shell {

namespace {

using namespace lerp::kit;
namespace T = lerp::kit::Tokens;
namespace M = menu_style;

constexpr QColor kWhite(0xFF, 0xFF, 0xFF);
constexpr QLatin1StringView kConfirmText("Click again to confirm");

} // namespace

ContextMenuWindow::ContextMenuWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, /*useDismissLayer=*/true, parent) {
    m_stage = new QQuickItem(contentItem());
    m_stage->setZ(1.0);
    m_stage->setTransformOrigin(QQuickItem::TopLeft);

    m_glass.attach(m_stage, QRectF(0.0, 0.0, 100.0, 100.0), M::kRadius, QStringLiteral("liquid"));

    m_body = new QQuickItem(m_stage);
    m_body->setZ(2.0);

    m_transition->setOpenTiming(M::kOpenMs, QEasingCurve::OutExpo);
    m_transition->setCloseTiming(M::kCloseMs, QEasingCurve::OutCubic);
    m_transition->onStep = [this](qreal t, bool) { applyStageAnim(t); };

    bindAppearanceSignals();
}

ContextMenuWindow::~ContextMenuWindow() {
    if (m_transition) m_transition->stop();
}

void ContextMenuWindow::onAppearanceChanged() {
    if (isOpen()) {
        rebuildContent();
        syncGlass();
    }
}

void ContextMenuWindow::onBeforeClose() {
    closeOverlay();
}

void ContextMenuWindow::onFinishClose() {
    m_entries.clear();
    clearBody();
    m_glass.deactivate();
    if (m_glass.fallbackBg()) m_glass.fallbackBg()->setVisible(false);
    closeDismissLayer();
    hideAndTrim();
}

void ContextMenuWindow::openAbove(QScreen* screen,
                                  qreal anchorCenterX,
                                  qreal anchorTopFromBottomPx,
                                  QVector<ContextMenuEntry> entries,
                                  const QString& layerNs,
                                  const QString& dismissNs) {
    m_anchorMode = AnchorMode::AboveBottom;
    m_anchorCenterX = anchorCenterX;
    m_anchorTopFromBottomPx = anchorTopFromBottomPx;
    showInternal(screen, std::move(entries), layerNs, dismissNs);
}

void ContextMenuWindow::openAt(QScreen* screen,
                               const QPointF& pos,
                               QVector<ContextMenuEntry> entries,
                               const QString& layerNs,
                               const QString& dismissNs) {
    m_anchorMode = AnchorMode::AtPoint;
    m_anchorPos = pos;
    showInternal(screen, std::move(entries), layerNs, dismissNs);
}

void ContextMenuWindow::showInternal(QScreen* screen,
                                     QVector<ContextMenuEntry> entries,
                                     const QString& layerNs,
                                     const QString& dismissNs) {
    if (entries.isEmpty()) {
        closeOverlay();
        return;
    }
    const bool resume = m_transition->isClosing() && isVisible();
    QScreen* target = resolveTargetScreen(screen ? screen : m_screen.data());
    m_screen = target;
    m_layerNs = layerNs;
    m_entries = std::move(entries);
    m_selectedIndex = -1;
    m_armedIndex = -1;

    m_open = true;
    openDismissLayer(target, dismissNs);
    if (target) setScreen(target);
    rebuildContent();
    m_transition->open(isReduceMotion(), resume);
    if (!isVisible()) show();
    requestActivate();
}

void ContextMenuWindow::closeOverlay() {
    const bool wasOpen = m_open;
    if (!wasOpen && !isVisible()) return;
    if (!wasOpen && m_transition->isClosing()) return;

    m_open = false;
    m_selectedIndex = -1;
    m_armedIndex = -1;

    m_transition->close(isReduceMotion() || !isVisible());
    if (wasOpen) emit closed();
}

void ContextMenuWindow::keyPressEvent(QKeyEvent* ev) {
    if (!ev) return;
    const int key = ev->key();
    if (key == Qt::Key_Down) { stepSelection(1); ev->accept(); return; }
    if (key == Qt::Key_Up) { stepSelection(-1); ev->accept(); return; }
    if ((key == Qt::Key_Return || key == Qt::Key_Enter) && m_selectedIndex >= 0) {
        activateRow(m_selectedIndex);
        ev->accept();
        return;
    }
    OverlayWindowBase::keyPressEvent(ev);
}

void ContextMenuWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    const QSizeF sz(static_cast<qreal>(width()), static_cast<qreal>(height()));
    if (m_stage) m_stage->setSize(sz);
    if (m_body) m_body->setSize(sz);
    m_glass.setGeometry(QRectF(QPointF(0.0, 0.0), sz), M::kRadius);
    syncGlass();
}

void ContextMenuWindow::clearBody() {
    m_rows.clear();
    if (!m_body) return;
    for (QQuickItem* child : m_body->childItems()) {
        disposeQuickItem(child);
    }
}

void ContextMenuWindow::rebuildContent() {
    clearBody();
    if (m_entries.isEmpty()) return;

    const OverlayPalette pal = currentPalette();
    bool hasAnyIcon = false;
    for (const ContextMenuEntry& e : m_entries) {
        if (!e.isSep && !e.isSwatches && (!e.glyphKind.isEmpty() || e.icon != IconId::None)) {
            hasAnyIcon = true;
            break;
        }
    }

    const qreal swatchLeftPad = hasAnyIcon ? 32.0 : M::kRowPadLeft;
    const QFontMetricsF fm(Theme::instance().uiFont(T::Type::BodySm, QFont::Normal));
    qreal maxTextW = 0.0;
    qreal maxSwatchW = 0.0;
    for (const ContextMenuEntry& e : m_entries) {
        if (e.isSep) continue;
        if (e.isSwatches) {
            constexpr qreal kDot = 18.0;
            constexpr qreal kGap = 8.0;
            const int n = static_cast<int>(e.swatches.size());
            if (n > 0) {
                maxSwatchW = std::max(maxSwatchW, swatchLeftPad + n * kDot + (n - 1) * kGap + 12.0);
            }
            continue;
        }
        maxTextW = std::max(maxTextW, fm.horizontalAdvance(e.label));
        if (e.confirm) {
            maxTextW = std::max(maxTextW, fm.horizontalAdvance(QString(kConfirmText)));
        }
    }

    const qreal iconColW = hasAnyIcon ? (M::kGlyphSize + M::kGlyphGap) : 0.0;
    const qreal menuW = std::clamp(
        std::max(std::ceil(maxTextW + iconColW + M::kRowPadLeft + M::kRowPadRight + 2.0 * M::kPadX + 8.0),
                 std::ceil(maxSwatchW + 2.0 * M::kPadX)),
        M::kMinWidth, M::kMaxWidth);
    const qreal sepPadV = (M::kSepH - T::Border::Hairline) * 0.5;

    auto root = ui::VStack().padding(M::kPadY, M::kPadX).spacing(T::Space::None);
    m_rows.reserve(static_cast<std::size_t>(m_entries.size()));

    for (int i = 0; i < m_entries.size(); ++i) {
        const ContextMenuEntry& e = m_entries[i];
        RowUi row{e.isSep || e.isSwatches, e.disabled, e.confirm, e.label, nullptr, nullptr, nullptr, nullptr};
        if (e.isSep) {
            root.child(
                ui::VStack()
                    .padding(sepPadV, T::Space::Sm, sepPadV, T::Space::Sm)
                    .children(ui::Box().fixedHeight(T::Border::Hairline).bg(pal.sep, T::Border::Hairline * 0.5)));
            m_rows.push_back(std::move(row));
            continue;
        }

        if (e.isSwatches) {
            constexpr qreal kDot = 18.0;
            constexpr qreal kGap = 8.0;
            auto dots = ui::HStack()
                .align(FlexAlign::Center)
                .spacing(kGap)
                .padding(T::Space::None, T::Space::Sm, T::Space::None, swatchLeftPad);
            for (const ContextMenuSwatch& sw : e.swatches) {
                const QString swName = sw.name;
                auto onSw = e.onSwatch;
                const bool active = sw.active;
                FlexItem* dotBox = nullptr;
                Icon* badgeIcon = nullptr;
                auto dotBoxItem = ui::Box()
                    .fixedSize(kDot, kDot)
                    .bg(sw.color, kDot * 0.5)
                    .border(active ? QColor(255, 255, 255, 217) : QColor(0, 0, 0, 56),
                            active ? 1.5 : 1.0)
                    .ref(dotBox);
                auto badgeItem = ui::Icon(active ? IconId::Check : IconId::Plus)
                    .iconSize(11.0)
                    .color(kWhite)
                    .visible(active)
                    .z(1.0)
                    .ref(badgeIcon);
                QPointer<FlexItem> safeDot(dotBox);
                QPointer<Icon> safeBadge(badgeIcon);
                dots.child(
                    ui::ZStack()
                        .fixedSize(kDot, kDot)
                        .children(
                            dotBoxItem,
                            badgeItem,
                            ui::HitArea().cursor(Qt::PointingHandCursor).z(2.0)
                                .onHover([safeDot, safeBadge, active](bool h) {
                                    if (auto* d = safeDot.data()) {
                                        const bool hi = active || h;
                                        d->setCustomBorder(
                                            hi ? QColor(255, 255, 255, 217) : QColor(0, 0, 0, 56),
                                            hi ? 1.5 : 1.0);
                                    }
                                    if (auto* b = safeBadge.data()) b->setVisible(active || h);
                                })
                                .onClick([this, onSw, swName]() {
                                    closeOverlay();
                                    if (onSw) onSw(swName);
                                })));
            }
            root.child(ui::HStack().align(FlexAlign::Center).fixedHeight(30.0).children(dots));
            m_rows.push_back(std::move(row));
            continue;
        }

        auto rowContent = ui::HStack()
            .align(FlexAlign::Center)
            .spacing(M::kGlyphGap)
            .padding(T::Space::None, M::kRowPadRight, T::Space::None, M::kRowPadLeft)
            .z(1.0);

        if (hasAnyIcon) {
            if (!e.glyphKind.isEmpty()) {
                rowContent.child(ui::Glyph(e.glyphKind, M::kGlyphSize).color(pal.fg).ref(row.glyph));
            } else if (e.icon != IconId::None) {
                rowContent.child(ui::Icon(e.icon).iconSize(M::kGlyphSize).color(pal.fg).ref(row.icon));
            } else {
                rowContent.child(ui::Box().fixedSize(M::kGlyphSize, M::kGlyphSize));
            }
        }

        rowContent.child(
            ui::Text(e.label)
                .font(T::Type::BodySm)
                .color(pal.fg)
                .elide(TextElide::Right)
                .maxLines(1)
                .grow(1.0)
                .ref(row.text));

        if (e.disabled) {
            root.child(ui::ZStack().fixedHeight(M::kRowH).children(rowContent));
        } else {
            auto pillBox = ui::Box().bg(pal.accent, T::Radius::Sm).visible(false).ref(row.pill);
            root.child(ui::ZStack().fixedHeight(M::kRowH).children(
                pillBox,
                rowContent,
                ui::HitArea().cursor(Qt::PointingHandCursor).z(2.0)
                    .onHover([this, i](bool h) {
                        if (h) {
                            m_selectedIndex = i;
                        } else {
                            if (m_selectedIndex == i) m_selectedIndex = -1;
                            if (m_armedIndex == i) m_armedIndex = -1;
                        }
                        updateRowVisuals();
                    })
                    .onClick([this, i]() { activateRow(i); })));
        }
        m_rows.push_back(std::move(row));
    }

    auto* mounted = std::move(root).mount(m_body);
    mounted->setFixedWidth(menuW);
    mounted->relayout(true);
    const qreal menuH = mounted->implicitHeight();
    mounted->setHeight(menuH);

    updateRowVisuals();
    applyGeometryAndSurface(
        std::max(120, static_cast<int>(std::ceil(menuW))),
        std::max(36, static_cast<int>(std::ceil(menuH))));
}

void ContextMenuWindow::updateRowVisuals() {
    const OverlayPalette pal = currentPalette();
    QColor disabledFg = pal.fg;
    disabledFg.setAlphaF(disabledFg.alphaF() * M::kDisabledOpacity);

    for (int i = 0; i < static_cast<int>(m_rows.size()); ++i) {
        auto& row = m_rows[static_cast<std::size_t>(i)];
        if (row.isSep || !row.text) continue;
        if (row.disabled) {
            row.text->setCustomColor(disabledFg);
            row.text->setText(row.label);
            if (row.glyph) row.glyph->setColor(disabledFg);
            if (row.icon) row.icon->setCustomColor(disabledFg);
            continue;
        }
        const bool armed = row.confirm && m_armedIndex == i;
        const bool hot = armed || (m_selectedIndex == i);
        if (row.pill) {
            row.pill->setVisible(hot);
            if (hot) row.pill->setCustomBackground(armed ? pal.danger : pal.accent, T::Radius::Sm);
        }
        const QColor fg = hot ? kWhite : pal.fg;
        if (row.glyph) row.glyph->setColor(fg);
        if (row.icon) row.icon->setCustomColor(fg);
        row.text->setCustomColor(fg);
        row.text->setText(armed ? QString(kConfirmText) : row.label);
    }
}

void ContextMenuWindow::activateRow(int index) {
    if (index < 0 || index >= m_entries.size()) return;
    const ContextMenuEntry entry = m_entries[index];
    if (entry.isSep || entry.isSwatches || entry.disabled) return;
    if (entry.confirm && m_armedIndex != index) {
        m_armedIndex = index;
        m_selectedIndex = index;
        updateRowVisuals();
        return;
    }
    auto run = entry.run;
    closeOverlay();
    if (run) run();
}

void ContextMenuWindow::stepSelection(int delta) {
    const int n = static_cast<int>(m_entries.size());
    if (n <= 0) return;
    int cur = m_selectedIndex;
    for (int step = 0; step < n; ++step) {
        cur = (cur < 0) ? (delta > 0 ? 0 : n - 1) : ((cur + delta + n) % n);
        if (!m_entries[cur].isSep && !m_entries[cur].isSwatches && !m_entries[cur].disabled) {
            if (m_armedIndex != cur) m_armedIndex = -1;
            m_selectedIndex = cur;
            updateRowVisuals();
            return;
        }
    }
}

void ContextMenuWindow::applyGeometryAndSurface(int widthPx, int heightPx) {
    const QScreen* scr = m_screen.data();
    if (!scr) scr = resolveTargetScreen();
    const int screenW = scr ? scr->size().width() : 1920;
    const int screenH = scr ? scr->size().height() : 1080;

    LayerSurfaceConfig cfg;
    cfg.layer = LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = m_layerNs;
    cfg.screenName = scr ? scr->name() : QString();
    cfg.exclusiveZone = -1;
    cfg.keyboard = LayerSurfaceConfig::KeyboardMode::Exclusive;
    cfg.explicitSize = QSize(widthPx, heightPx);

    if (m_anchorMode == AnchorMode::AboveBottom) {
        cfg.anchorTop = false;
        cfg.anchorBottom = true;
        cfg.anchorLeft = true;
        cfg.anchorRight = false;
        cfg.marginLeft = std::clamp(
            static_cast<int>(std::lround(m_anchorCenterX - static_cast<qreal>(widthPx) * 0.5)),
            M::kEdgeMargin,
            std::max(M::kEdgeMargin, screenW - widthPx - M::kEdgeMargin));
        cfg.marginBottom = std::clamp(
            static_cast<int>(std::lround(m_anchorTopFromBottomPx)) + M::kDockGapPx,
            M::kEdgeMargin,
            std::max(M::kEdgeMargin, screenH - heightPx - M::kEdgeMargin));
        if (m_stage) m_stage->setTransformOrigin(QQuickItem::Bottom);
    } else {
        const int px = static_cast<int>(std::lround(m_anchorPos.x()));
        const int py = static_cast<int>(std::lround(m_anchorPos.y()));
        const bool flipX = (px + widthPx + M::kEdgeMargin > screenW) && (px - widthPx >= M::kEdgeMargin);
        const bool flipY = (py + heightPx + M::kEdgeMargin > screenH) && (py - heightPx >= M::kEdgeMargin);
        const int finalX = std::clamp(flipX ? (px - widthPx) : px, M::kEdgeMargin,
                                      std::max(M::kEdgeMargin, screenW - widthPx - M::kEdgeMargin));
        const int finalY = std::clamp(flipY ? (py - heightPx) : py, M::kEdgeMargin,
                                      std::max(M::kEdgeMargin, screenH - heightPx - M::kEdgeMargin));
        cfg.anchorTop = true;
        cfg.anchorBottom = false;
        cfg.anchorLeft = true;
        cfg.anchorRight = false;
        cfg.marginLeft = finalX;
        cfg.marginTop = finalY;
        if (m_stage) {
            m_stage->setTransformOrigin(flipX
                ? (flipY ? QQuickItem::BottomRight : QQuickItem::TopRight)
                : (flipY ? QQuickItem::BottomLeft : QQuickItem::TopLeft));
        }
    }

    const QSizeF sz(static_cast<qreal>(widthPx), static_cast<qreal>(heightPx));
    resize(widthPx, heightPx);
    if (m_stage) m_stage->setSize(sz);
    if (m_body) m_body->setSize(sz);
    m_glass.setGeometry(QRectF(QPointF(0.0, 0.0), sz), M::kRadius);
    setLayerConfig(cfg);
    syncGlass();
}

void ContextMenuWindow::applyStageAnim(qreal t) {
    if (!m_stage) return;
    const qreal c = motion::clamp01(t);
    m_stage->setOpacity(c);
    m_stage->setScale(M::kClosedScale + (1.0 - M::kClosedScale) * c);
}

void ContextMenuWindow::syncGlass() {
    if (m_entries.isEmpty()) return;
    m_glass.sync(isGlassEnabled(), isReduceTransparency(), currentPalette());
}

} // namespace lerp::shell

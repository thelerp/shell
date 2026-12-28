#include "plugins/PluginWindows.hpp"

#include "overlays/ContextMenuWindow.hpp"
#include "panels/PanelConfig.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "ui/LayerPlacement.hpp"
#include "ui/ShellMotion.hpp"
#include "ui/ShellWidgets.hpp"

#include <lerp/kit/Glyphs.hpp>
#include <lerp/kit/LerpKit.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QScreen>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <utility>

namespace lerp::shell::plugin {

namespace {

using namespace Qt::StringLiterals;
using namespace lerp::kit;
namespace T = lerp::kit::Tokens;

constexpr int kPanelOpenMs = 220;
constexpr int kPanelCloseMs = 130;
constexpr int kMenuOpenMs = 190;
constexpr int kMenuCloseMs = 120;
constexpr int kOverlayOpenMs = 180;
constexpr int kOverlayCloseMs = 130;

constexpr int kMinPanelWidth = 180;
constexpr int kMinPanelHeight = 140;
constexpr int kDefaultPanelWidth = 420;
constexpr int kDefaultPanelHeight = 320;
constexpr int kMenuWidth = 264;
constexpr int kMinMenuHeight = 44;
constexpr int kMaxMenuCapHeight = 560;

constexpr qreal kMenuPad = menu_style::kPadX;
constexpr qreal kMenuPadY = menu_style::kPadY;
constexpr qreal kMenuRowSingleH = menu_style::kRowH;
constexpr qreal kMenuRowSubH = T::ControlSize::Lg + T::Space::Xxs;
constexpr qreal kMenuSepH = menu_style::kSepH;
constexpr qreal kMenuIconSz = menu_style::kGlyphSize;
constexpr qreal kMenuCheckSz = T::Type::Body;
constexpr qreal kHeaderH = T::ControlSize::Lg;
constexpr qreal kStageMinScale = menu_style::kClosedScale;

QQuickItem* createMenuIcon(QQuickItem* parent, const QString& iconName, qreal x, qreal y,
                           qreal size, const QColor& color) {
    if (iconName.isEmpty()) return nullptr;
    const QByteArray utf8 = iconName.trimmed().toUtf8();
    if (const IconId id = iconIdFromName({utf8.constData(), static_cast<std::size_t>(utf8.size())});
        id != IconId::None) {
        auto* ic = new Icon(parent);
        ic->setIcon(id);
        ic->setSize(size);
        ic->setCustomColor(color);
        ic->setZ(2.0);
        ui::place(ic, x, y, size, size);
        return ic;
    }
    if (SystemGlyph::isKnownKind(iconName)) {
        auto* glyph = ui::makeGlyph(parent, iconName, x, y, size, 2.0);
        glyph->setColor(color);
        return glyph;
    }
    return nullptr;
}

} // namespace

PluginSurfaceWindowBase::PluginSurfaceWindowBase(const ShellContext& ctx, QString pluginId,
                                                 bool useDismissLayer, bool useGlass,
                                                 std::function<void()> onCloseCallback,
                                                 QWindow* parent)
    : OverlayWindowBase(ctx, useDismissLayer, parent)
    , m_pluginId(std::move(pluginId))
    , m_useGlass(useGlass)
    , m_onCloseCallback(std::move(onCloseCallback)) {}

PluginSurfaceWindowBase::~PluginSurfaceWindowBase() {
    stopTransitionAndNotify();
    QPointer<QQuickItem> none;
    destroyManagedContent(none, /*deferred=*/false);
    if (m_useGlass) m_glass.deactivate();
    closeDismissLayer();
}

void PluginSurfaceWindowBase::initStage(QQuickItem::TransformOrigin origin, int openMs,
                                        QEasingCurve::Type openCurve, int closeMs,
                                        QEasingCurve::Type closeCurve, qreal minScale) {
    m_stage = new QQuickItem(contentItem());
    m_stage->setZ(1.0);
    m_stage->setTransformOrigin(origin);
    m_stageMinScale = minScale;
    m_transition->setOpenTiming(openMs, openCurve);
    m_transition->setCloseTiming(closeMs, closeCurve);
    m_transition->onStep = [this](qreal t, bool) { applyStageAnim(t); };
    bindAppearanceSignals();
}

void PluginSurfaceWindowBase::attachGlass(const QRectF& rect, qreal radius) {
    if (m_useGlass && m_stage) m_glass.attach(m_stage, rect, radius, u"liquid"_s);
}

void PluginSurfaceWindowBase::finishOpenSurface(bool resume, QQuickItem* focusItem) {
    m_transition->open(isReduceMotion(), resume);
    if (!isVisible()) show();
    requestActivate();
    if (focusItem) focusItem->forceActiveFocus();
}

void PluginSurfaceWindowBase::closeSurface() {
    const bool wasOpen = m_open;
    if (!wasOpen && (!isVisible() || m_transition->isClosing())) return;
    m_open = false;
    notifyClosedOnce();
    m_transition->close(isReduceMotion() || !isVisible());
    if (wasOpen) emit closed();
}

void PluginSurfaceWindowBase::stopTransitionAndNotify() {
    if (m_transition) m_transition->stop();
    notifyClosedOnce();
}

void PluginSurfaceWindowBase::notifyClosedOnce() {
    if (m_closeNotified) return;
    m_closeNotified = true;
    if (m_onCloseCallback) m_onCloseCallback();
}

void PluginSurfaceWindowBase::syncGlass() {
    if (m_useGlass) m_glass.sync(isGlassEnabled(), isReduceTransparency(), currentPalette());
}

void PluginSurfaceWindowBase::applyStageAnim(qreal t) {
    if (!m_stage) return;
    const qreal c = motion::clamp01(t);
    m_stage->setOpacity(c);
    if (m_stageMinScale < 1.0) m_stage->setScale(motion::lerpVal(m_stageMinScale, 1.0, c));
}

void PluginSurfaceWindowBase::ensureManagedContent(
    QPointer<QQuickItem>& contentItem, QQuickItem* host,
    const std::function<QQuickItem*(QQuickItem*)>& createFn) {
    if (contentItem || !createFn || !host) return;
    QQuickItem* created = createFn(host);
    if (!created) return;
    if (created->parentItem() != host) created->setParentItem(host);
    contentItem = created;
    ui::place(created, 0.0, 0.0, host->width(), host->height());
}

void PluginSurfaceWindowBase::destroyManagedContent(QPointer<QQuickItem>& contentItem, bool deferred) {
    if (deferred) {
        auto* doomed = contentItem.data();
        if (!doomed) return;
        contentItem = nullptr;
        doomed->setVisible(false);
        doomed->setParentItem(nullptr);
        m_deferredDestroys.removeIf([](const QPointer<QQuickItem>& p) { return p.isNull(); });
        m_deferredDestroys.push_back(doomed);
        doomed->deleteLater();
        return;
    }

    if (auto* doomed = contentItem.data()) {
        contentItem = nullptr;
        doomed->setParentItem(nullptr);
        delete doomed;
    }
    const auto pending = std::move(m_deferredDestroys);
    m_deferredDestroys.clear();
    for (const QPointer<QQuickItem>& item : pending) {
        if (auto* raw = item.data()) {
            raw->setParentItem(nullptr);
            delete raw;
        }
    }
}

void PluginSurfaceWindowBase::onBeforeClose() { closeSurface(); }

void PluginSurfaceWindowBase::onFinishClose() {
    if (m_useGlass) {
        m_glass.deactivate();
        if (auto* fb = m_glass.fallbackBg()) fb->setVisible(false);
    }
    closeDismissLayer();
    hideAndTrim();
    onCleanupAfterClose();
}

QScreen* PluginSurfaceWindowBase::findScreenByName(const QString& name) {
    if (name.isEmpty() || !QGuiApplication::instance()) return nullptr;
    for (QScreen* s : QGuiApplication::screens()) {
        if (s && s->name() == name) return s;
    }
    return nullptr;
}

QPoint PluginSurfaceWindowBase::toScreenLocal(const QScreen* scr, int x, int y) noexcept {
    if (!scr) return QPoint(x, y);
    const QRect geo = scr->geometry();
    return geo.contains(x, y) ? QPoint(x - geo.x(), y - geo.y()) : QPoint(x, y);
}

int PluginSurfaceWindowBase::screenEdgeMargin() noexcept { return static_cast<int>(T::Space::Sm); }

int PluginSurfaceWindowBase::barTopOffset(int barHeight) noexcept {
    return barHeight + static_cast<int>(T::Space::Xs) + static_cast<int>(T::Space::Xxs);
}

LayerSurfaceConfig PluginSurfaceWindowBase::makeOverlayConfig(const QString& nsPrefix,
                                                              const QScreen* scr) const {
    LayerSurfaceConfig cfg;
    cfg.layer = LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = nsPrefix + m_pluginId;
    cfg.screenName = scr ? scr->name() : QString{};
    cfg.anchorTop = false;
    cfg.anchorBottom = false;
    cfg.anchorLeft = false;
    cfg.anchorRight = false;
    cfg.keyboard = LayerSurfaceConfig::KeyboardMode::Exclusive;
    return cfg;
}

PluginPanelWindow::PluginPanelWindow(const ShellContext& ctx, QString pluginId,
                                     PluginManifest manifest, Callbacks callbacks, QWindow* parent)
    : PluginSurfaceWindowBase(ctx, std::move(pluginId), /*useDismissLayer=*/true, /*useGlass=*/true,
                              callbacks.onClose, parent)
    , m_manifest(std::move(manifest))
    , m_callbacks(std::move(callbacks))
    , m_cornerRadius(T::Radius::Window) {
    m_cornerRadius = isPopoverStyle() ? T::Radius::Card : T::Radius::Window;
    initStage(isPopoverStyle() ? QQuickItem::Top : QQuickItem::Center,
              kPanelOpenMs, QEasingCurve::OutExpo, kPanelCloseMs, QEasingCurve::OutCubic, kStageMinScale);
    attachGlass(QRectF(0.0, 0.0, 100.0, 100.0), m_cornerRadius);

    m_contentHost = new QQuickItem(m_stage);
    m_contentHost->setZ(2.0);
    m_contentHost->setClip(true);
    ensureChrome();
}

PluginPanelWindow::~PluginPanelWindow() {
    stopTransitionAndNotify();
    destroyContent(/*deferred=*/false);
}

bool PluginPanelWindow::isPopoverStyle() const noexcept {
    if (m_manifest.panel.style == u"popover") return true;
    if (m_manifest.panel.style == u"window") return false;
    return m_manifest.hasKind(PluginKind::BarWidget);
}

QScreen* PluginPanelWindow::resolveAnchorScreen(const SurfaceAnchor& anchor) const {
    if (anchor.valid && !anchor.screenName.isEmpty()) {
        if (QScreen* s = findScreenByName(anchor.screenName)) return s;
    }
    return resolveTargetScreen(m_screen.data());
}

QSize PluginPanelWindow::resolvedPanelSize(const QScreen* target) const noexcept {
    const int edge = screenEdgeMargin();
    const int scrW = target ? target->size().width() : 1920;
    const int scrH = target ? target->size().height() : 1080;
    const EdgeMargins edges = overlayEdgeMargins(m_ctx, target);
    const int availW = std::max(kMinPanelWidth, scrW - edges.left - edges.right - edge * 2);
    const int availH = std::max(kMinPanelHeight, scrH - edges.top - edges.bottom - edge * 2);
    const int reqW = m_manifest.panel.width > 0 ? m_manifest.panel.width : kDefaultPanelWidth;
    const int reqH = m_manifest.panel.height > 0 ? m_manifest.panel.height : kDefaultPanelHeight;
    return QSize(std::clamp(reqW, kMinPanelWidth, availW),
                 std::clamp(reqH, kMinPanelHeight, availH));
}

void PluginPanelWindow::updateManifest(PluginManifest manifest) {
    m_manifest = std::move(manifest);
    m_cornerRadius = isPopoverStyle() ? T::Radius::Card : T::Radius::Window;
    if (m_stage) m_stage->setTransformOrigin(isPopoverStyle() ? QQuickItem::Top : QQuickItem::Center);
    ensureChrome();
    if (isOpen()) {
        QScreen* target = m_screen.data();
        if (!target) target = resolveTargetScreen();
        const QSize sz = resolvedPanelSize(target);
        applySurfaceGeometry(target, sz.width(), sz.height());
    }
}

void PluginPanelWindow::ensureChrome() {
    if (isPopoverStyle()) {
        if (m_headerHost) m_headerHost->setVisible(false);
        if (m_headerDivider) m_headerDivider->setVisible(false);
        return;
    }
    if (!m_headerHost) {
        m_headerHost = new QQuickItem(m_stage);
        m_headerHost->setZ(3.0);

        m_titleLabel = new Label(m_headerHost);
        m_titleLabel->setFontSize(T::Type::BodySm);
        m_titleLabel->setFontWeight(QFont::DemiBold);
        m_titleLabel->setElide(TextElide::Right);
        m_titleLabel->setMaxLines(1);
        m_titleLabel->setTextAlign(TextAlign::Start);

        m_closeBtn = new Button(m_headerHost);
        m_closeBtn->setIcon(IconId::Close);
        m_closeBtn->setIconSize(static_cast<qreal>(T::Type::Body));
        m_closeBtn->setVariant(ButtonVariant::Ghost);
        m_closeBtn->setCircular(true);
        m_closeBtn->setControlHeight(T::ControlSize::WindowBtn);
        m_closeBtn->setFixedWidth(T::ControlSize::WindowBtn);
        m_closeBtn->setOnClick([this]() { closePanel(); });

        m_headerDivider = ui::makeFlex(m_stage, 0.0, kHeaderH, 100.0, T::Border::Hairline);
        m_headerDivider->setZ(3.0);
    }
    m_headerHost->setVisible(true);
    if (m_headerDivider) m_headerDivider->setVisible(true);
    rebuildChromeHeader();
}

void PluginPanelWindow::rebuildChromeHeader() {
    if (!m_headerHost || !m_headerHost->isVisible()) return;
    const OverlayPalette pal = currentPalette();
    if (m_titleLabel) {
        m_titleLabel->setText(m_manifest.name.isEmpty() ? m_pluginId : m_manifest.name);
        m_titleLabel->setCustomColor(pal.fg);
    }
    if (m_headerDivider) m_headerDivider->setCustomBackground(pal.sep, 0.0);
}

void PluginPanelWindow::layoutChildren(qreal w, qreal h) {
    const QSizeF sz(w, h);
    if (m_stage) m_stage->setSize(sz);
    m_glass.setGeometry(QRectF(QPointF(0.0, 0.0), sz), m_cornerRadius);

    qreal contentTop = 0.0;
    if (!isPopoverStyle() && m_headerHost && m_headerHost->isVisible()) {
        ui::place(m_headerHost, 0.0, 0.0, w, kHeaderH);
        const qreal padH = T::Space::Md;
        const qreal btnSz = T::ControlSize::WindowBtn;
        const qreal btnX = std::max<qreal>(padH, w - padH - btnSz);
        if (m_titleLabel) {
            ui::place(m_titleLabel, padH, 0.0,
                      std::max<qreal>(T::ControlSize::HeroBtn, btnX - padH - T::Space::Sm), kHeaderH);
        }
        if (m_closeBtn) ui::place(m_closeBtn, btnX, std::round((kHeaderH - btnSz) * 0.5), btnSz, btnSz);
        if (m_headerDivider) {
            ui::place(m_headerDivider, padH, kHeaderH, std::max<qreal>(0.0, w - padH * 2.0), T::Border::Hairline);
        }
        contentTop = kHeaderH + T::Border::Hairline;
    }

    const qreal contentH = std::max<qreal>(0.0, h - contentTop);
    if (m_contentHost) ui::place(m_contentHost, 0.0, contentTop, w, contentH);
    if (auto* item = m_contentItem.data()) ui::place(item, 0.0, 0.0, w, contentH);
}

void PluginPanelWindow::applySurfaceGeometry(QScreen* target, int widthPx, int heightPx) {
    const int edge = screenEdgeMargin();

    resize(widthPx, heightPx);
    layoutChildren(static_cast<qreal>(widthPx), static_cast<qreal>(heightPx));

    LayerSurfaceConfig cfg = makeOverlayConfig(u"lerp-plugin-panel-"_s, target);
    cfg.explicitSize = QSize(widthPx, heightPx);
    if (isPopoverStyle()) {
        const int scrH = target ? target->size().height() : 1080;
        const EdgeMargins edges = overlayEdgeMargins(m_ctx, target);
        QPoint anchorCenter(-1, -1);
        if (m_anchor.valid) {
            const int cx = m_anchor.x + (m_anchor.width > 0 ? m_anchor.width / 2 : 0);
            const int cy = m_anchor.y + (m_anchor.height > 0 ? m_anchor.height / 2 : 0);
            anchorCenter = (m_anchor.edge >= 0) ? QPoint(cx, cy) : toScreenLocal(target, cx, cy);
        }

        PanelEdge panelEdge = PanelEdge::Top;
        if (m_anchor.valid && m_anchor.edge >= 0 && m_anchor.edge <= static_cast<int>(PanelEdge::Right)) {
            panelEdge = static_cast<PanelEdge>(m_anchor.edge);
        } else if (m_anchor.valid && anchorCenter.y() > scrH / 2) {
            panelEdge = PanelEdge::Bottom;
        }
        applyEdgePopoverLayer(cfg, panelEdge, anchorCenter, QSize(widthPx, heightPx), target, edges,
                              edge, static_cast<int>(T::Space::Xs) + static_cast<int>(T::Space::Xxs), m_stage);
    } else {
        cfg.exclusiveZone = 0;
    }

    setLayerConfig(cfg);
    syncGlass();
}

void PluginPanelWindow::openPanel(const QString& payload, const SurfaceAnchor& anchor) {
    const bool resume = m_transition->isClosing() && isVisible();
    m_anchor = anchor;
    QScreen* target = resolveAnchorScreen(anchor);
    m_screen = target;
    m_closeNotified = false;

    const QSize sz = resolvedPanelSize(target);
    m_open = true;
    ensureChrome();
    rebuildChromeHeader();
    openDismissLayer(target, u"lerp-plugin-panel-dismiss"_s);
    if (target) setScreen(target);
    applySurfaceGeometry(target, sz.width(), sz.height());
    ensureManagedContent(m_contentItem, m_contentHost, m_callbacks.createContent);

    if (m_callbacks.onOpen) m_callbacks.onOpen(payload);
    finishOpenSurface(resume, m_contentItem.data());
}

void PluginPanelWindow::togglePanel(const QString& payload, const SurfaceAnchor& anchor) {
    if (isOpen()) closePanel();
    else openPanel(payload, anchor);
}

void PluginPanelWindow::onAppearanceChanged() {
    rebuildChromeHeader();
    if (isOpen()) syncGlass();
}

void PluginPanelWindow::onCleanupAfterClose() {
    if (!m_manifest.keepLoaded) destroyContent(/*deferred=*/true);
}

void PluginPanelWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    if (width() > 0 && height() > 0) {
        layoutChildren(static_cast<qreal>(width()), static_cast<qreal>(height()));
        if (isOpen()) syncGlass();
    }
}

PluginMenuWindow::PluginMenuWindow(const ShellContext& ctx, QString pluginId,
                                   Callbacks callbacks, QWindow* parent)
    : PluginSurfaceWindowBase(ctx, std::move(pluginId), /*useDismissLayer=*/true, /*useGlass=*/true,
                              callbacks.onClose, parent)
    , m_callbacks(std::move(callbacks)) {
    initStage(QQuickItem::Top, kMenuOpenMs, QEasingCurve::OutExpo,
              kMenuCloseMs, QEasingCurve::OutCubic, kStageMinScale);
    attachGlass(QRectF(0.0, 0.0, static_cast<qreal>(kMenuWidth), 100.0), T::Radius::Lg);

    m_body = new QQuickItem(m_stage);
    m_body->setZ(2.0);
    m_body->setClip(true);
}

PluginMenuWindow::~PluginMenuWindow() {
    stopTransitionAndNotify();
    clearRows();
}

PluginMenuWindow::PositionHint PluginMenuWindow::parsePositionHint(
    const QString& payload, const SurfaceAnchor& anchor) const {
    PositionHint hint;
    if (!payload.trimmed().isEmpty()) {
        QJsonParseError err{};
        if (const QJsonDocument doc = QJsonDocument::fromJson(payload.toUtf8(), &err);
            err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            if (const QJsonValue xv = obj.value(u"x"_s); xv.isDouble() && std::isfinite(xv.toDouble())) {
                hint.hasX = true;
                hint.x = static_cast<int>(std::lround(xv.toDouble()));
            }
            if (const QJsonValue yv = obj.value(u"y"_s); yv.isDouble() && std::isfinite(yv.toDouble())) {
                hint.hasY = true;
                hint.y = static_cast<int>(std::lround(yv.toDouble()));
            }
            if (const QJsonValue sv = obj.value(u"screen"_s); sv.isString()) hint.screenName = sv.toString();
        }
    }
    if (anchor.valid) {
        if (!hint.hasX) {
            hint.hasX = true;
            hint.x = anchor.x + (anchor.width > 0 ? anchor.width / 2 : 0) - kMenuWidth / 2;
            hint.screenLocal = (anchor.edge >= 0);
        }
        if (!hint.hasY) {
            hint.hasY = true;
            hint.y = anchor.y + (anchor.height > 0 ? anchor.height / 2 : 0);
            hint.screenLocal = (anchor.edge >= 0);
        }
        hint.edge = anchor.edge;
        if (hint.screenName.isEmpty()) hint.screenName = anchor.screenName;
    }
    return hint;
}

QScreen* PluginMenuWindow::resolveMenuScreen(const PositionHint& hint) const {
    if (!hint.screenName.isEmpty()) {
        if (QScreen* s = findScreenByName(hint.screenName)) return s;
    }
    return resolveTargetScreen(m_screen.data());
}

int PluginMenuWindow::maxMenuHeight(const QScreen* scr) const {
    const int scrH = scr ? scr->size().height() : 1080;
    const int edge = screenEdgeMargin();
    const EdgeMargins edges = overlayEdgeMargins(m_ctx, scr);
    return std::min(kMaxMenuCapHeight, std::max(kMinMenuHeight, scrH - edges.top - edges.bottom - edge * 4));
}

QString PluginMenuWindow::currentSelectedId() const {
    return (m_selectedIndex >= 0 && static_cast<std::size_t>(m_selectedIndex) < m_rows.size())
        ? m_rows[static_cast<std::size_t>(m_selectedIndex)].id
        : QString{};
}

void PluginMenuWindow::clearRows() {
    m_rows.clear();
    m_selectedIndex = -1;
    m_scroll = nullptr;
    if (!m_body) return;
    for (QQuickItem* child : m_body->childItems()) {
        if (!child) continue;
        child->setParentItem(nullptr);
        child->deleteLater();
    }
}

void PluginMenuWindow::openMenu(const QVector<PluginMenuItem>& items, const QString& payload,
                                const SurfaceAnchor& anchor) {
    const bool resume = m_transition->isClosing() && isVisible();
    m_items = items;
    m_posHint = parsePositionHint(payload, anchor);
    QScreen* target = resolveMenuScreen(m_posHint);
    m_screen = target;
    m_closeNotified = false;
    m_open = true;

    openDismissLayer(target, u"lerp-plugin-menu-dismiss"_s);
    if (target) setScreen(target);
    if (m_callbacks.onOpen) m_callbacks.onOpen(payload);

    rebuildContent();
    finishOpenSurface(resume);
}

void PluginMenuWindow::refreshItems(const QVector<PluginMenuItem>& items) {
    const QString selectedId = currentSelectedId();
    m_items = items;
    if (isOpen()) rebuildContent(selectedId);
}

void PluginMenuWindow::rebuildContent(const QString& preserveSelectedId) {
    clearRows();
    if (!m_body) return;

    const OverlayPalette pal = currentPalette();
    const qreal innerW = static_cast<qreal>(kMenuWidth) - kMenuPad * 2.0;
    const qreal rowRadius = T::Radius::Sm;
    const QScreen* scr = m_screen.data();
    if (!scr) scr = resolveTargetScreen();
    const qreal maxScrollH = std::max<qreal>(static_cast<qreal>(kMinMenuHeight),
                                             static_cast<qreal>(maxMenuHeight(scr)) - kMenuPadY * 2.0);

    if (m_items.isEmpty()) {
        auto* emptyLbl = ui::makeLabel(m_body, u"No menu items"_s, T::Type::Label, QFont::Normal,
                                       kMenuPad, kMenuPadY, innerW, kMenuRowSingleH, TextAlign::Center);
        emptyLbl->setCustomColor(pal.fg2);
        applySurfaceGeometry(static_cast<int>(std::ceil(kMenuRowSingleH + kMenuPadY * 2.0)));
        return;
    }

    qreal naturalH = 0.0;
    for (const PluginMenuItem& item : m_items) {
        naturalH += item.separator ? kMenuSepH : (item.subtitle.isEmpty() ? kMenuRowSingleH : kMenuRowSubH);
    }

    const qreal scrollH = std::min(naturalH, maxScrollH);
    auto* scroll = new ScrollView(m_body);
    scroll->setContentPadding(0.0, 0.0);
    scroll->setContentSpacing(T::Space::None);
    ui::place(scroll, kMenuPad, kMenuPadY, innerW, scrollH);
    m_scroll = scroll;

    m_rows.reserve(static_cast<std::size_t>(m_items.size()));
    for (qsizetype i = 0; i < m_items.size(); ++i) {
        const PluginMenuItem& item = m_items[i];
        const int idx = static_cast<int>(i);

        if (item.separator) {
            auto* sepWrap = new QQuickItem();
            sepWrap->setImplicitWidth(innerW);
            sepWrap->setImplicitHeight(kMenuSepH);
            sepWrap->setSize(QSizeF(innerW, kMenuSepH));
            ui::makeHairline(sepWrap, T::Space::Sm, std::floor(kMenuSepH * 0.5),
                             std::max<qreal>(0.0, innerW - T::Space::Sm * 2.0), pal.sep);
            scroll->content()->addChild(sepWrap, 0.0);
            m_rows.push_back(RowUi{item.id, true, false, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr});
            continue;
        }

        const bool hasSub = !item.subtitle.isEmpty();
        const qreal rowH = hasSub ? kMenuRowSubH : kMenuRowSingleH;

        auto* hit = new InteractiveArea();
        hit->setImplicitWidth(innerW);
        hit->setImplicitHeight(rowH);
        hit->setSize(QSizeF(innerW, rowH));
        hit->setCursor(item.enabled ? Qt::PointingHandCursor : Qt::ArrowCursor);
        hit->setOpacity(item.enabled ? 1.0 : menu_style::kDisabledOpacity);

        auto* hoverBg = ui::makeFlex(hit, 0.0, 0.0, innerW, rowH);
        hoverBg->setCustomBackground(pal.accent, rowRadius);
        hoverBg->setVisible(false);
        hoverBg->setZ(0.0);

        qreal leftInset = menu_style::kRowPadLeft;
        QQuickItem* leadItem = nullptr;
        if (!item.icon.isEmpty()) {
            leadItem = createMenuIcon(hit, item.icon, menu_style::kRowPadLeft,
                                      std::round((rowH - kMenuIconSz) * 0.5),
                                      kMenuIconSz, item.enabled ? pal.fg : pal.fg2);
            if (leadItem) {
                leftInset = menu_style::kRowPadLeft + kMenuIconSz + menu_style::kGlyphGap;
            }
        }
        const qreal rightInset = item.checked ? (menu_style::kRowPadRight + kMenuCheckSz + T::Space::Xs) : menu_style::kRowPadRight;
        const qreal textW = std::max<qreal>(T::ControlSize::Md, innerW - leftInset - rightInset);

        auto* titleLbl = ui::makeLabel(hit, item.label, T::Type::BodySm, QFont::Normal, leftInset,
                                       hasSub ? T::Space::Xs : 0.0, textW,
                                       hasSub ? static_cast<qreal>(T::Type::Title) : rowH,
                                       TextAlign::Start, TextElide::Right);
        titleLbl->setCustomColor(pal.fg);
        titleLbl->setZ(2.0);
        Label* subLbl = nullptr;
        if (hasSub) {
            subLbl = ui::makeLabel(hit, item.subtitle, T::Type::Caption, QFont::Normal, leftInset,
                                   T::Space::Xs + T::Type::Title, textW, T::Type::Body,
                                   TextAlign::Start, TextElide::Right);
            subLbl->setCustomColor(pal.fg2);
            subLbl->setZ(2.0);
        }

        Icon* check = nullptr;
        if (item.checked) {
            check = new Icon(hit);
            check->setIcon(IconId::Check);
            check->setSize(kMenuCheckSz);
            check->setCustomColor(pal.accent);
            check->setZ(2.0);
            ui::place(check, innerW - menu_style::kRowPadRight - kMenuCheckSz,
                      std::round((rowH - kMenuCheckSz) * 0.5), kMenuCheckSz, kMenuCheckSz);
        }

        if (item.enabled) {
            hit->onHoverChanged = [this, idx](bool hovered) {
                if (hovered) m_selectedIndex = idx;
                else if (m_selectedIndex == idx) m_selectedIndex = -1;
                updateRowHoverVisuals();
            };
            hit->onClick = [this, idx]() { activateRow(idx); };
        }

        scroll->content()->addChild(hit, 0.0);
        m_rows.push_back(RowUi{
            item.id, false, item.enabled, hit, hoverBg, titleLbl, subLbl,
            qobject_cast<Icon*>(leadItem), qobject_cast<SystemGlyph*>(leadItem), check,
        });
        if (!preserveSelectedId.isEmpty() && item.enabled && item.id == preserveSelectedId) {
            m_selectedIndex = idx;
        }
    }

    scroll->content()->relayout(true);
    scroll->syncContentGeometry();
    updateRowHoverVisuals();
    applySurfaceGeometry(std::max(kMinMenuHeight, static_cast<int>(std::ceil(scrollH + kMenuPadY * 2.0))));
}

void PluginMenuWindow::layoutMenuChildren(qreal w, qreal h) {
    const QSizeF sz(w, h);
    if (m_stage) m_stage->setSize(sz);
    if (m_body) m_body->setSize(sz);
    if (m_scroll) {
        ui::place(m_scroll, kMenuPad, kMenuPadY,
                  std::max<qreal>(T::ControlSize::Xs, w - kMenuPad * 2.0),
                  std::max<qreal>(T::ControlSize::Xs, h - kMenuPadY * 2.0));
        m_scroll->syncContentGeometry();
    }
    m_glass.setGeometry(QRectF(QPointF(0.0, 0.0), sz), menu_style::kRadius);
}

void PluginMenuWindow::updateRowHoverVisuals() {
    const OverlayPalette pal = currentPalette();
    const QColor white(0xFF, 0xFF, 0xFF);
    for (std::size_t i = 0; i < m_rows.size(); ++i) {
        auto& r = m_rows[i];
        const bool hot = !r.separator && r.enabled && static_cast<int>(i) == m_selectedIndex;
        if (r.hoverBg) {
            r.hoverBg->setVisible(hot);
            if (hot) r.hoverBg->setCustomBackground(pal.accent, T::Radius::Sm);
        }
        const QColor fg = hot ? white : pal.fg;
        if (r.titleLbl) r.titleLbl->setCustomColor(fg);
        if (r.subLbl) r.subLbl->setCustomColor(hot ? QColor(255, 255, 255, 215) : pal.fg2);
        if (r.iconItem) r.iconItem->setCustomColor(fg);
        if (r.glyphItem) r.glyphItem->setColor(fg);
        if (r.checkIcon) r.checkIcon->setCustomColor(hot ? white : pal.accent);
    }
}

void PluginMenuWindow::stepSelection(int delta) {
    if (m_rows.empty()) return;
    const int n = static_cast<int>(m_rows.size());
    const int start = (m_selectedIndex < 0 || m_selectedIndex >= n) ? (delta > 0 ? -1 : n) : m_selectedIndex;
    for (int step = 0; step < n; ++step) {
        const int cand = (start + delta * (step + 1) + n * 4) % n;
        const auto& r = m_rows[static_cast<std::size_t>(cand)];
        if (!r.separator && r.enabled) {
            m_selectedIndex = cand;
            updateRowHoverVisuals();
            if (m_scroll && r.hit) m_scroll->ensureRangeVisible(r.hit->y(), r.hit->y() + r.hit->height(), T::Space::Xs);
            return;
        }
    }
}

void PluginMenuWindow::activateRow(int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= m_rows.size()) return;
    const RowUi& row = m_rows[static_cast<std::size_t>(index)];
    if (row.separator || !row.enabled) return;
    const QString itemId = row.id;
    closeMenu();
    if (m_callbacks.onSelect) m_callbacks.onSelect(itemId);
}

void PluginMenuWindow::applySurfaceGeometry(int heightPx) {
    const QScreen* scr = m_screen.data();
    if (!scr) scr = resolveTargetScreen();
    const int scrW = scr ? scr->size().width() : 1920;
    const int scrH = scr ? scr->size().height() : 1080;
    const int edge = screenEdgeMargin();
    const EdgeMargins edges = overlayEdgeMargins(m_ctx, scr);
    const int clampedH = std::clamp(heightPx, kMinMenuHeight, maxMenuHeight(scr));

    const int refX = m_posHint.hasX ? m_posHint.x : (scr ? scr->geometry().x() : 0);
    const int refY = m_posHint.hasY ? m_posHint.y : (scr ? scr->geometry().y() : 0);
    const QPoint localPt = m_posHint.screenLocal ? QPoint(refX, refY) : toScreenLocal(scr, refX, refY);

    LayerSurfaceConfig cfg = makeOverlayConfig(u"lerp-plugin-menu-"_s, scr);
    cfg.exclusiveZone = -1;
    cfg.explicitSize = QSize(kMenuWidth, clampedH);

    if (m_posHint.edge == static_cast<int>(PanelEdge::Left)
        || m_posHint.edge == static_cast<int>(PanelEdge::Right)) {
        const bool isLeft = (m_posHint.edge == static_cast<int>(PanelEdge::Left));
        const int minY = edges.top + edge;
        const int maxY = std::max(minY, scrH - edges.bottom - clampedH - edge);
        cfg.anchorTop = true;
        cfg.anchorLeft = isLeft;
        cfg.anchorRight = !isLeft;
        cfg.marginTop = m_posHint.hasY ? std::clamp(localPt.y() - clampedH / 2, minY, maxY) : minY;
        if (isLeft) cfg.marginLeft = barTopOffset(edges.left);
        else cfg.marginRight = barTopOffset(edges.right);
    } else if (m_posHint.edge == static_cast<int>(PanelEdge::Bottom)) {
        const int minX = edges.left + edge;
        const int maxX = std::max(minX, scrW - edges.right - kMenuWidth - edge);
        cfg.anchorBottom = true;
        cfg.anchorLeft = true;
        cfg.marginLeft = m_posHint.hasX ? std::clamp(localPt.x(), minX, maxX) : maxX;
        cfg.marginBottom = barTopOffset(edges.bottom);
    } else {
        const int minX = edges.left + edge;
        const int maxX = std::max(minX, scrW - edges.right - kMenuWidth - edge);
        const int minY = edges.top + edge;
        const int maxY = std::max(minY, scrH - edges.bottom - clampedH - edge);
        cfg.anchorTop = true;
        cfg.anchorLeft = true;
        cfg.marginLeft = m_posHint.hasX ? std::clamp(localPt.x(), minX, maxX) : maxX;
        cfg.marginTop = (m_posHint.edge == static_cast<int>(PanelEdge::Top))
            ? barTopOffset(edges.top)
            : std::clamp(m_posHint.hasY ? localPt.y() : barTopOffset(edges.top), minY, maxY);
    }

    resize(kMenuWidth, clampedH);
    layoutMenuChildren(static_cast<qreal>(kMenuWidth), static_cast<qreal>(clampedH));
    setLayerConfig(cfg);
    syncGlass();
}

void PluginMenuWindow::onAppearanceChanged() {
    if (isOpen()) rebuildContent(currentSelectedId());
}

void PluginMenuWindow::onCleanupAfterClose() { clearRows(); }

void PluginMenuWindow::keyPressEvent(QKeyEvent* ev) {
    if (!ev) return;
    if (ev->key() == Qt::Key_Down || ev->key() == Qt::Key_Up) {
        stepSelection(ev->key() == Qt::Key_Down ? 1 : -1);
        ev->accept();
        return;
    }
    if ((ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter) && m_selectedIndex >= 0) {
        activateRow(m_selectedIndex);
        ev->accept();
        return;
    }
    OverlayWindowBase::keyPressEvent(ev);
}

void PluginMenuWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    if (width() > 0 && height() > 0) {
        layoutMenuChildren(static_cast<qreal>(width()), static_cast<qreal>(height()));
        if (isOpen()) syncGlass();
    }
}

PluginOverlayWindow::PluginOverlayWindow(const ShellContext& ctx, QString pluginId,
                                         PluginManifest manifest, Callbacks callbacks, QWindow* parent)
    : PluginSurfaceWindowBase(ctx, std::move(pluginId), /*useDismissLayer=*/false, /*useGlass=*/false,
                              callbacks.onClose, parent)
    , m_manifest(std::move(manifest))
    , m_callbacks(std::move(callbacks)) {
    initStage(QQuickItem::Center, kOverlayOpenMs, QEasingCurve::OutCubic,
              kOverlayCloseMs, QEasingCurve::OutCubic, 1.0);
    m_contentHost = new QQuickItem(m_stage);
    m_contentHost->setZ(2.0);
    m_contentHost->setClip(true);
}

PluginOverlayWindow::~PluginOverlayWindow() {
    stopTransitionAndNotify();
    destroyContent(/*deferred=*/false);
}

void PluginOverlayWindow::syncContentSize() {
    const QSizeF sz(static_cast<qreal>(width()), static_cast<qreal>(height()));
    if (m_stage) m_stage->setSize(sz);
    if (m_contentHost) m_contentHost->setSize(sz);
    if (auto* item = m_contentItem.data()) ui::place(item, 0.0, 0.0, sz.width(), sz.height());
}

void PluginOverlayWindow::openOverlay(const QString& payload) {
    const bool resume = m_transition->isClosing() && isVisible();
    QScreen* target = resolveTargetScreen();
    m_screen = target;
    m_closeNotified = false;

    LayerSurfaceConfig cfg = makeOverlayConfig(u"lerp-plugin-overlay-"_s, target);
    cfg.anchorTop = true;
    cfg.anchorBottom = true;
    cfg.anchorLeft = true;
    cfg.anchorRight = true;
    cfg.exclusiveZone = -1;

    m_open = true;
    if (target) setScreen(target);
    resize(target ? target->size() : QSize(1920, 1080));
    setLayerConfig(cfg);
    syncContentSize();
    ensureManagedContent(m_contentItem, m_contentHost, m_callbacks.createContent);

    if (m_callbacks.onOpen) m_callbacks.onOpen(payload);
    finishOpenSurface(resume, m_contentItem.data());
}

void PluginOverlayWindow::onAppearanceChanged() {
    if (isOpen()) update();
}

void PluginOverlayWindow::onCleanupAfterClose() {
    if (!m_manifest.keepLoaded) destroyContent(/*deferred=*/true);
}

void PluginOverlayWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    if (width() > 0 && height() > 0) syncContentSize();
}

} // namespace lerp::shell::plugin

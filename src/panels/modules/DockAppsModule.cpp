#include "panels/modules/DockAppsModule.hpp"

#include "overlays/ContextMenuWindow.hpp"
#include "platform/AppCatalog.hpp"
#include "platform/EdgeVisibility.hpp"
#include "platform/ForeignToplevelClient.hpp"
#include "platform/HyprClient.hpp"
#include "platform/SystemActions.hpp"
#include "plugins/PluginHost.hpp"
#include "surfaces/DockIconRenderer.hpp"
#include "surfaces/DockModel.hpp"
#include "ui/LayerPlacement.hpp"
#include "ui/ShellGlass.hpp"
#include "ui/ShellMotion.hpp"
#include "ui/ShellWindow.hpp"

#include <lerp/core/IconCache.h>
#include <lerp/core/TypedSettings.h>
#include <lerp/kit/LerpKit.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHash>
#include <QIcon>
#include <QMimeData>
#include <QPointer>
#include <QQuickWindow>
#include <QScreen>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct wl_surface;

namespace lerp::shell {

using namespace Qt::StringLiterals;
using namespace lerp::kit;

namespace {

constexpr double kTopPad = static_cast<double>(kDockTopPadPx);
constexpr double kBottomPad = static_cast<double>(kDockBottomPadPx);
constexpr double kSepWidth = 9.0;
constexpr double kIndicatorDotPx = 4.0;
constexpr double kMinIconSize = 24.0;
constexpr double kMagRangeFactor = 2.6;
constexpr double kPressedScale = 0.92;
constexpr double kDragStartThresholdPx = 8.0;
constexpr double kDraggedOpacity = 0.92;
constexpr double kDragZ = 100.0;
constexpr int kMaxMenuWindows = 8;
constexpr int kInputEdgeMargin = 6;
constexpr qreal kHoverMaxWidth = 360.0;
constexpr qreal kHoverMinCapWidth = 120.0;
constexpr int kLaunchBounceHops = 3;
constexpr int kFocusBounceHops = 1;
constexpr int kBounceHopMs = 460;
constexpr int kSpringLoadDelayMs = 550;
constexpr int kExternalDragEndDelayMs = 60;

[[nodiscard]] qreal snapPx(qreal v, qreal dpr) noexcept {
    return std::round(v * dpr) / dpr;
}

class DockAppsModule final : public PanelModule {
public:
    DockAppsModule(QString id,
                   const ShellContext& ctx,
                   QQuickItem* parentItem,
                   PanelModuleCallbacks cb)
        : PanelModule(std::move(id), parentItem)
        , m_ctx(ctx)
        , m_cb(std::move(cb))
        , m_container(new QQuickItem(parentItem))
        , m_fsWatcher(new QFileSystemWatcher(this))
        , m_rectTimer(new QTimer(this))
        , m_springTimer(new QTimer(this))
        , m_dragEndTimer(new QTimer(this)) {
        m_container->setClip(false);
        m_bounceClock.start();

        m_rectTimer->setSingleShot(true);
        m_rectTimer->setInterval(16);
        connect(m_rectTimer, &QTimer::timeout, this, &DockAppsModule::reportMinimizeRects);

        m_springTimer->setSingleShot(true);
        m_springTimer->setInterval(kSpringLoadDelayMs);
        connect(m_springTimer, &QTimer::timeout, this, [this]() { springSlot(m_springIndex); });

        m_dragEndTimer->setSingleShot(true);
        m_dragEndTimer->setInterval(kExternalDragEndDelayMs);
        connect(m_dragEndTimer, &QTimer::timeout, this, [this]() {
            m_externalDragActive = false;
            m_externalDragHasLocalFiles = false;
            m_springTimer->stop();
            m_springIndex = -1;
            m_springKey.clear();
            handleWindowPointerLeave();
            if (m_cb.onKeepVisibleChanged) m_cb.onKeepVisibleChanged();
        });

        m_model.setAppLookup([this](const QString& appId) -> std::optional<AppMetadata> {
            if (const InstalledApp* app = m_ctx.apps ? m_ctx.apps->findForWindow(appId) : nullptr) {
                return AppCatalog::toAppMetadata(*app);
            }
            return std::nullopt;
        });

        buildHoverTooltip();
        refreshBehaviorSettings();
        syncPinnedAppsFromDisk();
        m_model.setOpenWindows(m_ctx.hypr ? m_ctx.hypr->windows() : QVector<WindowState>{});
        connectSignals();
        rebuildSlots();
        recomputeGeometries();
    }

    ~DockAppsModule() override {
        if (m_contextMenu) {
            m_contextMenu->closeOverlay();
            m_contextMenu.reset();
        }
        clearAllMinimizeRects();
        hideHoverTooltip();
        m_hoverTooltipWindow.reset();
        m_slotVisuals.clear();
    }

    [[nodiscard]] QQuickItem* item() const override { return m_container; }

    [[nodiscard]] qreal preferredMainExtent(qreal /*crossAxisPx*/) const override {
        return static_cast<qreal>(m_currentMainExtent);
    }

    [[nodiscard]] int crossOverflowPx() const noexcept override {
        const double magExtra = static_cast<double>(m_configuredIconSize) * std::max(0.0, effectiveMag() - 1.0);
        const double bounceExtra = m_bounceOnLaunch ? std::max(16.0, m_configuredIconSize * 0.45) : 0.0;
        const double raw = std::max(magExtra, bounceExtra) + 28.0;
        return static_cast<int>(std::ceil(raw / 4.0)) * 4;
    }

    [[nodiscard]] QRect extraInputRect() const noexcept override { return m_extraInputRect; }

    [[nodiscard]] bool preventsAutoHide() const noexcept override {
        return isContextMenuOpen() || m_dragging || m_externalDragActive;
    }

    [[nodiscard]] bool handlesWindowEvents() const noexcept override { return true; }

    void setBounds(const QRectF& rect) override {
        PanelModule::setBounds(rect);
        m_bounds = rect;
        layoutSlots();
        scheduleMinimizeRectReport();
    }

    void syncHostState(const PanelHostState& state) override {
        const PanelEdge prevEdge = m_host.edge;
        const int prevIcon = m_configuredIconSize;
        const int prevPhys = computeTargetIconPhysPx();
        const int prevOverflow = crossOverflowPx();

        PanelModule::syncHostState(state);
        m_configuredIconSize = dockIconPxForThickness(state.thicknessPx);
        m_configuredSpacing = std::clamp(state.spacingPx, 0, 24);

        if (m_host.hideProgress >= 0.25) {
            m_hoverLabelOpacity.snap(0.0);
            hideHoverTooltip();
        }
        if (prevEdge != m_host.edge) {
            configureHoverTooltipSurface();
        }
        if (computeTargetIconPhysPx() != prevPhys) {
            refreshUnresolvedIcons(true);
        }
        recomputeGeometries();
        if (prevEdge != m_host.edge || prevIcon != m_configuredIconSize || crossOverflowPx() != prevOverflow) {
            if (m_cb.onOverflowChanged) m_cb.onOverflowChanged();
        }
        layoutSlots();
        scheduleMinimizeRectReport();
    }

    void syncTheme(const BarPalette& pal, bool dark) override {
        m_pal = pal;
        m_dark = dark;
        const OverlayPalette op = policy::palette(m_ctx);
        if (m_hoverLabel) m_hoverLabel->setCustomColor(withAlpha(op.fg, op.dark ? 235 : 219));
        m_measuredHoverText.clear();

        const QColor dotColor = withAlpha(pal.fg, dark ? 217 : 178);
        const QColor sepColor = withAlpha(pal.fg, dark ? 76 : 64);
        for (auto& vis : m_slotVisuals) {
            if (vis->indicatorDot) vis->indicatorDot->setCustomBackground(dotColor, kIndicatorDotPx * 0.5);
            if (vis->separatorLine) vis->separatorLine->setCustomBackground(sepColor, 0.0);
        }
    }

    void handleWindowPointerMove(const QPointF& winPos) override {
        if (m_slots.isEmpty() || !m_container) {
            handleWindowPointerLeave();
            return;
        }
        const QPointF local = m_container->mapFromScene(winPos);
        const double ptrMain = mainCoord(local);
        const double modLen = mainBoundsLen();
        const bool inside = m_dragging || m_externalDragActive
            || (ptrMain >= -kInputEdgeMargin && ptrMain <= modLen + kInputEdgeMargin);
        if (!inside) {
            if (m_pointerInside) handleWindowPointerLeave();
            return;
        }

        const double restW = computeRestWidth(m_effectiveIconSize);
        const double mappedRest = modLen > 1.0
            ? std::clamp(ptrMain * (restW / modLen), 0.0, restW)
            : (restW * 0.5);
        if (!m_pointerInside) m_hoverX.snap(mappedRest);
        m_pointerInside = true;
        m_hoverX.target = mappedRest;
        m_hoverBlend.target = (effectiveMag() > 1.0) ? 1.0 : 0.0;

        if (m_leftButtonDown && m_dragCandidate && !m_dragging && m_pressedIndex >= 0) {
            if (std::abs(ptrMain - m_dragPressMain) >= kDragStartThresholdPx) {
                beginDrag(m_pressedIndex, ptrMain);
            }
        }
        if (m_dragging) {
            updateDrag(ptrMain);
        }

        int nextHover = m_dragging ? m_dragIndex : hitTestSlot(m_slotGeoms, ptrMain);
        if (nextHover >= 0 && (nextHover >= m_slots.size() || m_slots[nextHover].kind == SlotKind::Separator)) {
            nextHover = -1;
        }
        const bool hoverChanged = (nextHover != m_hoveredIndex);
        m_hoveredIndex = nextHover;
        m_hoverLabelOpacity.target = (m_showLabels && !m_dragging && !isContextMenuOpen()
                                      && m_host.hideProgress < 0.25 && m_hoveredIndex >= 0) ? 1.0 : 0.0;
        if (effectiveMag() > 1.0 || hoverChanged) scheduleMinimizeRectReport();

        if (policy::isReduceMotion(m_ctx)) {
            m_hoverBlend.snap(m_hoverBlend.target);
            m_hoverX.snap(m_hoverX.target);
            m_hoverLabelOpacity.snap(m_hoverLabelOpacity.target);
            applyAnimatedFrame();
            return;
        }
        if (hasPendingAnimation()) {
            startAnimation();
        } else if (hoverChanged) {
            layoutSlots();
        }
    }

    void handleWindowPointerLeave() override {
        if (m_dragging || m_externalDragActive) return;
        if (!m_pointerInside && m_hoveredIndex < 0 && m_pressedIndex < 0) return;
        m_pointerInside = false;
        m_hoverBlend.target = 0.0;
        m_hoverLabelOpacity.target = 0.0;
        m_hoveredIndex = -1;
        if (!m_leftButtonDown) {
            m_pressedIndex = -1;
            m_dragCandidate = false;
        }
        scheduleMinimizeRectReport();
        if (policy::isReduceMotion(m_ctx)) {
            m_hoverBlend.snap(0.0);
            m_hoverLabelOpacity.snap(0.0);
            applyAnimatedFrame();
            return;
        }
        startAnimation();
    }

    bool handleWindowPointerPress(const QPointF& winPos, Qt::MouseButton button) override {
        if (!m_container || m_slots.isEmpty()) return false;
        const QPointF local = m_container->mapFromScene(winPos);
        const double ptrMain = mainCoord(local);
        const int idx = hitTestSlot(m_slotGeoms, ptrMain);
        if (idx < 0 || idx >= m_slots.size() || m_slots[idx].kind == SlotKind::Separator) {
            return false;
        }
        handleWindowPointerMove(winPos);
        if (button == Qt::LeftButton) {
            m_leftButtonDown = true;
            m_pressedIndex = idx;
            m_dragPressMain = ptrMain;
            m_dragCandidate = canDragSlot(idx);
            layoutSlots();
            return true;
        }
        if (button == Qt::RightButton) {
            m_pressedIndex = idx;
            m_dragCandidate = false;
            return true;
        }
        return false;
    }

    bool handleWindowPointerRelease(const QPointF& winPos, Qt::MouseButton button) override {
        if (!m_container) return false;
        const QPointF local = m_container->mapFromScene(winPos);
        const double ptrMain = mainCoord(local);
        if (button == Qt::LeftButton) {
            m_leftButtonDown = false;
            m_dragCandidate = false;
            if (m_dragging) {
                m_pressedIndex = -1;
                endDrag(true);
                return true;
            }
            if (m_pressedIndex >= 0) {
                const int pressed = m_pressedIndex;
                m_pressedIndex = -1;
                const int rel = hitTestSlot(m_slotGeoms, ptrMain);
                layoutSlots();
                if (!m_justDragged && rel == pressed && rel >= 0 && rel < m_slots.size()
                    && m_slots[rel].kind != SlotKind::Separator) {
                    activateSlot(rel);
                }
                return true;
            }
        } else if (button == Qt::RightButton && m_pressedIndex >= 0) {
            const int pressed = m_pressedIndex;
            m_pressedIndex = -1;
            const int rel = hitTestSlot(m_slotGeoms, ptrMain);
            if (rel == pressed && rel >= 0 && rel < m_slots.size() && m_slots[rel].kind != SlotKind::Separator) {
                openContextMenuForSlot(rel);
            }
            return true;
        }
        return false;
    }

    void handleWindowDragMove(QDragMoveEvent* ev) override {
        if (!ev || !m_container) return;
        m_dragEndTimer->stop();

        const QMimeData* mime = ev->mimeData();
        bool hasLocalFiles = false;
        if (mime && mime->hasUrls()) {
            for (const QUrl& u : mime->urls()) {
                if (u.isLocalFile() && !u.toLocalFile().isEmpty()) {
                    hasLocalFiles = true;
                    break;
                }
            }
        }
        const bool wasExt = m_externalDragActive;
        m_externalDragActive = true;
        m_externalDragHasLocalFiles = hasLocalFiles;
        if (!wasExt && m_cb.onKeepVisibleChanged) m_cb.onKeepVisibleChanged();

        ev->setDropAction(Qt::CopyAction);
        ev->accept();

        handleWindowPointerMove(ev->position());
        const double localMain = mainCoord(m_container->mapFromScene(ev->position()));
        const int idx = hitTestSlot(m_slotGeoms, localMain);
        const bool springable = (idx >= 0 && idx < m_slots.size())
            && (m_slots[idx].kind == SlotKind::App || m_slots[idx].kind == SlotKind::Folder);
        const QString nextKey = springable ? m_slots[idx].key : QString();
        if (idx != m_springIndex || nextKey != m_springKey) {
            m_springTimer->stop();
            m_springIndex = springable ? idx : -1;
            m_springKey = nextKey;
            if (springable) m_springTimer->start();
        }
    }

    void handleWindowDragLeave(QDragLeaveEvent* ev) override {
        m_springTimer->stop();
        m_springIndex = -1;
        m_springKey.clear();
        m_dragEndTimer->start();
        if (ev) ev->accept();
    }

    void handleWindowDrop(QDropEvent* ev) override {
        m_springTimer->stop();
        m_dragEndTimer->stop();
        m_springIndex = -1;
        m_springKey.clear();

        if (!ev || !m_container) return;
        const QMimeData* mime = ev->mimeData();
        const QList<QUrl> urls = (mime && mime->hasUrls()) ? mime->urls() : QList<QUrl>{};
        if (urls.isEmpty()) {
            ev->ignore();
            m_dragEndTimer->start();
            return;
        }

        const double localMain = mainCoord(m_container->mapFromScene(ev->position()));
        const int idx = hitTestSlot(m_slotGeoms, localMain);
        bool handled = false;
        if (idx >= 0 && idx < m_slots.size()) {
            const DockSlot& slot = m_slots[idx];
            if (slot.kind == SlotKind::App && slot.appIndex >= 0 && slot.appIndex < m_model.entries().size()) {
                const DockEntry entry = m_model.entries()[slot.appIndex];
                startSlotBounce(slot.key, entry.running);
                openDroppedUrlsOnApp(entry, urls);
                handled = true;
            } else if (slot.kind == SlotKind::Trash) {
                QStringList localPaths;
                localPaths.reserve(urls.size());
                for (const QUrl& u : urls) {
                    if (u.isLocalFile()) {
                        const QString p = QDir::cleanPath(u.toLocalFile());
                        if (!p.isEmpty()) localPaths.push_back(p);
                    }
                }
                if (!localPaths.isEmpty() && m_ctx.actions && m_ctx.actions->movePathsToTrash(localPaths)) {
                    startSlotBounce(slot.key, true);
                    rebuildSlots();
                    applyAnimatedFrame();
                    handled = true;
                }
            } else if (slot.kind == SlotKind::Folder || slot.kind == SlotKind::Separator) {
                handled = pinDroppedUrls(urls);
                if (!handled && slot.kind == SlotKind::Folder && m_ctx.actions && !slot.path.isEmpty()) {
                    startSlotBounce(slot.key, true);
                    m_ctx.actions->openPath(slot.path);
                    handled = true;
                }
            }
        } else {
            handled = pinDroppedUrls(urls);
        }

        if (handled) {
            ev->setDropAction(Qt::CopyAction);
            ev->accept();
        } else {
            ev->ignore();
        }
        m_dragEndTimer->start();
    }

    void handleWindowUngrab() override {
        m_leftButtonDown = false;
        m_dragCandidate = false;
        m_pressedIndex = -1;
        cancelDrag();
    }

    void handleWindowDprChanged() override {
        refreshUnresolvedIcons(true);
        layoutSlots();
    }

    void handleSurfaceCreated() override { scheduleMinimizeRectReport(); }
    void handleSurfaceAboutToDestroy() override { clearAllMinimizeRects(); }

    void onHostVisibilityChanged(bool visible) override {
        if (!visible) {
            cancelDrag();
            if (m_contextMenu && m_contextMenu->isOpen()) m_contextMenu->closeOverlay();
            m_springTimer->stop();
            m_dragEndTimer->stop();
            m_externalDragActive = false;
            m_externalDragHasLocalFiles = false;
            m_pointerInside = false;
            m_animating = false;
            m_hoverBlend.snap(0.0);
            m_hoverLabelOpacity.snap(0.0);
            m_hoveredIndex = -1;
            m_pressedIndex = -1;
            m_leftButtonDown = false;
            m_dragCandidate = false;
            m_bounces.clear();
            m_slides.clear();
            hideHoverTooltip();
            clearAllMinimizeRects();
        } else {
            scheduleMinimizeRectReport();
            if (m_animating && m_cb.onRequestAnimationFrame) m_cb.onRequestAnimationFrame();
        }
    }

    bool onHostStepFrame() override {
        if (!m_animating) return false;
        const qreal dt = std::clamp(
            static_cast<qreal>(m_animClock.isValid() ? m_animClock.nsecsElapsed() : 16'666'667LL) * 1e-9,
            0.001, 0.050);
        m_animClock.restart();
        const bool rm = policy::isReduceMotion(m_ctx);

        bool moving = m_hoverBlend.step(dt, rm);
        if (m_hoverBlend.value <= 0.0005) {
            m_hoverX.snap(m_hoverX.target);
        } else {
            moving = m_hoverX.step(dt, rm) || moving;
        }
        moving = m_hoverLabelOpacity.step(dt, rm) || moving;
        if (stepSlides(dt, rm)) moving = true;
        if (stepBounces()) moving = true;

        applyAnimatedFrame();
        if (!moving && !m_dragging) m_animating = false;
        return m_animating;
    }

private:
    enum class SlotKind : std::uint8_t { App, Separator, Folder, Apps, Trash, Plugin };
    struct DockSlot {
        SlotKind kind = SlotKind::App;
        int appIndex = -1;
        QString key, label, iconName, path, pluginId, badgeText;
        bool running = false;
        bool pinned = false;
    };

    struct SlotBounce {
        motion::BounceTrack track;
        qreal liftPx = 0.0;
    };

    struct SlotSlide {
        motion::SmoothScalar shiftSign{0.0, 0.0, 18.0, 0.002};
        motion::SmoothScalar dropOffset{0.0, 0.0, 22.0, 0.5};
    };

    struct SlotVisual {
        lerp::kit::ImageItem* iconItem = nullptr;
        QPointer<QQuickItem> customItem;
        QString customPluginId;
        FlexItem* indicatorDot = nullptr;
        FlexItem* separatorLine = nullptr;
        QString iconKey;
        int renderedPhysPx = 0;
        bool resolvedFromIconCache = false;

        void clearCustomItem() {
            if (auto* it = customItem.data()) {
                it->setVisible(false);
                it->setParentItem(nullptr);
                delete it;
            }
            customItem = nullptr;
            customPluginId.clear();
        }

        ~SlotVisual() {
            clearCustomItem();
            delete iconItem;
            delete indicatorDot;
            delete separatorLine;
        }
    };

    [[nodiscard]] bool isVertical() const noexcept { return isVerticalEdge(m_host.edge); }
    [[nodiscard]] double mainCoord(const QPointF& p) const noexcept { return isVertical() ? p.y() : p.x(); }
    [[nodiscard]] double mainBoundsLen() const noexcept { return isVertical() ? m_bounds.height() : m_bounds.width(); }

    [[nodiscard]] qreal displayDpr() const {
        if (auto* w = m_container ? m_container->window() : nullptr) {
            return std::max<qreal>(1.0, w->effectiveDevicePixelRatio());
        }
        if (auto* scr = m_host.screen.data()) return std::max<qreal>(1.0, scr->devicePixelRatio());
        return 1.0;
    }

    [[nodiscard]] double effectiveMag() const noexcept {
        return (m_magnificationEnabled && !policy::isReduceMotion(m_ctx))
            ? std::clamp(m_configuredMag, 1.0, 2.5)
            : 1.0;
    }

    [[nodiscard]] bool glassBlurActive() const {
        if (!policy::isGlassEnabled(m_ctx)) return false;
        return m_ctx.settings ? m_ctx.settings->glass().blurEnabled.get() : true;
    }

    [[nodiscard]] double computeRestWidth(double iconSize) const noexcept {
        const int total = m_iconSlotCount + m_sepSlotCount;
        return total <= 0 ? 0.0
            : (m_iconSlotCount * iconSize + m_sepSlotCount * kSepWidth
               + std::max(0, total - 1) * static_cast<double>(m_configuredSpacing));
    }

    [[nodiscard]] double effectiveIconSizeForWidth() const noexcept {
        const double base = static_cast<double>(m_configuredIconSize);
        const QScreen* scr = m_host.screen.data();
        const double scrMain = scr ? static_cast<double>(isVertical() ? scr->size().height() : scr->size().width()) : 1920.0;
        if (m_iconSlotCount <= 0 || scrMain <= 0.0) return base;
        const double fixedW = m_sepSlotCount * kSepWidth
            + std::max(0, m_iconSlotCount + m_sepSlotCount - 1) * static_cast<double>(m_configuredSpacing);
        const double avail = scrMain - 64.0 - fixedW;
        return avail <= 0.0 ? std::min(base, kMinIconSize)
            : std::clamp(std::floor(avail / m_iconSlotCount), kMinIconSize, base);
    }

    [[nodiscard]] int computeTargetIconPhysPx() const {
        const qreal dpr = displayDpr();
        const int restPhys = std::max(2, static_cast<int>(std::lround(m_configuredIconSize * 0.99 * dpr / 2.0)) * 2);
        const int magPhys = std::max(restPhys, static_cast<int>(std::lround(restPhys * effectiveMag() / 2.0)) * 2);
        return std::clamp(((magPhys + 15) / 16) * 16, 64, 256);
    }

    [[nodiscard]] bool isContextMenuOpen() const noexcept {
        return m_contextMenu && m_contextMenu->isOpen();
    }

    [[nodiscard]] bool hasPendingAnimation() const noexcept {
        return std::abs(m_hoverBlend.target - m_hoverBlend.value) >= m_hoverBlend.epsilon
            || std::abs(m_hoverX.target - m_hoverX.value) >= m_hoverX.epsilon
            || std::abs(m_hoverLabelOpacity.target - m_hoverLabelOpacity.value) >= m_hoverLabelOpacity.epsilon
            || !m_bounces.isEmpty()
            || !m_slides.isEmpty()
            || m_dragging;
    }

    void startAnimation() {
        if (!m_animating) {
            m_animating = true;
            m_animClock.start();
        }
        if (m_cb.onRequestAnimationFrame) m_cb.onRequestAnimationFrame();
    }

    void applyAnimatedFrame() {
        const double prevExt = m_currentMainExtent;
        const QRect prevExtra = m_extraInputRect;
        recomputeGeometries();
        if (std::abs(m_currentMainExtent - prevExt) > 0.25) {
            if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
        } else {
            layoutSlots();
            if (m_extraInputRect != prevExtra && m_cb.onGeometryChanged) {
                m_cb.onGeometryChanged();
            }
        }
    }

    void buildHoverTooltip() {
        m_hoverTooltipWindow = std::make_unique<ShellLayerWindow>();
        m_hoverTooltipWindow->setColor(QColor(Qt::transparent));
        m_hoverPill = new FlexItem(FlexDirection::Row, m_hoverTooltipWindow->contentItem());
        m_hoverPill->setZ(1.0);
        m_hoverPill->setAlign(FlexAlign::Center);
        m_hoverPill->setJustify(FlexJustify::Center);
        m_hoverPill->setVisible(false);
        m_hoverGlass.attach(m_hoverPill, QRectF(), 0.0, QStringLiteral("liquid"));
        m_hoverLabel = new Label(m_hoverPill);
        m_hoverLabel->setFontSize(Tokens::Type::BodySm);
        m_hoverLabel->setFontWeight(QFont::Medium);
        m_hoverLabel->setTextAlign(TextAlign::Center);
        m_hoverLabel->setElide(TextElide::Right);
        m_hoverLabel->setMaxLines(1);
        m_hoverLabel->setZ(2.0);
        m_hoverPill->addChild(m_hoverLabel, 0.0);
        configureHoverTooltipSurface();
    }

    void configureHoverTooltipSurface() {
        if (!m_hoverTooltipWindow) return;
        const bool vert = isVertical();
        const int tipCross = m_configuredIconSize + static_cast<int>(kTopPad + kBottomPad) + crossOverflowPx() + 44;
        const int tipThick = vert ? (tipCross + static_cast<int>(kHoverMaxWidth) + 24) : tipCross;
        LayerSurfaceConfig tipCfg;
        applyEdgeStripLayer(tipCfg, m_host.edge, tipThick, 0, m_host.screenName, u"lerp-dock-tooltip"_s);
        tipCfg.layer = LayerSurfaceConfig::Layer::Overlay;
        if (auto* scr = m_host.screen.data()) m_hoverTooltipWindow->setScreen(scr);
        m_hoverTooltipWindow->setLayerConfig(tipCfg);
        m_hoverTooltipWindow->setInputMaskRegion(QRegion());
    }

    void hideHoverTooltip() {
        m_hoverGlass.deactivate();
        if (auto* fb = m_hoverGlass.fallbackBg()) fb->setVisible(false);
        if (m_hoverPill) m_hoverPill->setVisible(false);
        if (m_hoverTooltipWindow && m_hoverTooltipWindow->isVisible()) {
            m_hoverTooltipWindow->hideAndTrim();
        }
    }

    void refreshBehaviorSettings() {
        const int prevPhys = computeTargetIconPhysPx();
        const int prevOv = crossOverflowPx();
        const bool prevTrash = m_showTrash;
        const QStringList prevFolders = m_pinnedFolders;

        if (auto* s = m_ctx.settings) {
            const auto& d = s->dock();
            m_magnificationEnabled = d.magnificationEnabled.get();
            m_configuredMag = std::clamp(d.magnification.get(), 1.0, 2.5);
            m_showIndicators = d.showIndicators.get();
            m_showLabels = d.showLabels.get();
            m_showTrash = d.showTrash.get();
            m_bounceOnLaunch = d.bounceOnLaunch.get();
            m_pinnedFolders.clear();
            for (const QString& raw : d.pinnedFolders.get()) {
                if (const QString p = raw.trimmed(); !p.isEmpty()) m_pinnedFolders.push_back(p);
            }
        }
        if (policy::isReduceMotion(m_ctx) || !m_bounceOnLaunch) m_bounces.clear();
        if (prevTrash != m_showTrash || prevFolders != m_pinnedFolders) rebuildSlots();
        if (computeTargetIconPhysPx() != prevPhys) refreshUnresolvedIcons(true);
        if (crossOverflowPx() != prevOv) {
            configureHoverTooltipSurface();
            if (m_cb.onOverflowChanged) m_cb.onOverflowChanged();
        }
        applyAnimatedFrame();
        scheduleMinimizeRectReport();
    }

    void connectSignals() {
        connect(&m_model, &DockModel::entriesChanged, this, [this]() {
            rebuildSlots();
            applyAnimatedFrame();
            scheduleMinimizeRectReport();
        });
        connect(m_fsWatcher, &QFileSystemWatcher::directoryChanged, this, [this]() {
            rebuildSlots();
            applyAnimatedFrame();
        });
        if (m_ctx.hypr) {
            connect(m_ctx.hypr, &HyprClient::windowsChanged, this, [this]() {
                m_model.setOpenWindows(m_ctx.hypr->windows());
                scheduleMinimizeRectReport();
            });
            connect(m_ctx.hypr, &HyprClient::monitorsChanged, this, [this]() {
                scheduleMinimizeRectReport();
            });
        }
        if (m_ctx.toplevels) {
            connect(m_ctx.toplevels, &ForeignToplevelClient::toplevelsChanged,
                    this, &DockAppsModule::scheduleMinimizeRectReport);
        }
        if (m_ctx.iconCache) {
            connect(m_ctx.iconCache, &IconCache::revisionChanged, this, [this]() {
                refreshUnresolvedIcons(false);
            });
            connect(m_ctx.iconCache, &IconCache::themeChanged, this, [this]() {
                refreshUnresolvedIcons(true);
            });
        }
        if (m_ctx.apps) {
            connect(m_ctx.apps, &AppCatalog::appsChanged, this, &DockAppsModule::syncPinnedAppsFromDisk);
            connect(m_ctx.apps, &AppCatalog::pinnedIdsChanged, this, &DockAppsModule::syncPinnedAppsFromDisk);
        }
        if (m_ctx.settings) {
            auto& d = m_ctx.settings->dock();
            auto obs = [this]() { refreshBehaviorSettings(); };
            d.magnificationEnabled.observe(this, obs);
            d.magnification.observe(this, obs);
            d.showIndicators.observe(this, obs);
            d.showLabels.observe(this, obs);
            d.showTrash.observe(this, obs);
            d.bounceOnLaunch.observe(this, obs);
            d.pinnedFolders.observe(this, obs);
            m_ctx.settings->bar().reduceMotion.observe(this, obs);
        }
        if (m_ctx.plugins) {
            connect(m_ctx.plugins, &plugin::PluginHost::pluginAboutToUnload, this, [this](const QString& pluginId) {
                for (auto& vis : m_slotVisuals) {
                    if (vis && vis->customPluginId == pluginId) vis->clearCustomItem();
                }
                rebuildSlots();
                applyAnimatedFrame();
                scheduleMinimizeRectReport();
            });
            connect(m_ctx.plugins, &plugin::PluginHost::dockItemsChanged, this, [this]() {
                rebuildSlots();
                applyAnimatedFrame();
                scheduleMinimizeRectReport();
            });
        }
    }

    void watchDockPaths() {
        if (!m_fsWatcher) return;
        const QString trashDir = trashFilesDirPath();
        if (!m_fsWatcher->files().isEmpty()) m_fsWatcher->removePaths(m_fsWatcher->files());
        if (!m_fsWatcher->directories().isEmpty()) m_fsWatcher->removePaths(m_fsWatcher->directories());
        if (QDir(trashDir).exists()) m_fsWatcher->addPath(trashDir);
        else if (const QString tr = QFileInfo(trashDir).absolutePath(); QDir(tr).exists()) m_fsWatcher->addPath(tr);
    }

    void applyPinnedOrder(const QStringList& order) {
        m_rawPinnedOrder = order;
        m_appsPinnedPos = -1;
        QStringList appIds;
        std::unordered_set<QString> seen;
        int pinnedIdx = 0;
        for (const QString& raw : order) {
            const QString trimmed = raw.trimmed();
            if (trimmed.isEmpty()) continue;
            const QString norm = normalizeAppId(trimmed);
            if (norm == kDockAppsPinToken) {
                if (m_appsPinnedPos < 0) {
                    m_appsPinnedPos = pinnedIdx++;
                }
                continue;
            }
            if (const InstalledApp* info = m_ctx.apps ? m_ctx.apps->findById(trimmed) : nullptr) {
                const QString ck = normalizeAppId(info->id);
                if (!ck.isEmpty() && seen.insert(ck).second) {
                    appIds.push_back(info->id);
                    ++pinnedIdx;
                }
            }
        }
        const QStringList prevIds = m_model.pinnedIds();
        m_model.setPinnedIds(appIds);
        if (prevIds == appIds) {
            rebuildSlots();
            applyAnimatedFrame();
            scheduleMinimizeRectReport();
        }
    }

    void persistPinnedOrder(const QStringList& order) {
        QStringList canonical;
        canonical.reserve(order.size());
        std::unordered_set<QString> seen;
        for (const QString& raw : order) {
            const QString trimmed = raw.trimmed();
            if (trimmed.isEmpty()) continue;
            const QString norm = normalizeAppId(trimmed);
            if (norm == kDockAppsPinToken) {
                if (seen.insert(norm).second) canonical.push_back(QString(kDockAppsPinToken));
                continue;
            }
            if (const InstalledApp* info = m_ctx.apps ? m_ctx.apps->findById(trimmed) : nullptr) {
                const QString ck = normalizeAppId(info->id);
                if (!ck.isEmpty() && seen.insert(ck).second) canonical.push_back(info->id);
                continue;
            }
            if (!norm.isEmpty() && seen.insert(norm).second) canonical.push_back(trimmed);
        }
        if (m_ctx.apps && !m_ctx.apps->setPinnedIds(canonical)) return;
        applyPinnedOrder(canonical);
    }

    void syncPinnedAppsFromDisk() {
        watchDockPaths();
        const QStringList rawPins = m_ctx.apps ? m_ctx.apps->pinnedIds() : QStringList{};
        const AppLookup pinnedLookup = [this](const QString& appId) -> std::optional<AppMetadata> {
            if (const InstalledApp* info = m_ctx.apps ? m_ctx.apps->findById(appId) : nullptr) {
                return AppCatalog::toAppMetadata(*info);
            }
            return std::nullopt;
        };
        QStringList order = resolveInstalledPinnedIds(rawPins, pinnedLookup);
        if (order.isEmpty() && m_ctx.apps && !m_ctx.apps->hasPersistedPins()) {
            QStringList defaults;
            defaults.reserve(static_cast<qsizetype>(kDefaultDockPinnedIds.size()));
            for (const QLatin1StringView appId : kDefaultDockPinnedIds) defaults.push_back(QString(appId));
            order = resolveInstalledPinnedIds(defaults, pinnedLookup);
        }
        applyPinnedOrder(order);
        m_model.refreshMetadata();
    }

    void rebuildSlots() {
        m_slots.clear();
        const auto& entries = m_model.entries();
        m_slots.reserve(entries.size() + m_pinnedFolders.size() + 4);
        bool appsPlaced = false;
        int pinnedInserted = 0;
        auto pushAppsSlot = [&](bool pinned) {
            m_slots.push_back({SlotKind::Apps, -1, QStringLiteral("special:apps"), QStringLiteral("Apps"),
                               QStringLiteral("view-app-grid"), {}, {}, {}, false, pinned});
        };
        for (int i = 0; i < entries.size(); ++i) {
            const DockEntry& e = entries[i];
            if (e.pinned && !appsPlaced && m_appsPinnedPos >= 0 && pinnedInserted == m_appsPinnedPos) {
                pushAppsSlot(true);
                appsPlaced = true;
                ++pinnedInserted;
            }
            if (!e.pinned && !appsPlaced && m_appsPinnedPos >= 0) {
                pushAppsSlot(true);
                appsPlaced = true;
            }
            m_slots.push_back({SlotKind::App, i, QStringLiteral("app:") + e.appId,
                               !e.title.isEmpty() ? e.title : e.appId, e.iconName, {}, {}, {}, e.running, e.pinned});
            if (e.pinned) ++pinnedInserted;
        }
        if (!appsPlaced && m_appsPinnedPos >= 0) {
            pushAppsSlot(true);
            appsPlaced = true;
        }
        QStringList validFolders;
        for (const QString& p : m_pinnedFolders) {
            if (QFileInfo::exists(p)) validFolders.push_back(p);
        }
        if (!m_slots.isEmpty()) {
            m_slots.push_back({SlotKind::Separator, -1, QStringLiteral("sep:tail"), {}, {}, {}, {}, {}, false, false});
        }
        for (const QString& p : validFolders) {
            const QString name = QFileInfo(p).fileName();
            m_slots.push_back({SlotKind::Folder, -1, QStringLiteral("folder:") + p, name.isEmpty() ? p : name,
                               QStringLiteral("folder"), p, {}, {}, false, true});
        }
        if (!appsPlaced) pushAppsSlot(false);
        if (m_showTrash) {
            m_slots.push_back({SlotKind::Trash, -1, QStringLiteral("special:trash"), QStringLiteral("Trash"),
                               isTrashFull() ? QStringLiteral("user-trash-full") : QStringLiteral("user-trash"),
                               {}, {}, {}, false, true});
        }
        if (m_ctx.plugins) {
            struct PluginDockSpec { QString id; QString fallbackName; };
            QVector<PluginDockSpec> specs;
            for (const plugin::PluginDescriptor* desc : m_ctx.plugins->dockItems()) {
                if (!desc || !desc->enabled) continue;
                specs.push_back({desc->id, desc->manifest.name.trimmed()});
            }
            QVector<DockSlot> pluginSlots;
            for (const PluginDockSpec& spec : specs) {
                const plugin::DockItemState st = m_ctx.plugins->dockItemState(spec.id);
                if (!st.visible) continue;
                QString label = st.label.trimmed();
                if (label.isEmpty()) label = spec.fallbackName.isEmpty() ? spec.id : spec.fallbackName;
                DockSlot ps;
                ps.kind = SlotKind::Plugin;
                ps.key = QStringLiteral("plugin:") + spec.id;
                ps.pluginId = spec.id;
                ps.label = label;
                ps.iconName = st.icon.trimmed();
                ps.badgeText = st.badgeText.trimmed();
                ps.running = st.running || st.active;
                ps.pinned = true;
                pluginSlots.push_back(std::move(ps));
            }
            if (!pluginSlots.isEmpty()) {
                if (!m_slots.isEmpty()) {
                    m_slots.push_back({SlotKind::Separator, -1, QStringLiteral("sep:plugins"), {}, {}, {}, {}, {}, false, false});
                }
                for (DockSlot& ps : pluginSlots) m_slots.push_back(std::move(ps));
            }
        }

        m_iconSlotCount = 0;
        m_sepSlotCount = 0;
        std::unordered_set<QString> presentKeys;
        presentKeys.reserve(static_cast<std::size_t>(m_slots.size()));
        for (const DockSlot& s : m_slots) {
            (s.kind == SlotKind::Separator ? m_sepSlotCount : m_iconSlotCount)++;
            presentKeys.insert(s.key);
        }
        for (auto it = m_bounces.begin(); it != m_bounces.end();) {
            if (!presentKeys.contains(it.key())) it = m_bounces.erase(it);
            else ++it;
        }
        for (auto it = m_slides.begin(); it != m_slides.end();) {
            if (!presentKeys.contains(it.key())) it = m_slides.erase(it);
            else ++it;
        }
        if (m_dragging && !presentKeys.contains(m_dragKey)) {
            m_dragging = false;
            m_dragIndex = -1;
            m_dragTarget = -1;
            m_dragKey.clear();
            m_dragTail = false;
        }
        if (m_hoveredIndex >= m_slots.size()
            || (m_hoveredIndex >= 0 && m_slots[m_hoveredIndex].kind == SlotKind::Separator)) {
            m_hoveredIndex = -1;
            m_hoverLabelOpacity.target = 0.0;
        }
        if (m_pressedIndex >= m_slots.size()) m_pressedIndex = -1;

        const int count = static_cast<int>(m_slots.size());
        const int targetPhysPx = computeTargetIconPhysPx();
        while (static_cast<int>(m_slotVisuals.size()) > count) m_slotVisuals.pop_back();
        while (static_cast<int>(m_slotVisuals.size()) < count) {
            auto v = std::make_unique<SlotVisual>();
            v->iconItem = new lerp::kit::ImageItem(m_container);
            v->iconItem->setZ(2.0);
            v->iconItem->setOnDprChanged([this]() { refreshUnresolvedIcons(true); });
            v->indicatorDot = new FlexItem(FlexDirection::Row, m_container);
            v->indicatorDot->setSize({kIndicatorDotPx, kIndicatorDotPx});
            v->indicatorDot->setCornerCurve(CornerCurve::Circular);
            v->indicatorDot->setZ(3.0);
            v->separatorLine = new FlexItem(FlexDirection::Column, m_container);
            v->separatorLine->setSize({1.0, std::round(m_effectiveIconSize * 0.85)});
            v->separatorLine->setZ(2.0);
            v->separatorLine->setVisible(false);
            m_slotVisuals.push_back(std::move(v));
        }

        syncTheme(m_pal, m_dark);
        for (int i = 0; i < count; ++i) {
            const DockSlot& slot = m_slots[i];
            SlotVisual& vis = *m_slotVisuals[static_cast<std::size_t>(i)];
            const bool isSep = (slot.kind == SlotKind::Separator);
            const bool isPlugin = (slot.kind == SlotKind::Plugin);
            if (!isPlugin && vis.customItem) vis.clearCustomItem();

            vis.separatorLine->setVisible(isSep);
            vis.indicatorDot->setVisible(!isSep && slot.running && m_showIndicators);
            if (isSep) {
                vis.iconItem->setVisible(false);
                vis.iconKey.clear();
                vis.resolvedFromIconCache = true;
                continue;
            }
            if (isPlugin) {
                if (vis.customPluginId != slot.pluginId) {
                    vis.clearCustomItem();
                    if (QQuickItem* custom = m_ctx.plugins ? m_ctx.plugins->createDockItem(slot.pluginId, m_container) : nullptr) {
                        custom->setParentItem(m_container);
                        custom->setZ(2.0);
                        custom->setVisible(true);
                        vis.customItem = custom;
                        vis.customPluginId = slot.pluginId;
                    }
                }
                if (auto* custom = vis.customItem.data()) {
                    custom->setVisible(true);
                    vis.iconItem->setVisible(false);
                    vis.iconKey.clear();
                    vis.resolvedFromIconCache = true;
                    continue;
                }
            }
            vis.iconItem->setVisible(true);
            const QString iconKey = slot.iconName + u'|' + slot.key + u'|' + slot.label + u'|' + slot.badgeText;
            if (vis.iconKey != iconKey || vis.renderedPhysPx != targetPhysPx) {
                vis.iconKey = iconKey;
                vis.resolvedFromIconCache = false;
                resolveSlotIcon(vis, slot, targetPhysPx);
            }
        }
        setIntrinsicVisible(!m_slots.isEmpty());
    }

    void resolveSlotIcon(SlotVisual& visual, const DockSlot& slot, int physPx) {
        QStringList cands;
        auto push = [&](const QString& s) { if (!s.isEmpty() && !cands.contains(s)) cands.push_back(s); };
        push(slot.iconName);
        if (slot.kind == SlotKind::App && slot.appIndex >= 0 && slot.appIndex < m_model.entries().size()) {
            const QString& appId = m_model.entries()[slot.appIndex].appId;
            push(appId);
            const QString norm = normalizeAppId(appId);
            push(norm);
            if (const qsizetype dot = norm.lastIndexOf(QLatin1Char('.')); dot > 0 && dot + 1 < norm.size()) {
                push(norm.mid(dot + 1));
            }
        } else if (slot.kind == SlotKind::Apps) {
            push(QStringLiteral("view-app-grid"));
        } else if (slot.kind == SlotKind::Trash) {
            push(QStringLiteral("user-trash"));
        }

        QImage img;
        if (!slot.iconName.isEmpty() && QDir::isAbsolutePath(slot.iconName)) {
            if (img = loadIconFile(slot.iconName, physPx); !img.isNull()) visual.resolvedFromIconCache = true;
        }
        if (img.isNull() && m_ctx.iconCache) {
            for (const QString& c : cands) {
                if (QDir::isAbsolutePath(c)) continue;
                if (const QString u = m_ctx.iconCache->url(c, physPx); !u.isEmpty()) {
                    const QString lp = QUrl(u).toLocalFile();
                    if (img = loadIconFile(lp.isEmpty() ? u : lp, physPx); !img.isNull()) {
                        visual.resolvedFromIconCache = true;
                        break;
                    }
                }
            }
        }
        if (img.isNull() && !cands.isEmpty()) img = fitSquarePremultiplied(renderThemeColorIcon(cands, physPx), physPx);
        if (img.isNull()) {
            static const QStringList kDirs{
                QDir::homePath() + QStringLiteral("/.local/share/icons"), QStringLiteral("/usr/share/pixmaps"),
                QStringLiteral("/usr/share/icons/Lerp/apps/scalable"), QStringLiteral("/usr/share/icons/Lerp/apps/64"),
            };
            for (const QString& c : cands) {
                if (!c.contains(QLatin1Char('/'))) {
                    for (const QString& d : kDirs) {
                        for (const char* ext : {".png", ".webp", ".xpm"}) {
                            if (img = loadIconFile(d + QLatin1Char('/') + c + QLatin1String(ext), physPx); !img.isNull()) break;
                        }
                        if (!img.isNull()) break;
                    }
                }
                if (!img.isNull()) break;
                if (const QIcon qi = QIcon::fromTheme(c); !qi.isNull()) {
                    if (img = fitSquarePremultiplied(qi.pixmap(physPx, physPx).toImage(), physPx); !img.isNull()) break;
                }
            }
        }
        if (img.isNull() && slot.kind == SlotKind::Plugin && !slot.iconName.isEmpty()
            && lerp::kit::SystemGlyph::isKnownKind(slot.iconName)) {
            img = renderGlyphDockTile(slot.iconName, physPx);
        }
        if (img.isNull()) img = renderMonogramFallback(slot.label, physPx);
        img = normalizeDockIconSquare(img, physPx);
        if (slot.kind == SlotKind::Plugin && !slot.badgeText.isEmpty()) {
            img = overlayDockBadge(std::move(img), slot.badgeText);
        }
        visual.renderedPhysPx = physPx;
        if (visual.iconItem) visual.iconItem->setImage(img, effectiveMag() > 1.85);
    }

    void refreshUnresolvedIcons(bool forceAll) {
        const int n = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(m_slots.size()), m_slotVisuals.size()));
        const int px = computeTargetIconPhysPx();
        for (int i = 0; i < n; ++i) {
            if (m_slots[i].kind == SlotKind::Separator) continue;
            SlotVisual& vis = *m_slotVisuals[static_cast<std::size_t>(i)];
            if (vis.customItem) continue;
            if (forceAll || !vis.resolvedFromIconCache || vis.renderedPhysPx != px) {
                if (forceAll) vis.resolvedFromIconCache = false;
                resolveSlotIcon(vis, m_slots[i], px);
            }
        }
    }

    void recomputeGeometries() {
        const int count = static_cast<int>(m_slots.size());
        if (count <= 0) {
            m_slotGeoms.clear();
            m_currentMainExtent = 0.0;
            return;
        }
        m_effectiveIconSize = effectiveIconSizeForWidth();
        const double maxMag = effectiveMag();
        const double spacing = static_cast<double>(m_configuredSpacing);
        const double blendedMag = maxMag > 1.0 ? (1.0 + (maxMag - 1.0) * m_hoverBlend.value) : 1.0;
        const bool hoveringNow = maxMag > 1.0 && m_hoverBlend.value > 0.0005;
        const double magRadius = (m_effectiveIconSize + spacing) * kMagRangeFactor;

        m_slotGeoms.resize(count);
        double restCur = 0.0;
        double magCur = 0.0;
        for (int i = 0; i < count; ++i) {
            const DockSlot& slot = m_slots[i];
            const bool isSep = (slot.kind == SlotKind::Separator);
            const double baseW = isSep ? kSepWidth : m_effectiveIconSize;
            double scale = 1.0;
            if (!isSep && hoveringNow && blendedMag > 1.0 && magRadius > 0.0) {
                if (m_dragging && i == m_dragIndex) {
                    scale = blendedMag;
                } else {
                    double c0 = restCur + baseW * 0.5;
                    if (m_dragging) {
                        if (const auto sit = m_slides.constFind(slot.key); sit != m_slides.constEnd()) {
                            c0 += sit->shiftSign.value * (m_effectiveIconSize + spacing);
                        }
                    }
                    const double dist = std::abs(m_hoverX.value - c0);
                    if (dist < magRadius) {
                        scale = 1.0 + (blendedMag - 1.0) * 0.5 * (1.0 + std::cos(std::numbers::pi * dist / magRadius));
                    }
                }
            }
            const double slotW = baseW * scale;
            const double gap = (i + 1 < count) ? spacing : 0.0;
            m_slotGeoms[i] = {magCur + slotW * 0.5, slotW, scale, 0.5 * (slotW - baseW)};
            restCur += baseW + gap;
            magCur += slotW + gap;
        }
        m_currentMainExtent = magCur;
    }

    void layoutSlots() {
        const int count = static_cast<int>(m_slots.size());
        if (count <= 0 || m_bounds.width() <= 0.0 || m_bounds.height() <= 0.0) {
            m_extraInputRect = {};
            hideHoverTooltip();
            return;
        }

        const bool vert = isVertical();
        const qreal dpr = displayDpr();
        const int restPhysPx = std::max(2, static_cast<int>(std::lround(m_effectiveIconSize * 0.99 * dpr / 2.0)) * 2);
        const double restLogicalPx = static_cast<double>(restPhysPx) / dpr;
        const bool atRest = (m_hoverBlend.value <= 0.01);
        const double spacing = static_cast<double>(m_configuredSpacing);
        const double sepLen = std::round(m_effectiveIconSize * 0.85);
        const double sepCross = std::round(kTopPad + (m_effectiveIconSize - sepLen) * 0.5);

        double dragShiftW = 0.0;
        if (m_dragging && m_dragIndex >= 0 && m_dragIndex < m_slotGeoms.size()) {
            const double draggedBase = atRest ? restLogicalPx : std::max(1.0, restLogicalPx * m_slotGeoms[m_dragIndex].scale);
            dragShiftW = draggedBase + spacing;
        }

        double minX = 0.0, minY = 0.0, maxX = m_bounds.width(), maxY = m_bounds.height();
        double hoveredIconOuterScene = 0.0;
        double hoveredCenterMainScene = 0.0;

        const int visCount = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(count), m_slotVisuals.size()));
        for (int i = 0; i < visCount && i < m_slotGeoms.size(); ++i) {
            const SlotGeometry& g = m_slotGeoms[i];
            SlotVisual& vis = *m_slotVisuals[static_cast<std::size_t>(i)];
            const DockSlot& slot = m_slots[i];
            const bool isDragged = m_dragging && (i == m_dragIndex);
            double slideD = 0.0;
            bool dropFrontActive = false;
            if (const auto sit = m_slides.constFind(slot.key); sit != m_slides.constEnd()) {
                if (!isDragged) slideD = sit->shiftSign.value * dragShiftW + sit->dropOffset.value;
                dropFrontActive = (slot.key == m_dropFrontKey) && std::abs(sit->dropOffset.value) > sit->dropOffset.epsilon;
            }
            const double dMain = isDragged
                ? ((m_dragPointerMain - m_dragGrabOffset) - g.centerX)
                : slideD;
            const double cMain = g.centerX + dMain;
            if (slot.kind == SlotKind::Separator) {
                if (vert) {
                    vis.separatorLine->setPosition({sepCross, snapPx(cMain, dpr)});
                    vis.separatorLine->setSize({sepLen, 1.0});
                } else {
                    vis.separatorLine->setPosition({snapPx(cMain, dpr), sepCross});
                    vis.separatorLine->setSize({1.0, sepLen});
                }
                continue;
            }
            const bool pressed = !m_dragging && m_leftButtonDown && (i == m_pressedIndex);
            const double baseDraw = atRest ? restLogicalPx : std::max(1.0, restLogicalPx * g.scale);
            const double drawSize = pressed ? (baseDraw * kPressedScale) : baseDraw;
            const double pressInset = pressed ? (baseDraw - drawSize) * 0.5 : 0.0;
            double bounceLift = 0.0;
            if (const auto it = m_bounces.constFind(slot.key); it != m_bounces.constEnd()) {
                bounceLift = it->liftPx;
            }

            double drawX = 0.0, drawY = 0.0, indX = 0.0, indY = 0.0;
            if (m_host.edge == PanelEdge::Bottom) {
                const double baseEdge = kTopPad + m_effectiveIconSize;
                drawX = cMain - drawSize * 0.5;
                drawY = baseEdge - drawSize - pressInset - bounceLift;
                indX = cMain - kIndicatorDotPx * 0.5;
                indY = baseEdge + 3.0;
            } else if (m_host.edge == PanelEdge::Top) {
                const double baseEdge = kBottomPad;
                drawX = cMain - drawSize * 0.5;
                drawY = baseEdge + pressInset + bounceLift;
                indX = cMain - kIndicatorDotPx * 0.5;
                indY = 3.0;
            } else if (m_host.edge == PanelEdge::Left) {
                const double baseEdge = kBottomPad;
                drawX = baseEdge + pressInset + bounceLift;
                drawY = cMain - drawSize * 0.5;
                indX = 3.0;
                indY = cMain - kIndicatorDotPx * 0.5;
            } else {
                const double baseEdge = kTopPad + m_effectiveIconSize;
                drawX = baseEdge - drawSize - pressInset - bounceLift;
                drawY = cMain - drawSize * 0.5;
                indX = baseEdge + 3.0;
                indY = cMain - kIndicatorDotPx * 0.5;
            }

            if (atRest && !pressed && !isDragged && std::abs(dMain) <= 0.0005 && bounceLift <= 0.0005) {
                drawX = snapPx(drawX, dpr);
                drawY = snapPx(drawY, dpr);
            }

            minX = std::min(minX, drawX);
            minY = std::min(minY, drawY);
            maxX = std::max(maxX, drawX + drawSize);
            maxY = std::max(maxY, drawY + drawSize);

            if (i == m_hoveredIndex) {
                const QPointF scPos = m_container->mapToScene(QPointF(drawX, drawY));
                if (m_host.edge == PanelEdge::Bottom) {
                    hoveredIconOuterScene = scPos.y();
                    hoveredCenterMainScene = scPos.x() + drawSize * 0.5;
                } else if (m_host.edge == PanelEdge::Top) {
                    hoveredIconOuterScene = scPos.y() + drawSize;
                    hoveredCenterMainScene = scPos.x() + drawSize * 0.5;
                } else if (m_host.edge == PanelEdge::Left) {
                    hoveredIconOuterScene = scPos.x() + drawSize;
                    hoveredCenterMainScene = scPos.y() + drawSize * 0.5;
                } else {
                    hoveredIconOuterScene = scPos.x();
                    hoveredCenterMainScene = scPos.y() + drawSize * 0.5;
                }
            }

            QQuickItem* targetItem = vis.customItem.data();
            if (!targetItem) targetItem = vis.iconItem;
            targetItem->setPosition({drawX, drawY});
            targetItem->setSize({drawSize, drawSize});
            targetItem->setOpacity(isDragged ? kDraggedOpacity : (pressed ? 0.85 : 1.0));
            targetItem->setZ((isDragged || dropFrontActive) ? kDragZ : 2.0);

            vis.indicatorDot->setPosition({snapPx(indX, dpr), snapPx(indY, dpr)});
            vis.indicatorDot->setSize({kIndicatorDotPx, kIndicatorDotPx});
            vis.indicatorDot->setVisible(slot.running && m_showIndicators);
            vis.indicatorDot->setZ((isDragged || dropFrontActive) ? (kDragZ + 1.0) : 3.0);
        }

        if (m_host.hideProgress < 0.5 && (m_hoverBlend.value > 0.005 || !m_bounces.isEmpty() || m_dragging || m_externalDragActive)) {
            const QPointF tl = m_container->mapToScene(QPointF(minX - kInputEdgeMargin, minY - kInputEdgeMargin));
            const QPointF br = m_container->mapToScene(QPointF(maxX + kInputEdgeMargin, maxY + kInputEdgeMargin));
            const QQuickWindow* win = m_container->window();
            const int winW = win ? win->width() : 1920;
            const int winH = win ? win->height() : 1080;
            const int x0 = std::clamp(static_cast<int>(std::floor(tl.x())), 0, winW);
            const int y0 = std::clamp(static_cast<int>(std::floor(tl.y())), 0, winH);
            const int x1 = std::clamp(static_cast<int>(std::ceil(br.x())), x0, winW);
            const int y1 = std::clamp(static_cast<int>(std::ceil(br.y())), y0, winH);
            m_extraInputRect = QRect(x0, y0, x1 - x0, y1 - y0);
        } else {
            m_extraInputRect = {};
        }

        updateHoverLabel(hoveredCenterMainScene, hoveredIconOuterScene);
    }

    void updateHoverLabel(qreal hoveredCenterMainScene, qreal hoveredIconOuterScene) {
        if (!m_hoverPill || !m_hoverLabel) return;
        const bool show = m_showLabels && m_pointerInside && !m_dragging && !isContextMenuOpen()
            && m_host.hideProgress < 0.25
            && m_hoveredIndex >= 0 && m_hoveredIndex < m_slots.size()
            && m_slots[m_hoveredIndex].kind != SlotKind::Separator;
        m_hoverLabelOpacity.target = show ? 1.0 : 0.0;
        if (show) {
            const DockSlot& hov = m_slots[m_hoveredIndex];
            m_lastHoverLabelText = (m_externalDragActive && m_externalDragHasLocalFiles && hov.kind == SlotKind::Trash)
                ? QStringLiteral("Move to Trash")
                : hov.label;
            m_lastHoverCenterMain = hoveredCenterMainScene;
            m_lastHoverIconOuter = hoveredIconOuterScene;
        }
        if (policy::isReduceMotion(m_ctx) || !m_showLabels || m_dragging || isContextMenuOpen()
            || m_host.hideProgress >= 0.25 || m_lastHoverLabelText.isEmpty()) {
            m_hoverLabelOpacity.snap(m_hoverLabelOpacity.target);
        }

        if (m_hoverLabelOpacity.value <= 0.005 || m_lastHoverLabelText.isEmpty()) {
            hideHoverTooltip();
            return;
        }

        const QQuickWindow* hostWin = m_container->window();
        if (!hostWin) {
            hideHoverTooltip();
            return;
        }
        const bool vert = isVertical();
        const int hostW = hostWin->width();
        const int hostH = hostWin->height();
        const int tipW = vert ? (hostW + static_cast<int>(kHoverMaxWidth) + 24) : hostW;
        const int tipH = vert ? hostH : (hostH + 44);
        if (m_hoverTooltipWindow) {
            if (m_hoverTooltipWindow->width() != tipW || m_hoverTooltipWindow->height() != tipH) {
                m_hoverTooltipWindow->resize(tipW, tipH);
            }
            if (!m_hoverTooltipWindow->isVisible()) {
                m_hoverTooltipWindow->setInputMaskRegion(QRegion());
                m_hoverTooltipWindow->show();
            }
        }

        const int measureRefW = vert ? std::max(120, tipW - hostW) : hostW;
        if (m_measuredHoverText != m_lastHoverLabelText || m_measuredHoverWinW != measureRefW) {
            m_hoverLabel->setFontSize(Tokens::Type::BodySm);
            m_hoverLabel->setFontWeight(QFont::Medium);
            m_hoverLabel->setFixedWidth(0.0);
            m_hoverLabel->setText(m_lastHoverLabelText);

            const QFontMetricsF fm(Theme::instance().uiFont(Tokens::Type::BodySm, QFont::Medium));
            const qreal textW = std::max(fm.horizontalAdvance(m_lastHoverLabelText), m_hoverLabel->implicitWidth());
            const qreal maxPillW = std::min<qreal>(
                kHoverMaxWidth,
                std::max<qreal>(kHoverMinCapWidth, static_cast<qreal>(measureRefW) - 2.0 * Tokens::Space::Md));
            m_hoverPillW = std::clamp(
                std::ceil(textW) + 2.0 * Tokens::Space::Md,
                2.0 * Tokens::Space::Md + Tokens::Space::Xs,
                maxPillW);
            m_hoverPillH = std::max<qreal>(Tokens::ControlSize::Sm, std::ceil(fm.height()) + Tokens::Space::Sm);

            m_hoverLabel->setFixedWidth(std::max<qreal>(1.0, m_hoverPillW - 2.0 * Tokens::Space::Md));
            m_hoverPill->setPadding(0.0, Tokens::Space::Md);
            m_hoverPill->setCornerCurve(CornerCurve::Circular);
            m_hoverPill->setRadius(m_hoverPillH * 0.5);
            m_hoverPill->setFixedWidth(m_hoverPillW);
            m_hoverPill->setFixedHeight(m_hoverPillH);
            m_hoverPill->setSize({m_hoverPillW, m_hoverPillH});
            m_hoverPill->relayout(true);

            m_measuredHoverText = m_lastHoverLabelText;
            m_measuredHoverWinW = measureRefW;
        }

        const qreal dpr = displayDpr();
        qreal px = 0.0, py = 0.0;
        if (m_host.edge == PanelEdge::Bottom) {
            const qreal tipOffsetY = static_cast<qreal>(tipH - hostH);
            px = std::clamp(m_lastHoverCenterMain - m_hoverPillW * 0.5,
                            Tokens::Space::Md,
                            std::max<qreal>(Tokens::Space::Md, static_cast<qreal>(tipW) - m_hoverPillW - Tokens::Space::Md));
            py = std::max<qreal>(Tokens::Space::Xs, tipOffsetY + m_lastHoverIconOuter - m_hoverPillH - Tokens::Space::Md);
        } else if (m_host.edge == PanelEdge::Top) {
            px = std::clamp(m_lastHoverCenterMain - m_hoverPillW * 0.5,
                            Tokens::Space::Md,
                            std::max<qreal>(Tokens::Space::Md, static_cast<qreal>(tipW) - m_hoverPillW - Tokens::Space::Md));
            py = std::min<qreal>(std::max<qreal>(Tokens::Space::Xs, static_cast<qreal>(tipH) - m_hoverPillH - Tokens::Space::Xs),
                                 m_lastHoverIconOuter + Tokens::Space::Md);
        } else if (m_host.edge == PanelEdge::Left) {
            px = std::min<qreal>(std::max<qreal>(Tokens::Space::Xs, static_cast<qreal>(tipW) - m_hoverPillW - Tokens::Space::Xs),
                                 m_lastHoverIconOuter + Tokens::Space::Md);
            py = std::clamp(m_lastHoverCenterMain - m_hoverPillH * 0.5,
                            Tokens::Space::Md,
                            std::max<qreal>(Tokens::Space::Md, static_cast<qreal>(tipH) - m_hoverPillH - Tokens::Space::Md));
        } else {
            const qreal tipOffsetX = static_cast<qreal>(tipW - hostW);
            px = std::max<qreal>(Tokens::Space::Xs, tipOffsetX + m_lastHoverIconOuter - m_hoverPillW - Tokens::Space::Md);
            py = std::clamp(m_lastHoverCenterMain - m_hoverPillH * 0.5,
                            Tokens::Space::Md,
                            std::max<qreal>(Tokens::Space::Md, static_cast<qreal>(tipH) - m_hoverPillH - Tokens::Space::Md));
        }
        m_hoverPill->setPosition({snapPx(px, dpr), snapPx(py, dpr)});
        m_hoverPill->setOpacity(std::clamp(m_hoverLabelOpacity.value, 0.0, 1.0));
        m_hoverPill->setVisible(true);

        const bool occluded = edge_vis::isScreenOccluded(m_ctx, m_host.screenName);
        const bool pillGlass = !occluded && m_host.hideProgress < 0.99 && glassBlurActive();
        m_hoverGlass.setGeometry(QRectF(0.0, 0.0, m_hoverPillW, m_hoverPillH), m_hoverPillH * 0.5);
        m_hoverGlass.sync(pillGlass, policy::isReduceTransparency(m_ctx), policy::palette(m_ctx));
        m_hoverPill->setBorder(ColorRole::Transparent, 0.0);
    }

    void springSlot(int index) {
        if (!m_externalDragActive || index < 0 || index >= m_slots.size()) return;
        const DockSlot& slot = m_slots[index];
        if (slot.key != m_springKey) return;
        if (slot.kind == SlotKind::Folder) {
            if (m_ctx.actions && !slot.path.isEmpty()) {
                startSlotBounce(slot.key, true);
                m_ctx.actions->openPath(slot.path);
            }
            return;
        }
        if (slot.kind != SlotKind::App || slot.appIndex < 0 || slot.appIndex >= m_model.entries().size()) return;
        const DockEntry& entry = m_model.entries()[slot.appIndex];
        if (entry.running && !entry.windowAddresses.isEmpty() && m_ctx.hypr) {
            const QString target = entry.windowAddresses.first();
            if (!target.isEmpty()) {
                startSlotBounce(slot.key, true);
                m_ctx.hypr->focusWindow(target);
                return;
            }
        }
        startSlotBounce(slot.key, false);
        launchEntry(entry);
    }

    void openDroppedUrlsOnApp(const DockEntry& entry, const QList<QUrl>& urls) {
        QStringList args;
        args.reserve(urls.size());
        for (const QUrl& u : urls) {
            if (u.isLocalFile()) {
                if (const QString p = QDir::cleanPath(u.toLocalFile()); !p.isEmpty()) args.push_back(p);
            } else if (const QString s = u.toString().trimmed(); !s.isEmpty()) {
                args.push_back(s);
            }
        }
        launchEntry(entry, args);
        if (entry.running && !entry.windowAddresses.isEmpty() && m_ctx.hypr) {
            if (const QString addr = entry.windowAddresses.first(); !addr.isEmpty()) {
                m_ctx.hypr->focusWindow(addr);
            }
        }
    }

    bool pinDroppedUrls(const QList<QUrl>& urls) {
        bool pinnedAny = false;
        QStringList nextFolders = m_pinnedFolders;
        QStringList nextPins = m_rawPinnedOrder;
        bool pinsDirty = false;
        bool foldersDirty = false;

        for (const QUrl& u : urls) {
            if (!u.isLocalFile()) continue;
            const QString path = QDir::cleanPath(u.toLocalFile());
            if (path.isEmpty()) continue;
            if (path.endsWith(QLatin1String(".desktop"), Qt::CaseInsensitive)) {
                const QString appId = QFileInfo(path).completeBaseName();
                if (const InstalledApp* info = (!appId.isEmpty() && m_ctx.apps) ? m_ctx.apps->findById(appId) : nullptr) {
                    const QString norm = normalizeAppId(info->id);
                    const bool exists = std::ranges::any_of(nextPins, [&](const QString& ex) {
                        return normalizeAppId(ex) == norm;
                    });
                    if (!exists) {
                        nextPins.push_back(info->id);
                        pinsDirty = true;
                        pinnedAny = true;
                    }
                }
                continue;
            }
            if (QFileInfo(path).isDir() && !nextFolders.contains(path)) {
                nextFolders.push_back(path);
                foldersDirty = true;
                pinnedAny = true;
            }
        }
        if (pinsDirty) persistPinnedOrder(nextPins);
        if (foldersDirty && m_ctx.settings) m_ctx.settings->dock().pinnedFolders.set(nextFolders);
        return pinnedAny;
    }

    void activateSlot(int index) {
        if (index < 0 || index >= m_slots.size()) return;
        const DockSlot& slot = m_slots[index];
        if (slot.kind == SlotKind::Separator) return;
        if (slot.kind == SlotKind::Folder) {
            if (m_ctx.actions) m_ctx.actions->openPath(slot.path);
            return;
        }
        if (slot.kind == SlotKind::Apps) {
            if (m_ctx.triggerAction) m_ctx.triggerAction(QStringLiteral("spotlight:apps"));
            return;
        }
        if (slot.kind == SlotKind::Trash) {
            if (m_ctx.actions) m_ctx.actions->openTrash();
            return;
        }
        if (slot.kind == SlotKind::Plugin) {
            startSlotBounce(slot.key, true);
            if (m_ctx.plugins) m_ctx.plugins->clickDockItem(slot.pluginId);
            return;
        }
        if (slot.appIndex < 0 || slot.appIndex >= m_model.entries().size()) return;

        const DockEntry& entry = m_model.entries()[slot.appIndex];
        if (entry.running && !entry.windowAddresses.isEmpty() && m_ctx.hypr) {
            const auto outcome = m_ctx.hypr->activateOrCycleWindows(entry.windowAddresses);
            if (outcome == HyprClient::WindowCycleOutcome::Focused) startSlotBounce(slot.key, true);
            if (outcome != HyprClient::WindowCycleOutcome::None) return;
        }
        startSlotBounce(slot.key, false);
        launchEntry(entry);
    }

    void openContextMenuForSlot(int index) {
        if (index < 0 || index >= m_slots.size() || index >= m_slotGeoms.size()) return;
        const DockSlot& slot = m_slots[index];
        if (slot.kind == SlotKind::Separator) return;

        const ContextMenuEntry prefsEntry = ContextMenuEntry::plain(QStringLiteral("Settings\u2026"), [this]() {
            if (m_ctx.actions) m_ctx.actions->runSessionAction(QStringLiteral("settings"));
        });

        QVector<ContextMenuEntry> items;
        if (slot.kind == SlotKind::Folder) {
            const QString path = slot.path;
            items.push_back(ContextMenuEntry::plain(QStringLiteral("Open"), [this, path]() {
                if (m_ctx.actions) m_ctx.actions->openPath(path);
            }));
            items.push_back(ContextMenuEntry::plain(QStringLiteral("Remove from Dock"), [this, path]() {
                QStringList next;
                for (const QString& p : m_pinnedFolders) if (p != path) next.push_back(p);
                if (m_ctx.settings) m_ctx.settings->dock().pinnedFolders.set(next);
            }));
            items.push_back(ContextMenuEntry::separator());
            items.push_back(prefsEntry);
        } else if (slot.kind == SlotKind::Apps) {
            items.push_back(ContextMenuEntry::plain(QStringLiteral("Open"), [this]() {
                if (m_ctx.triggerAction) m_ctx.triggerAction(QStringLiteral("spotlight:apps"));
            }));
            if (slot.pinned) {
                items.push_back(ContextMenuEntry::plain(QStringLiteral("Reset Position"), [this]() {
                    persistPinnedOrder(removeAppsSlotPin(m_rawPinnedOrder));
                }));
            }
            items.push_back(ContextMenuEntry::separator());
            items.push_back(prefsEntry);
        } else if (slot.kind == SlotKind::Trash) {
            const bool full = isTrashFull();
            items.push_back(ContextMenuEntry::plain(QStringLiteral("Open"), [this]() {
                if (m_ctx.actions) m_ctx.actions->openTrash();
            }));
            items.push_back(ContextMenuEntry::plain(QStringLiteral("Empty Trash"), [this]() {
                emptyTrashStorage();
                rebuildSlots();
                applyAnimatedFrame();
            }, true, !full));
            items.push_back(ContextMenuEntry::separator());
            items.push_back(prefsEntry);
        } else if (slot.kind == SlotKind::Plugin) {
            const QString pluginId = slot.pluginId;
            items.push_back(ContextMenuEntry::plain(QStringLiteral("Open"), [this, pluginId]() {
                if (m_ctx.plugins) m_ctx.plugins->clickDockItem(pluginId);
            }));
            items.push_back(ContextMenuEntry::separator());
            items.push_back(prefsEntry);
        } else if (slot.kind == SlotKind::App && slot.appIndex >= 0 && slot.appIndex < m_model.entries().size()) {
            const DockEntry entry = m_model.entries()[slot.appIndex];
            const bool running = entry.running && !entry.windowAddresses.isEmpty();
            if (running && m_ctx.hypr) {
                const auto& openWins = m_ctx.hypr->windows();
                int shown = 0;
                for (const QString& addr : entry.windowAddresses) {
                    if (shown >= kMaxMenuWindows) break;
                    QString title = entry.title;
                    for (const WindowState& w : openWins) {
                        if (w.address == addr && !w.title.trimmed().isEmpty()) { title = w.title; break; }
                    }
                    items.push_back(ContextMenuEntry::plain(title, [this, addr]() {
                        if (m_ctx.hypr) m_ctx.hypr->focusWindow(addr);
                    }));
                    ++shown;
                }
                if (shown > 0) items.push_back(ContextMenuEntry::separator());
            }
            const bool hasDesktopEntry = m_ctx.apps && m_ctx.apps->findById(entry.appId) != nullptr;
            if (hasDesktopEntry || entry.pinned) {
                const QString appId = entry.appId;
                items.push_back(ContextMenuEntry::plain(
                    entry.pinned ? QStringLiteral("Remove from Dock") : QStringLiteral("Keep in Dock"),
                    [this, appId]() { persistPinnedOrder(togglePinnedId(m_rawPinnedOrder, appId)); }));
            }
            items.push_back(ContextMenuEntry::plain(
                running ? QStringLiteral("New Window") : QStringLiteral("Open"),
                [this, entry]() {
                    startSlotBounce(QStringLiteral("app:") + entry.appId, false);
                    launchEntry(entry);
                }));
            if (running) {
                items.push_back(ContextMenuEntry::separator());
                const QStringList addrs = entry.windowAddresses;
                items.push_back(ContextMenuEntry::plain(QStringLiteral("Quit"), [this, addrs]() {
                    if (!m_ctx.hypr) return;
                    for (const QString& addr : addrs) if (!addr.isEmpty()) m_ctx.hypr->closeWindow(addr);
                }));
            }
            items.push_back(ContextMenuEntry::separator());
            items.push_back(prefsEntry);
        }

        if (items.isEmpty()) return;
        m_hoverLabelOpacity.snap(0.0);
        hideHoverTooltip();

        if (!m_contextMenu) {
            m_contextMenu = std::make_unique<ContextMenuWindow>(m_ctx);
            connect(m_contextMenu.get(), &OverlayWindowBase::closed, this, [this]() {
                if (m_cb.onKeepVisibleChanged) m_cb.onKeepVisibleChanged();
                layoutSlots();
            });
        }

        const SlotGeometry& g = m_slotGeoms[index];
        const QPointF localAnchor = isVertical()
            ? QPointF(m_bounds.width() * 0.5, g.centerX)
            : QPointF(g.centerX, m_bounds.height() * 0.5);
        const QPoint screenAnchor = panelScreenLocalPos(m_container, localAnchor, m_host, m_ctx.panels);
        QScreen* scr = m_host.screen.data();
        const int edgeClear = m_host.thicknessPx + (m_host.floating ? 12 : 6);
        if (m_host.edge == PanelEdge::Bottom) {
            const qreal scrH = scr ? static_cast<qreal>(scr->size().height()) : 1080.0;
            const QPoint capTopPt = panelScreenLocalPos(m_container, QPointF(g.centerX, 0.0), m_host, m_ctx.panels);
            m_contextMenu->openAbove(scr, screenAnchor.x(), std::max<qreal>(0.0, scrH - capTopPt.y()), std::move(items));
        } else if (m_host.edge == PanelEdge::Top) {
            const QPoint capBotPt = panelScreenLocalPos(m_container, QPointF(g.centerX, m_bounds.height()), m_host, m_ctx.panels);
            m_contextMenu->openAt(scr, QPointF(screenAnchor.x(), capBotPt.y() + 6.0), std::move(items));
        } else if (m_host.edge == PanelEdge::Left) {
            const QPoint capRightPt = panelScreenLocalPos(m_container, QPointF(m_bounds.width(), g.centerX), m_host, m_ctx.panels);
            m_contextMenu->openAt(scr, QPointF(capRightPt.x() + 6.0, screenAnchor.y()), std::move(items));
        } else {
            const int scrW = scr ? scr->size().width() : 1920;
            m_contextMenu->openAt(scr, QPointF(std::max(8, scrW - edgeClear - 220), screenAnchor.y()), std::move(items));
        }
        if (m_cb.onKeepVisibleChanged) m_cb.onKeepVisibleChanged();
    }

    [[nodiscard]] bool canDragSlot(int index) const noexcept {
        if (index < 0 || index >= m_slots.size()) return false;
        const DockSlot& s = m_slots[index];
        return (s.kind == SlotKind::App && s.pinned) || s.kind == SlotKind::Apps;
    }

    [[nodiscard]] int pinnedSlotCount() const noexcept {
        int n = 0;
        for (const DockSlot& s : m_slots) {
            if ((s.kind == SlotKind::App && s.pinned) || (s.kind == SlotKind::Apps && s.pinned)) ++n;
            else break;
        }
        return n;
    }

    [[nodiscard]] QStringList visiblePinnedIds() const {
        QStringList out;
        const auto& entries = m_model.entries();
        for (const DockSlot& s : m_slots) {
            if (s.kind == SlotKind::App && s.pinned && s.appIndex >= 0 && s.appIndex < entries.size()) {
                out.push_back(entries[s.appIndex].appId);
            } else if (s.kind == SlotKind::Apps && s.pinned) {
                out.push_back(QString(kDockAppsPinToken));
            } else {
                break;
            }
        }
        return out;
    }

    [[nodiscard]] QVector<double> computePinnedSlotCenters(int pinnedCount, double pointerMain) const {
        QVector<double> out;
        if (pinnedCount <= 0) return out;
        out.reserve(pinnedCount);
        const double sz = m_effectiveIconSize;
        const double sp = static_cast<double>(m_configuredSpacing);
        const double step = sz + sp;
        const double maxMag = effectiveMag();
        const double magRadius = step * kMagRangeFactor;
        const double str = m_hoverBlend.value;
        double x = 0.0;
        for (int k = 0; k < pinnedCount; ++k) {
            double scale = 1.0;
            if (str > 0.001 && maxMag > 1.0 && magRadius > 0.0) {
                const double c0 = static_cast<double>(k) * step + sz * 0.5;
                const double dist = std::abs(pointerMain - c0);
                if (dist < magRadius) {
                    const double f = 0.5 * (1.0 + std::cos(std::numbers::pi * dist / magRadius));
                    scale = 1.0 + (maxMag - 1.0) * f * str;
                }
            }
            const double w = sz * scale;
            out.push_back(x + w * 0.5);
            x += w + sp;
        }
        return out;
    }

    void updateDragShiftTargets() {
        for (int i = 0; i < m_slots.size(); ++i) {
            const DockSlot& s = m_slots[i];
            const bool isSep = (s.kind == SlotKind::Separator);
            double target = 0.0;
            if (m_dragging && i != m_dragIndex && (!isSep || m_dragTail)) {
                if (m_dragIndex < i && i <= m_dragTarget) target = -1.0;
                else if (m_dragTarget <= i && i < m_dragIndex) target = 1.0;
            }
            auto it = m_slides.find(s.key);
            if (target == 0.0 && it == m_slides.end()) continue;
            if (it == m_slides.end()) it = m_slides.insert(s.key, SlotSlide{});
            it->shiftSign.target = target;
            if (policy::isReduceMotion(m_ctx)) it->shiftSign.snap(target);
        }
    }

    void beginDrag(int index, double pointerMain) {
        if (!canDragSlot(index) || index >= m_slotGeoms.size()) return;
        if (m_contextMenu && m_contextMenu->isOpen()) m_contextMenu->closeOverlay();
        m_slides.clear();
        m_dropFrontKey.clear();
        m_dragIndex = index;
        m_dragTarget = index;
        m_dragKey = m_slots[index].key;
        m_dragTail = (index >= pinnedSlotCount());
        m_dragPointerMain = pointerMain;
        m_dragGrabOffset = m_dragPressMain - m_slotGeoms[index].centerX;
        m_dragging = true;
        m_hoverLabelOpacity.snap(0.0);
        updateDragShiftTargets();
        if (m_cb.onKeepVisibleChanged) m_cb.onKeepVisibleChanged();
        startAnimation();
    }

    void updateDrag(double pointerMain) {
        if (!m_dragging) return;
        m_dragPointerMain = pointerMain;
        const int p = pinnedSlotCount();
        if (p <= 0) {
            m_dragTarget = m_dragIndex;
            return;
        }
        const double draggedCenter = m_dragPointerMain - m_dragGrabOffset;
        const QVector<double> centers = computePinnedSlotCenters(p, pointerMain);
        const int nextTarget = computeDockDragTarget(centers, draggedCenter, m_dragIndex, m_dragTail);
        if (nextTarget != m_dragTarget) {
            m_dragTarget = nextTarget;
            updateDragShiftTargets();
        }
    }

    void endDrag(bool commit) {
        if (!m_dragging) return;
        const int from = m_dragIndex;
        const int to = commit ? m_dragTarget : m_dragIndex;
        const bool tailApps = m_dragTail;
        const QString droppedKey = m_dragKey;
        const bool reordered = commit && (to != from);

        QHash<QString, double> oldCenters;
        oldCenters.reserve(m_slots.size());
        const double spacing = static_cast<double>(m_configuredSpacing);
        const qreal dpr = displayDpr();
        const int restPhysPx = std::max(2, static_cast<int>(std::lround(m_effectiveIconSize * 0.99 * dpr / 2.0)) * 2);
        const double restLogicalPx = static_cast<double>(restPhysPx) / dpr;
        const bool atRest = (m_hoverBlend.value <= 0.01);
        double dragShiftW = 0.0;
        if (from >= 0 && from < m_slotGeoms.size()) {
            const double draggedBase = atRest ? restLogicalPx : std::max(1.0, restLogicalPx * m_slotGeoms[from].scale);
            dragShiftW = draggedBase + spacing;
        }
        for (int i = 0; i < m_slots.size() && i < m_slotGeoms.size(); ++i) {
            const QString& key = m_slots[i].key;
            double dx = 0.0;
            if (i == from) dx = (m_dragPointerMain - m_dragGrabOffset) - m_slotGeoms[i].centerX;
            else if (const auto sit = m_slides.constFind(key); sit != m_slides.constEnd()) {
                dx = sit->shiftSign.value * dragShiftW + sit->dropOffset.value;
            }
            oldCenters.insert(key, m_slotGeoms[i].centerX + dx);
        }

        m_dragging = false;
        m_dragKey.clear();
        m_dragIndex = -1;
        m_dragTarget = -1;
        m_dragTail = false;
        m_slides.clear();
        m_justDragged = true;
        QTimer::singleShot(0, this, [this]() { m_justDragged = false; });

        if (reordered) {
            persistPinnedOrder(reorderPinnedIds(m_rawPinnedOrder, visiblePinnedIds(), from, to, tailApps));
        } else {
            applyAnimatedFrame();
        }

        m_dropFrontKey = droppedKey;
        const bool rm = policy::isReduceMotion(m_ctx);
        for (int i = 0; i < m_slots.size() && i < m_slotGeoms.size(); ++i) {
            const QString& key = m_slots[i].key;
            const auto it = oldCenters.constFind(key);
            if (it == oldCenters.constEnd()) continue;
            const double residual = it.value() - m_slotGeoms[i].centerX;
            if (!rm && std::abs(residual) >= 0.5) {
                SlotSlide slide;
                slide.dropOffset.snap(residual);
                slide.dropOffset.target = 0.0;
                m_slides.insert(key, slide);
            }
        }
        if (!m_slides.isEmpty()) startAnimation();
        else {
            m_dropFrontKey.clear();
            layoutSlots();
        }
        if (m_cb.onKeepVisibleChanged) m_cb.onKeepVisibleChanged();
        scheduleMinimizeRectReport();
    }

    void cancelDrag() {
        if (m_dragging) endDrag(false);
    }

    bool stepSlides(qreal dt, bool reduceMotion) {
        if (m_slides.isEmpty()) return false;
        bool moving = false;
        for (auto it = m_slides.begin(); it != m_slides.end();) {
            const bool shiftMoving = it->shiftSign.step(dt, reduceMotion);
            const bool dropMoving = it->dropOffset.step(dt, reduceMotion);
            if (shiftMoving || dropMoving) {
                moving = true;
                ++it;
            } else if (std::abs(it->shiftSign.target) < 0.001 && std::abs(it->dropOffset.target) < 0.001) {
                if (it.key() == m_dropFrontKey) m_dropFrontKey.clear();
                it = m_slides.erase(it);
            } else {
                ++it;
            }
        }
        return moving;
    }

    void launchEntry(const DockEntry& entry, const QStringList& args = {}) const {
        if (!m_ctx.actions) return;
        if (const InstalledApp* info = m_ctx.apps ? m_ctx.apps->findForWindow(entry.appId) : nullptr) {
            m_ctx.actions->launchAppById(entry.appId, entry.exec.isEmpty() ? info->exec : entry.exec,
                                         info->workingDir, info->terminal, args);
        } else {
            m_ctx.actions->launchAppById(entry.appId, entry.exec, {}, false, args);
        }
    }

    void startSlotBounce(const QString& key, bool singleHop) {
        if (key.isEmpty() || !m_bounceOnLaunch || policy::isReduceMotion(m_ctx) || m_host.hideProgress >= 0.99) return;
        const int hops = singleHop ? kFocusBounceHops : kLaunchBounceHops;
        const qreal peakPx = std::max<qreal>(singleHop ? 12.0 : 16.0, m_effectiveIconSize * (singleHop ? 0.28 : 0.42));
        SlotBounce& b = m_bounces[key];
        b.track.start(m_bounceClock.elapsed(), hops, kBounceHopMs, peakPx);
        b.liftPx = 0.0;
        startAnimation();
    }

    bool stepBounces() {
        if (m_bounces.isEmpty()) return false;
        if (!m_bounceOnLaunch || policy::isReduceMotion(m_ctx) || m_host.hideProgress >= 0.99) {
            m_bounces.clear();
            return false;
        }
        const qint64 nowMs = m_bounceClock.elapsed();
        for (auto it = m_bounces.begin(); it != m_bounces.end();) {
            it->liftPx = it->track.sample(nowMs);
            if (!it->track.isActive()) it = m_bounces.erase(it);
            else ++it;
        }
        return !m_bounces.isEmpty();
    }

    void scheduleMinimizeRectReport() {
        if (m_rectTimer) m_rectTimer->start();
    }

    void clearAllMinimizeRects() {
        if (m_rectTimer) m_rectTimer->stop();
        if (m_ctx.toplevels && m_ctx.toplevels->isAvailable() && !m_sentMinimizeRects.isEmpty()) {
            QQuickWindow* win = m_container ? m_container->window() : nullptr;
            if (wl_surface* surf = win ? waylandSurfaceForWindow(win) : nullptr) {
                for (const DockMinimizeRectTarget& sent : m_sentMinimizeRects) {
                    (void)m_ctx.toplevels->clearMinimizeRect(sent.address, surf);
                }
            }
        }
        m_sentMinimizeRects.clear();
        m_lastRectSurface = nullptr;
    }

    void reportMinimizeRects() {
        if (!m_ctx.toplevels || !m_ctx.toplevels->isAvailable() || !m_container) return;
        QQuickWindow* win = m_container->window();
        wl_surface* surf = win ? waylandSurfaceForWindow(win) : nullptr;
        const int count = static_cast<int>(m_slots.size());
        if (!win || !win->isVisible() || !surf || count <= 0 || m_bounds.isEmpty()) {
            if (surf && !m_sentMinimizeRects.isEmpty()) {
                for (const DockMinimizeRectTarget& sent : m_sentMinimizeRects) {
                    (void)m_ctx.toplevels->clearMinimizeRect(sent.address, surf);
                }
            }
            m_sentMinimizeRects.clear();
            m_lastRectSurface = surf;
            return;
        }
        if (surf != m_lastRectSurface) {
            m_sentMinimizeRects.clear();
            m_lastRectSurface = surf;
        }

        const auto& modelEntries = m_model.entries();
        QVector<DockMinimizeRectEntry> rectEntries;
        rectEntries.reserve(count);
        for (int i = 0; i < count && i < m_slotGeoms.size(); ++i) {
            const DockSlot& slot = m_slots[i];
            if (slot.kind != SlotKind::App || slot.appIndex < 0 || slot.appIndex >= modelEntries.size()) continue;
            const DockEntry& entry = modelEntries[slot.appIndex];
            if (!entry.running || entry.windowAddresses.isEmpty()) continue;

            const double cw = m_slotGeoms[i].size;
            const double cMain = m_slotGeoms[i].centerX;
            QPointF localTL;
            if (m_host.edge == PanelEdge::Bottom) {
                localTL = QPointF(cMain - cw * 0.5, kTopPad + m_effectiveIconSize - cw);
            } else if (m_host.edge == PanelEdge::Top) {
                localTL = QPointF(cMain - cw * 0.5, kBottomPad);
            } else if (m_host.edge == PanelEdge::Left) {
                localTL = QPointF(kBottomPad, cMain - cw * 0.5);
            } else {
                localTL = QPointF(kTopPad + m_effectiveIconSize - cw, cMain - cw * 0.5);
            }
            const QPointF scTL = m_container->mapToScene(localTL);
            const int sz = std::max(1, static_cast<int>(std::lround(cw)));
            rectEntries.push_back({entry.windowAddresses,
                                   QRect(static_cast<int>(std::lround(scTL.x())),
                                         static_cast<int>(std::lround(scTL.y())), sz, sz)});
        }

        std::unordered_map<QString, QString> winMonitors;
        if (m_ctx.hypr) {
            for (const WindowState& w : m_ctx.hypr->windows()) {
                if (!w.address.isEmpty()) winMonitors[w.address] = w.monitorName;
            }
        }
        const bool onlyScreen = (qGuiApp && QGuiApplication::screens().size() == 1);
        const DockMinimizeRectPlan plan = planDockMinimizeRects(
            rectEntries,
            [this, &winMonitors, onlyScreen](const QString& addr) {
                const auto it = winMonitors.find(addr);
                const QStringView winMon = (it != winMonitors.end()) ? QStringView(it->second) : QStringView{};
                return dockOwnsWindow(m_host.screenName, winMon, QStringView{}, onlyScreen);
            },
            m_sentMinimizeRects);

        for (const QString& addr : plan.toClear) (void)m_ctx.toplevels->clearMinimizeRect(addr, surf);
        std::unordered_set<QString> attempted, succeeded;
        for (const DockMinimizeRectTarget& target : plan.toSet) {
            attempted.insert(target.address);
            if (m_ctx.toplevels->setMinimizeRect(target.address, surf, target.rect)) {
                succeeded.insert(target.address);
            }
        }
        QVector<DockMinimizeRectTarget> nextSent;
        nextSent.reserve(plan.wanted.size());
        for (const DockMinimizeRectTarget& target : plan.wanted) {
            if (attempted.contains(target.address)) {
                if (succeeded.contains(target.address)) nextSent.push_back(target);
            } else if (m_ctx.toplevels->hasWindow(target.address)) {
                nextSent.push_back(target);
            }
        }
        m_sentMinimizeRects = std::move(nextSent);
    }

    const ShellContext& m_ctx;
    PanelModuleCallbacks m_cb;
    QQuickItem* m_container = nullptr;
    QRectF m_bounds;
    QRect m_extraInputRect;
    BarPalette m_pal;
    bool m_dark = true;

    DockModel m_model;
    QFileSystemWatcher* m_fsWatcher = nullptr;
    QTimer* m_rectTimer = nullptr;
    QTimer* m_springTimer = nullptr;
    QTimer* m_dragEndTimer = nullptr;
    QVector<DockMinimizeRectTarget> m_sentMinimizeRects;
    wl_surface* m_lastRectSurface = nullptr;
    std::unique_ptr<ContextMenuWindow> m_contextMenu;

    std::unique_ptr<ShellLayerWindow> m_hoverTooltipWindow;
    GlassSurface m_hoverGlass;
    FlexItem* m_hoverPill = nullptr;
    Label* m_hoverLabel = nullptr;

    QVector<DockSlot> m_slots;
    std::vector<std::unique_ptr<SlotVisual>> m_slotVisuals;
    QVector<SlotGeometry> m_slotGeoms;
    QHash<QString, SlotBounce> m_bounces;
    QHash<QString, SlotSlide> m_slides;
    QString m_dropFrontKey;
    QElapsedTimer m_bounceClock;
    QElapsedTimer m_animClock;

    int m_configuredIconSize = 52;
    int m_configuredSpacing = 6;
    bool m_magnificationEnabled = true;
    double m_configuredMag = 1.6;
    bool m_showIndicators = true;
    bool m_showLabels = true;
    bool m_showTrash = true;
    bool m_bounceOnLaunch = true;
    QStringList m_pinnedFolders;
    QStringList m_rawPinnedOrder;
    int m_appsPinnedPos = -1;

    int m_iconSlotCount = 0;
    int m_sepSlotCount = 0;
    double m_effectiveIconSize = 52.0;
    double m_currentMainExtent = 0.0;

    bool m_pointerInside = false;
    bool m_animating = false;
    int m_hoveredIndex = -1;
    int m_pressedIndex = -1;
    bool m_leftButtonDown = false;
    bool m_dragCandidate = false;
    bool m_dragging = false;
    bool m_justDragged = false;
    bool m_dragTail = false;
    int m_dragIndex = -1;
    int m_dragTarget = -1;
    QString m_dragKey;
    double m_dragPressMain = 0.0;
    double m_dragPointerMain = 0.0;
    double m_dragGrabOffset = 0.0;
    bool m_externalDragActive = false;
    bool m_externalDragHasLocalFiles = false;
    int m_springIndex = -1;
    QString m_springKey;

    motion::SmoothScalar m_hoverBlend{0.0, 0.0, 14.0, 0.001};
    motion::SmoothScalar m_hoverX{0.0, 0.0, 18.0, 0.25};
    motion::SmoothScalar m_hoverLabelOpacity{0.0, 0.0, 16.0, 0.002};
    QString m_lastHoverLabelText;
    QString m_measuredHoverText;
    int m_measuredHoverWinW = 0;
    qreal m_hoverPillW = 0.0;
    qreal m_hoverPillH = 0.0;
    qreal m_lastHoverCenterMain = 0.0;
    qreal m_lastHoverIconOuter = 0.0;
};

} // namespace

std::unique_ptr<PanelModule> createDockAppsModule(const PanelModuleConfig& cfg,
                                                  const ShellContext& ctx,
                                                  QQuickItem* parentItem,
                                                  PanelModuleCallbacks cb) {
    return std::make_unique<DockAppsModule>(cfg.id, ctx, parentItem, std::move(cb));
}

} // namespace lerp::shell

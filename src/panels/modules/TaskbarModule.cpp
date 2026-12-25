#include "panels/modules/TaskbarModule.hpp"

#include "overlays/ContextMenuWindow.hpp"
#include "overlays/OverlayUtils.hpp"
#include "panels/PanelManager.hpp"
#include "platform/AppCatalog.hpp"
#include "platform/HyprClient.hpp"
#include "platform/SystemActions.hpp"
#include "surfaces/DockIconRenderer.hpp"
#include "surfaces/DockModel.hpp"

#include <lerp/core/IconCache.h>
#include <lerp/kit/LerpKit.hpp>

#include <QCursor>

#include <algorithm>
#include <cmath>
#include <vector>

namespace lerp::shell {

using namespace Qt::StringLiterals;
using namespace lerp::kit;
namespace T = lerp::kit::Tokens;

namespace {

class TaskbarAppsModule final : public PanelModule {
public:
    TaskbarAppsModule(const PanelModuleConfig& cfg,
                      const ShellContext& ctx,
                      QQuickItem* parentItem,
                      PanelModuleCallbacks cb)
        : PanelModule(cfg.id, parentItem)
        , m_ctx(ctx)
        , m_cb(std::move(cb))
        , m_container(new QQuickItem(parentItem))
        , m_showTitles(cfg.config.value(u"showTitles"_s, false).toBool())
        , m_monitorOnly(cfg.config.value(u"monitorOnly"_s, false).toBool())
        , m_iconSize(std::clamp(cfg.config.value(u"iconSize"_s, 24).toInt(), 16, 40)) {
        m_container->setClip(true);
        m_model.setAppLookup([this](const QString& id) -> std::optional<AppMetadata> {
            if (const InstalledApp* app = m_ctx.apps ? m_ctx.apps->findForWindow(id) : nullptr) {
                return AppCatalog::toAppMetadata(*app);
            }
            return std::nullopt;
        });

        if (m_ctx.apps) {
            connect(m_ctx.apps, &AppCatalog::pinnedIdsChanged, this, [this]() { syncPins(); });
            connect(m_ctx.apps, &AppCatalog::appsChanged, this, [this]() { syncPins(); });
        }
        connect(&m_model, &DockModel::entriesChanged, this, [this]() { rebuildSlots(); });

        if (m_ctx.hypr) {
            connect(m_ctx.hypr, &HyprClient::windowsChanged, this, [this]() { syncWindows(); });
            connect(m_ctx.hypr, &HyprClient::activeWindowChanged, this, [this]() {
                updateActiveIndicators();
                layoutSlots();
            });
        }
        if (m_ctx.iconCache) {
            connect(m_ctx.iconCache, &IconCache::revisionChanged, this, [this]() { refreshIcons(); });
            connect(m_ctx.iconCache, &IconCache::themeChanged, this, [this]() { refreshIcons(); });
        }

        syncPins();
        syncWindows();
    }

    ~TaskbarAppsModule() override {
        if (m_menu) {
            m_menu->closeOverlay();
            m_menu.reset();
        }
        clearSlots();
        delete m_container;
    }

    [[nodiscard]] QQuickItem* item() const override { return m_container; }
    [[nodiscard]] ModuleSizePolicy sizePolicy() const noexcept override { return ModuleSizePolicy::Shrinkable; }
    [[nodiscard]] qreal minMainExtent() const noexcept override { return 48.0; }

    [[nodiscard]] qreal preferredMainExtent(qreal crossAxisPx) const override {
        const qreal n = static_cast<qreal>(m_slots.size());
        if (n <= 0.0) return 0.0;
        return n * slotNaturalMain(crossAxisPx) + std::max<qreal>(0.0, n - 1.0) * kSlotGap;
    }

    void setBounds(const QRectF& rect) override {
        PanelModule::setBounds(rect);
        m_lastRect = rect;
        layoutSlots();
    }

    void syncHostState(const PanelHostState& state) override {
        const bool orientChanged = (m_host.formFactor != state.formFactor || m_host.edge != state.edge);
        const bool screenChanged = (m_host.screenName != state.screenName);
        PanelModule::syncHostState(state);
        if (screenChanged && m_monitorOnly) syncWindows();
        if (orientChanged) {
            layoutSlots();
            if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
        }
    }

    void syncTheme(const BarPalette& pal, bool dark) override {
        m_pal = pal;
        m_dark = dark;
        updateActiveIndicators();
    }

private:
    static constexpr qreal kSlotGap = 4.0;
    static constexpr qreal kTitleWidth = 112.0;

    struct SlotUi {
        DockEntry entry;
        BarButton* btn = nullptr;
        FlexItem* activeBg = nullptr;
        ImageItem* icon = nullptr;
        Label* title = nullptr;
        FlexItem* indicator = nullptr;
    };

    [[nodiscard]] qreal slotNaturalMain(qreal crossAxisPx) const noexcept {
        if (m_host.formFactor == FormFactor::Vertical) return std::clamp(crossAxisPx - 6.0, 28.0, 44.0);
        const qreal base = std::max<qreal>(static_cast<qreal>(m_iconSize) + 14.0, 36.0);
        return m_showTitles ? (base + kTitleWidth) : base;
    }

    void syncPins() {
        m_rawPins = m_ctx.apps ? m_ctx.apps->pinnedIds() : QStringList{};
        if (m_rawPins.isEmpty() && (!m_ctx.apps || !m_ctx.apps->hasPersistedPins())) {
            for (const auto id : kDefaultDockPinnedIds) {
                m_rawPins.push_back(QString::fromLatin1(id.data(), id.size()));
            }
        }
        const QStringList resolved = resolveInstalledPinnedIds(m_rawPins, [this](const QString& id) {
            if (const InstalledApp* app = m_ctx.apps ? m_ctx.apps->findById(id) : nullptr) {
                return std::optional<AppMetadata>(AppCatalog::toAppMetadata(*app));
            }
            return std::optional<AppMetadata>{};
        });
        QStringList filtered;
        for (const QString& id : resolved) {
            if (id != kDockAppsPinToken) filtered.push_back(id);
        }
        m_model.setPinnedIds(filtered);
        m_model.refreshMetadata();
    }

    void syncWindows() {
        if (!m_ctx.hypr) return;
        if (!m_monitorOnly || m_host.screenName.isEmpty()) {
            m_model.setOpenWindows(m_ctx.hypr->windows());
            return;
        }
        QVector<WindowState> filtered;
        for (const WindowState& w : m_ctx.hypr->windows()) {
            if (w.monitorName.isEmpty() || w.monitorName == m_host.screenName) filtered.push_back(w);
        }
        m_model.setOpenWindows(filtered);
    }

    void clearSlots() {
        for (auto& s : m_slots) disposeQuickItem(s.btn);
        m_slots.clear();
    }

    void rebuildSlots() {
        clearSlots();
        const auto& entries = m_model.entries();
        m_slots.reserve(static_cast<std::size_t>(entries.size()));

        for (const DockEntry& entry : entries) {
            SlotUi ui;
            ui.entry = entry;
            ui.btn = new BarButton(m_container);
            ui.btn->setHoverColor(m_pal.hover);
            ui.btn->setCursor(QCursor(Qt::PointingHandCursor));

            ui.activeBg = new FlexItem(FlexDirection::Row, ui.btn);
            ui.activeBg->setVisible(false);
            ui.activeBg->setZ(0.5);

            ui.icon = new ImageItem(ui.btn);
            ui.icon->setZ(1.0);

            if (m_showTitles) {
                ui.title = new Label(ui.btn);
                ui.title->setText(entry.title.isEmpty() ? entry.appId : entry.title);
                ui.title->setFontSize(T::Type::BodySm);
                ui.title->setFontWeight(QFont::Medium);
                ui.title->setElide(TextElide::Right);
                ui.title->setMaxLines(1);
                ui.title->setZ(1.0);
            }

            ui.indicator = new FlexItem(FlexDirection::Row, ui.btn);
            ui.indicator->setVisible(entry.running);
            ui.indicator->setZ(1.5);

            const DockEntry captured = entry;
            BarButton* btnPtr = ui.btn;
            ui.btn->onLeftClick = [this, captured](const QPoint&) { activateEntry(captured); };
            ui.btn->onMiddleClick = [this, captured](const QPoint&) {
                if (m_ctx.hypr && !captured.windowAddresses.isEmpty()) {
                    m_ctx.hypr->closeWindow(captured.windowAddresses.first());
                }
            };
            ui.btn->onRightClick = [this, captured, btnPtr](const QPoint&) {
                openContextMenu(captured, btnPtr);
            };
            m_slots.push_back(std::move(ui));
        }

        refreshIcons();
        updateActiveIndicators();
        layoutSlots();
        if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
    }

    void refreshIcons() {
        const int px = std::max(32, m_iconSize * 2);
        for (auto& s : m_slots) {
            if (!s.icon) continue;
            QImage img = resolveAppIcon(s.entry.iconName, s.entry.appId, px, m_ctx.iconCache);
            if (!img.isNull()) img = normalizeDockIconSquare(std::move(img), px);
            else img = renderMonogramFallback(s.entry.title.isEmpty() ? s.entry.appId : s.entry.title, px);
            if (!img.isNull()) s.icon->setImage(img);
        }
    }

    void updateActiveIndicators() {
        const QString activeAddr = m_ctx.hypr ? m_ctx.hypr->activeWindow().address : QString();
        const QColor accent = resolveColor(ColorRole::Accent);
        const QColor activeFill = m_dark ? QColor(255, 255, 255, 28) : QColor(0, 0, 0, 20);
        for (auto& s : m_slots) {
            if (!s.btn) continue;
            s.btn->setHoverColor(m_pal.hover);
            const bool focused = !activeAddr.isEmpty() && s.entry.windowAddresses.contains(activeAddr);
            if (s.activeBg) {
                s.activeBg->setCustomBackground(activeFill, T::Radius::Md);
                s.activeBg->setVisible(focused);
            }
            if (s.title) s.title->setCustomColor(m_pal.fg);
            if (s.indicator) {
                s.indicator->setVisible(s.entry.running);
                s.indicator->setCustomBackground(focused ? accent : m_pal.fg2, 2.0);
            }
        }
    }

    void layoutSlots() {
        if (m_slots.empty() || m_lastRect.width() <= 0.0 || m_lastRect.height() <= 0.0) return;
        const bool vert = (m_host.formFactor == FormFactor::Vertical);
        const qreal mainAvail = vert ? m_lastRect.height() : m_lastRect.width();
        const qreal crossAvail = vert ? m_lastRect.width() : m_lastRect.height();
        const qreal n = static_cast<qreal>(m_slots.size());
        const qreal cellMain = std::max<qreal>(
            24.0, std::min(slotNaturalMain(crossAvail), (mainAvail - std::max<qreal>(0.0, n - 1.0) * kSlotGap) / n));
        const qreal cellCross = std::max<qreal>(24.0, crossAvail - 4.0);
        const qreal iconSz = std::min<qreal>(static_cast<qreal>(m_iconSize), cellCross - 8.0);
        const QString activeAddr = m_ctx.hypr ? m_ctx.hypr->activeWindow().address : QString();

        qreal cursor = 0.0;
        for (auto& s : m_slots) {
            if (!s.btn) continue;
            const qreal w = vert ? cellCross : cellMain;
            const qreal h = vert ? cellMain : cellCross;
            s.btn->setPosition(QPointF(vert ? std::round((crossAvail - w) * 0.5) : std::round(cursor),
                                       vert ? std::round(cursor) : std::round((crossAvail - h) * 0.5)));
            s.btn->setSize(QSizeF(w, h));
            if (s.activeBg) { s.activeBg->setPosition(QPointF(0.0, 0.0)); s.activeBg->setSize(QSizeF(w, h)); }

            if (s.title && !vert && cellMain >= iconSz + 40.0) {
                s.title->setVisible(true);
                s.icon->setPosition(QPointF(8.0, std::round((h - iconSz) * 0.5)));
                s.icon->setSize(QSizeF(iconSz, iconSz));
                const qreal tx = 8.0 + iconSz + 6.0;
                const qreal th = std::ceil(s.title->implicitHeight());
                s.title->setPosition(QPointF(tx, std::round((h - th) * 0.5)));
                s.title->setSize(QSizeF(std::max<qreal>(0.0, w - tx - 8.0), th));
            } else {
                if (s.title) s.title->setVisible(false);
                centerIn(s.icon, w, h, iconSz, iconSz);
            }

            if (s.indicator) {
                const bool focused = !activeAddr.isEmpty() && s.entry.windowAddresses.contains(activeAddr);
                const qreal indLen = focused ? 14.0 : 5.0;
                if (vert) {
                    s.indicator->setPosition(QPointF(m_host.edge == PanelEdge::Right ? (w - 3.0) : 1.0,
                                                     std::round((h - indLen) * 0.5)));
                    s.indicator->setSize(QSizeF(2.5, indLen));
                } else {
                    s.indicator->setPosition(QPointF(std::round((w - indLen) * 0.5),
                                                     m_host.edge == PanelEdge::Top ? 1.0 : (h - 3.5)));
                    s.indicator->setSize(QSizeF(indLen, 2.5));
                }
            }
            cursor += cellMain + kSlotGap;
        }
    }

    void activateEntry(const DockEntry& entry) {
        if (m_ctx.hypr && m_ctx.hypr->activateOrCycleWindows(entry.windowAddresses) != HyprClient::WindowCycleOutcome::None) {
            return;
        }
        if (!entry.exec.isEmpty() && m_ctx.actions) m_ctx.actions->launchAppById(entry.appId, entry.exec);
    }

    void openContextMenu(const DockEntry& entry, BarButton* btn) {
        if (!m_menu) m_menu = std::make_unique<ContextMenuWindow>(m_ctx);
        QVector<ContextMenuEntry> items;

        // List open windows when multiple exist so user can jump directly to any window.
        if (m_ctx.hypr && entry.windowAddresses.size() > 1) {
            int added = 0;
            for (const WindowState& w : m_ctx.hypr->windows()) {
                if (!entry.windowAddresses.contains(w.address)) continue;
                const QString label = w.title.trimmed().isEmpty() ? entry.title : w.title.trimmed();
                items.push_back(ContextMenuEntry::plain(label, [this, addr = w.address]() {
                    if (m_ctx.hypr) m_ctx.hypr->focusWindow(addr);
                }));
                if (++added >= 8) break;
            }
            if (added > 0) items.push_back(ContextMenuEntry::separator());
        }

        if (!entry.exec.isEmpty()) {
            items.push_back(ContextMenuEntry::plain(
                entry.running ? u"New Window"_s : u"Open"_s,
                [this, appId = entry.appId, exec = entry.exec]() {
                    if (m_ctx.actions) m_ctx.actions->launchAppById(appId, exec);
                }));
        }
        items.push_back(ContextMenuEntry::plain(
            entry.pinned ? u"Unpin"_s : u"Pin"_s,
            [this, appId = entry.appId]() {
                if (m_ctx.apps) (void)m_ctx.apps->setPinnedIds(togglePinnedId(m_rawPins, appId));
            }));

        if (!entry.windowAddresses.isEmpty()) {
            items.push_back(ContextMenuEntry::separator());
            items.push_back(ContextMenuEntry::plain(
                entry.windowAddresses.size() > 1 ? u"Close All Windows"_s : u"Close Window"_s,
                [this, addrs = entry.windowAddresses]() {
                    if (!m_ctx.hypr) return;
                    for (const QString& a : addrs) m_ctx.hypr->closeWindow(a);
                }));
        }

        QScreen* scr = m_host.screen.data();
        if (!scr && m_container->window()) scr = m_container->window()->screen();
        const QPoint pt = panelScreenLocalPos(btn, QPointF(btn->width() * 0.5, btn->height() * 0.5), m_host, m_ctx.panels);
        const int edgeClear = (m_ctx.panels ? m_ctx.panels->visibleEdgePx(scr, m_host.edge) : m_host.thicknessPx) + 6;
        if (m_host.edge == PanelEdge::Bottom) {
            m_menu->openAbove(scr, pt.x(), edgeClear, std::move(items));
        } else if (m_host.edge == PanelEdge::Top) {
            m_menu->openAt(scr, QPointF(pt.x(), edgeClear), std::move(items));
        } else if (m_host.edge == PanelEdge::Left) {
            m_menu->openAt(scr, QPointF(edgeClear, pt.y()), std::move(items));
        } else {
            const int scrW = scr ? scr->size().width() : 1920;
            m_menu->openAt(scr, QPointF(std::max(8, scrW - edgeClear - 220), pt.y()), std::move(items));
        }
    }

    const ShellContext& m_ctx;
    PanelModuleCallbacks m_cb;
    DockModel m_model;
    std::unique_ptr<ContextMenuWindow> m_menu;
    QQuickItem* m_container = nullptr;
    std::vector<SlotUi> m_slots;
    QStringList m_rawPins;
    QRectF m_lastRect;
    BarPalette m_pal;
    bool m_dark = true;
    bool m_showTitles = false;
    bool m_monitorOnly = false;
    int m_iconSize = 24;
};

} // namespace

std::unique_ptr<PanelModule> createTaskbarAppsModule(const PanelModuleConfig& cfg,
                                                     const ShellContext& ctx,
                                                     QQuickItem* parentItem,
                                                     PanelModuleCallbacks callbacks) {
    return std::make_unique<TaskbarAppsModule>(cfg, ctx, parentItem, std::move(callbacks));
}

} // namespace lerp::shell

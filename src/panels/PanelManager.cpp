#include "panels/PanelManager.hpp"

#include "panels/PanelWindow.hpp"
#include "surfaces/DesktopWindow.hpp"

#include <lerp/core/TypedSettings.h>

#include <algorithm>
#include <unordered_set>

namespace lerp::shell {

PanelManager::PanelManager(const ShellContext& ctx, QObject* parent)
    : QObject(parent), m_ctx(ctx), m_screenPool(ctx.hypr, this), m_store(this), m_desktopState(this) {
    connect(&m_screenPool, &ScreenPool::screensChanged, this, &PanelManager::reconcile);
    connect(&m_screenPool, &ScreenPool::focusedScreenChanged, this, [this]() {
        const auto& panels = m_store.layout().panels;
        const bool hasActiveTarget = std::ranges::any_of(panels, [](const PanelConfig& p) {
            return p.enabled && p.output.kind == OutputTargetKind::Active;
        });
        if (hasActiveTarget) reconcile();
    });
    connect(&m_store, &PanelLayoutStore::layoutChanged, this, &PanelManager::reconcile);
}

PanelManager::~PanelManager() {
    shutdown();
}

void PanelManager::start() {
    (void)m_store.load();
    reconcile();
}

void PanelManager::shutdown() {
    m_instances.clear();
    m_desktops.clear();
}

bool PanelManager::shouldReserveExclusiveZone(const PanelConfig& candidate, QScreen* screen) const {
    return screen != nullptr && candidate.reservesExclusiveZone();
}

int PanelManager::reservedEdgePx(const QScreen* screen, PanelEdge edge) const noexcept {
    int reservedSum = 0;
    for (const auto& inst : m_instances) {
        if (screen && inst.screen.data() != screen) continue;
        if (inst.panel && inst.panel->config().edge == edge) {
            reservedSum += inst.panel->reservedThicknessPx();
        }
    }
    return reservedSum;
}

int PanelManager::visibleEdgePx(const QScreen* screen, PanelEdge edge) const noexcept {
    // Hyprlerp places positive-zone surfaces from the screen edge, subtracts their
    // reservations from usable area, and then places exclusiveZone=0 surfaces inside
    // that remaining area. Total edge footprint is therefore reservedSum + max(nonReserving).
    int reservedSum = 0;
    int maxNonReserving = 0;
    for (const auto& inst : m_instances) {
        if (screen && inst.screen.data() != screen) continue;
        if (inst.panel && inst.panel->config().edge == edge) {
            const int res = inst.panel->reservedThicknessPx();
            if (res > 0) reservedSum += res;
            else maxNonReserving = std::max(maxNonReserving, inst.panel->visibleThicknessPx());
        }
    }
    return reservedSum + maxNonReserving;
}

QPoint PanelManager::panelOriginPx(QStringView panelId, const QScreen* screen) const noexcept {
    // Mirrors Hyprlerp LayerArrangement.cpp: reserving panels carve out the usable box
    // in priority order; non-reserving (exclusiveZone == 0) panels sit inside the remaining box.
    const int scrW = (screen && screen->size().width() > 0) ? screen->size().width() : 1920;
    const int scrH = (screen && screen->size().height() > 0) ? screen->size().height() : 1080;
    int left = 0;
    int top = 0;
    int right = scrW;
    int bottom = scrH;

    for (const auto& inst : m_instances) {
        if (screen && inst.screen.data() != screen) continue;
        if (!inst.panel) continue;
        const PanelEdge edge = inst.panel->config().edge;
        const int res = inst.panel->reservedThicknessPx();
        if (res <= 0) continue;

        const int winW = inst.panel->width();
        const int winH = inst.panel->height();
        QPoint origin(left, top);
        if (edge == PanelEdge::Bottom) origin = QPoint(left, std::max(top, bottom - winH));
        else if (edge == PanelEdge::Right) origin = QPoint(std::max(left, right - winW), top);

        if (inst.panelId == panelId) return origin;

        switch (edge) {
        case PanelEdge::Top: top += res; break;
        case PanelEdge::Bottom: bottom = std::max(top, bottom - res); break;
        case PanelEdge::Left: left += res; break;
        case PanelEdge::Right: right = std::max(left, right - res); break;
        }
    }

    for (const auto& inst : m_instances) {
        if (screen && inst.screen.data() != screen) continue;
        if (inst.panelId != panelId || !inst.panel) continue;
        const PanelEdge edge = inst.panel->config().edge;
        const int winW = inst.panel->width();
        const int winH = inst.panel->height();
        if (edge == PanelEdge::Bottom) return QPoint(left, std::max(top, bottom - winH));
        if (edge == PanelEdge::Right) return QPoint(std::max(left, right - winW), top);
        return QPoint(left, top);
    }
    return QPoint(0, 0);
}

bool PanelManager::hasActiveDock(const QScreen* screen) const noexcept {
    return std::ranges::any_of(m_instances, [screen](const PanelInstance& inst) {
        return inst.panel && inst.panel->config().usesMagnifiedDock()
            && (!screen || inst.screen.data() == screen);
    });
}

bool PanelManager::hasAnyVisiblePanel() const noexcept {
    return std::any_of(m_instances.begin(), m_instances.end(), [](const PanelInstance& inst) {
        return inst.panel && inst.panel->isVisible();
    });
}

void PanelManager::togglePrimaryBar() {
    for (const auto& p : m_store.layout().panels) {
        if (p.usesMagnifiedDock()) continue;
        PanelConfig next = p;
        next.enabled = !next.enabled;
        m_store.upsertPanel(std::move(next));
        return;
    }
}

void PanelManager::setGaming(bool /*active*/) {
    for (auto& [_, desktop] : m_desktops) {
        if (desktop) desktop->updateOcclusion();
    }
    for (auto& inst : m_instances) {
        if (inst.panel) inst.panel->refreshVisibility();
    }
}

void PanelManager::reconcile() {
    syncDesktopWindows();
    syncPanels();
    wireDesktopDockProviders();
}

void PanelManager::syncDesktopWindows() {
    const QVector<QScreen*> live = m_screenPool.screens();
    const std::unordered_set<QScreen*> liveSet(live.begin(), live.end());

    std::erase_if(m_desktops, [&](const auto& entry) { return !liveSet.contains(entry.first); });
    for (QScreen* scr : live) {
        if (!scr || m_desktops.contains(scr)) continue;
        auto desk = std::make_unique<DesktopWindow>(m_ctx, &m_desktopState, scr);
        desk->updateOcclusion();
        m_desktops.emplace(scr, std::move(desk));
    }
}

void PanelManager::syncPanels() {
    struct Desired {
        const PanelConfig* cfg = nullptr;
        QScreen* screen = nullptr;
    };
    std::vector<Desired> desired;
    for (const auto& p : m_store.layout().panels) {
        if (!p.enabled) continue;
        for (QScreen* scr : m_screenPool.resolveTargets(p.output)) {
            if (scr) desired.push_back({&p, scr});
        }
    }
    std::stable_sort(desired.begin(), desired.end(), [](const Desired& a, const Desired& b) {
        return panelPriorityHigher(*a.cfg, *b.cfg);
    });

    std::erase_if(m_instances, [&](const PanelInstance& inst) {
        if (!inst.screen) return true;
        return std::none_of(desired.begin(), desired.end(), [&](const Desired& d) {
            return d.cfg->id == inst.panelId && d.screen == inst.screen.data();
        });
    });

    for (const Desired& d : desired) {
        auto it = std::find_if(m_instances.begin(), m_instances.end(), [&](const PanelInstance& inst) {
            return inst.panelId == d.cfg->id && inst.screen.data() == d.screen;
        });
        if (it != m_instances.end()) {
            if (it->panel) it->panel->applyConfig(*d.cfg);
            continue;
        }

        PanelInstance inst;
        inst.panelId = d.cfg->id;
        inst.screen = d.screen;
        auto probe = [this](const PanelConfig& cfg, QScreen* scr) {
            return shouldReserveExclusiveZone(cfg, scr);
        };
        inst.panel = std::make_unique<PanelWindow>(m_ctx, *d.cfg, d.screen, std::move(probe));
        connect(inst.panel.get(), &PanelWindow::actionTriggered,
                this, &PanelManager::panelActionTriggered);
        if (!m_loggedFirstFrame) {
            connect(inst.panel.get(), &QQuickWindow::frameSwapped, this, [this]() {
                if (m_loggedFirstFrame) return;
                m_loggedFirstFrame = true;
                emit firstFrameReady();
            });
        }
        inst.panel->refreshVisibility();
        m_instances.push_back(std::move(inst));
    }

    for (auto& inst : m_instances) {
        if (inst.panel) inst.panel->refreshExclusiveZone();
    }
}

void PanelManager::wireDesktopDockProviders() {
    for (auto& [scr, desk] : m_desktops) {
        if (!desk || !scr) continue;
        PanelWindow* dockRaw = nullptr;
        QString dockPanelId;
        for (const auto& inst : m_instances) {
            if (inst.panel && inst.panel->config().usesMagnifiedDock() && inst.screen.data() == scr) {
                dockRaw = inst.panel.get();
                dockPanelId = inst.panelId;
                break;
            }
        }
        if (!dockRaw) {
            desk->setDockRectProvider({});
            continue;
        }
        QPointer<PanelWindow> dockPtr(dockRaw);
        QPointer<QScreen> scrPtr(scr);
        desk->setDockRectProvider([this, dockPtr, scrPtr, dockPanelId]() -> QRectF {
            auto* p = dockPtr.data();
            auto* s = scrPtr.data();
            if (!p || !s) return {};
            const QRect r = p->capsuleRect();
            if (!r.isValid() || r.isEmpty()) return {};
            const QPoint origin = panelOriginPx(dockPanelId, s);
            return QRectF(origin.x() + r.x(), origin.y() + r.y(), r.width(), r.height());
        });
    }
}

} // namespace lerp::shell

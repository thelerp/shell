#include "panels/ScreenPool.hpp"

#include "platform/HyprClient.hpp"

#include <QGuiApplication>

#include <algorithm>
#include <unordered_map>

namespace lerp::shell {

ScreenPool::ScreenPool(HyprClient* hypr, QObject* parent)
    : QObject(parent), m_hypr(hypr) {
    if (qGuiApp) {
        connect(qGuiApp, &QGuiApplication::screenAdded, this, [this](QScreen*) { rebuild(); });
        connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this](QScreen*) { rebuild(); });
        connect(qGuiApp, &QGuiApplication::primaryScreenChanged, this, [this](QScreen*) { rebuild(); });
    }
    if (m_hypr) {
        connect(m_hypr, &HyprClient::monitorsChanged, this, [this]() {
            rebuild();
            checkFocusChange();
        });
        connect(m_hypr, &HyprClient::activeWindowChanged, this, &ScreenPool::checkFocusChange);
    }
    rebuild();
    checkFocusChange();
}

void ScreenPool::checkFocusChange() {
    if (!m_hypr) return;
    const MonitorState* fm = m_hypr->focusedMonitor();
    const QString next = fm ? fm->name : QString();
    if (next != m_focusedMonitor) {
        m_focusedMonitor = next;
        emit focusedScreenChanged();
    }
}

void ScreenPool::rebuild() {
    QVector<QScreen*> live;
    if (qGuiApp) {
        for (QScreen* s : QGuiApplication::screens()) {
            if (s && !s->name().trimmed().isEmpty()) live.push_back(s);
        }
    }

    std::unordered_map<QString, int> hyprOrder;
    if (m_hypr) {
        const auto& mons = m_hypr->monitors();
        for (int i = 0; i < mons.size(); ++i) {
            hyprOrder[mons[i].name] = mons[i].id >= 0 ? mons[i].id : i;
        }
    }

    QScreen* primary = qGuiApp ? QGuiApplication::primaryScreen() : nullptr;
    std::stable_sort(live.begin(), live.end(), [&](QScreen* a, QScreen* b) {
        const auto ita = hyprOrder.find(a->name());
        const auto itb = hyprOrder.find(b->name());
        const bool ha = (ita != hyprOrder.end());
        const bool hb = (itb != hyprOrder.end());
        if (ha != hb) return ha;
        if (ha && hb && ita->second != itb->second) return ita->second < itb->second;
        if (a == primary && b != primary) return true;
        if (b == primary && a != primary) return false;
        return a->name() < b->name();
    });

    bool changed = (live.size() != m_ordered.size());
    for (int i = 0; !changed && i < live.size(); ++i) {
        if (m_ordered[i].data() != live[i]) changed = true;
    }
    if (!changed) return;

    m_ordered.clear();
    m_ordered.reserve(live.size());
    for (QScreen* s : live) m_ordered.push_back(s);
    emit screensChanged();
}

QVector<QScreen*> ScreenPool::screens() const {
    QVector<QScreen*> out;
    out.reserve(m_ordered.size());
    for (const auto& p : m_ordered) {
        if (auto* s = p.data()) out.push_back(s);
    }
    return out;
}

QVector<QScreen*> ScreenPool::resolveTargets(const OutputSelector& sel) const {
    const QVector<QScreen*> all = screens();
    if (all.isEmpty()) return {};

    switch (sel.kind) {
    case OutputTargetKind::All:
        return all;
    case OutputTargetKind::Primary:
        return {all.first()};
    case OutputTargetKind::Active:
        for (QScreen* s : all) {
            if (!m_focusedMonitor.isEmpty() && s->name() == m_focusedMonitor) return {s};
        }
        return {all.first()};
    case OutputTargetKind::Index:
        return (sel.index >= 0 && sel.index < all.size()) ? QVector<QScreen*>{all[sel.index]} : QVector<QScreen*>{};
    case OutputTargetKind::Name:
        for (QScreen* s : all) {
            if (s->name() == sel.name) return {s};
        }
        return {};
    }
    return all;
}

} // namespace lerp::shell

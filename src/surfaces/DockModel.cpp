#include "surfaces/DockModel.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lerp::shell {

namespace {

struct RunningGroup {
    QString key;
    QString rawAppId;
    QString fallbackTitle;
    std::optional<AppMetadata> meta;
    QStringList addresses;
};

std::optional<AppMetadata> safeLookup(const AppLookup& lookup, const QString& id) {
    if (!lookup || id.isEmpty()) {
        return std::nullopt;
    }
    return lookup(id);
}

bool isDefaultTerminalPin(const QString& normId) {
    return normId == QLatin1String("com.mitchellh.ghostty") || normId == QLatin1String("ghostty");
}

bool isKnownTerminalDesktopId(const QString& normId) {
    for (const QLatin1StringView cand : kDefaultTerminalDesktopIds) {
        if (normId.compare(cand, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

std::optional<AppMetadata> findFallbackTerminal(const AppLookup& findPinned,
                                                QStringView skipNorm = {}) {
    if (!findPinned) {
        return std::nullopt;
    }
    for (const QLatin1StringView cand : kDefaultTerminalDesktopIds) {
        if (!skipNorm.isEmpty() && cand.compare(skipNorm, Qt::CaseInsensitive) == 0) {
            continue;
        }
        if (auto info = safeLookup(findPinned, QString(cand))) {
            return info;
        }
    }
    return std::nullopt;
}

QStringList dedupePinnedIds(const QStringList& ids) {
    QStringList out;
    out.reserve(ids.size());
    std::unordered_set<QString> seen;
    for (const QString& raw : ids) {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty()) continue;
        const QString key = normalizeAppId(trimmed);
        if (key.isEmpty() || !seen.insert(key).second) continue;
        out.push_back(key == kDockAppsPinToken ? QString(kDockAppsPinToken) : trimmed);
    }
    return out;
}

} // namespace

QStringList resolveInstalledPinnedIds(const QStringList& rawPins,
                                      const AppLookup& findPinned) {
    QStringList out;
    if (!findPinned || rawPins.isEmpty()) {
        return out;
    }

    struct ResolvedPin {
        QString norm;
        bool isAppsToken = false;
        std::optional<AppMetadata> meta;
    };

    std::vector<ResolvedPin> resolved;
    resolved.reserve(static_cast<std::size_t>(rawPins.size()));
    bool hasExplicitInstalledTerminal = false;

    for (const QString& raw : rawPins) {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty()) continue;
        const QString norm = normalizeAppId(trimmed);
        if (norm == kDockAppsPinToken) {
            resolved.push_back({norm, true, std::nullopt});
            continue;
        }
        auto info = safeLookup(findPinned, trimmed);
        if (info.has_value() && isKnownTerminalDesktopId(norm)) {
            hasExplicitInstalledTerminal = true;
        }
        resolved.push_back({norm, false, std::move(info)});
    }

    out.reserve(static_cast<qsizetype>(resolved.size()));
    std::unordered_set<QString> seen;
    for (const ResolvedPin& item : resolved) {
        if (item.isAppsToken) {
            if (seen.insert(item.norm).second) {
                out.push_back(QString(kDockAppsPinToken));
            }
            continue;
        }
        if (item.meta.has_value()) {
            const QString ck = normalizeAppId(item.meta->appId);
            if (!ck.isEmpty() && seen.insert(ck).second) {
                out.push_back(item.meta->appId);
            }
            continue;
        }
        if (isDefaultTerminalPin(item.norm) && !hasExplicitInstalledTerminal) {
            if (const auto fallback = findFallbackTerminal(findPinned, item.norm)) {
                const QString ck = normalizeAppId(fallback->appId);
                if (!ck.isEmpty() && seen.insert(ck).second) {
                    out.push_back(fallback->appId);
                }
            }
        }
    }
    return out;
}

QStringList reorderPinnedIds(const QStringList& pinnedOrder,
                             const QStringList& visiblePinnedIds,
                             int fromIndex,
                             int toIndex,
                             bool draggingTailApps) {
    QStringList vis = dedupePinnedIds(visiblePinnedIds);
    if (fromIndex < 0) return dedupePinnedIds(pinnedOrder);

    if (draggingTailApps) {
        const int clampedTo = std::clamp(toIndex, 0, static_cast<int>(vis.size()));
        vis.removeAll(QString(kDockAppsPinToken));
        const int insertAt = std::clamp(clampedTo, 0, static_cast<int>(vis.size()));
        vis.insert(insertAt, QString(kDockAppsPinToken));
    } else {
        if (fromIndex >= vis.size()) return dedupePinnedIds(pinnedOrder);
        const int clampedTo = std::clamp(toIndex, 0, static_cast<int>(vis.size() - 1));
        if (fromIndex != clampedTo) {
            const QString item = vis.takeAt(fromIndex);
            vis.insert(clampedTo, item);
        }
    }

    QStringList out;
    out.reserve(vis.size() + pinnedOrder.size());
    std::unordered_set<QString> seen;
    for (const QString& id : vis) {
        const QString key = normalizeAppId(id);
        if (!key.isEmpty() && seen.insert(key).second) {
            out.push_back(id);
        }
    }
    for (const QString& id : pinnedOrder) {
        const QString trimmed = id.trimmed();
        if (trimmed.isEmpty()) continue;
        const QString key = normalizeAppId(trimmed);
        if (!key.isEmpty() && seen.insert(key).second) {
            out.push_back(key == kDockAppsPinToken ? QString(kDockAppsPinToken) : trimmed);
        }
    }
    return out;
}

QStringList togglePinnedId(const QStringList& pinnedOrder, const QString& appId) {
    const QString trimmed = appId.trimmed();
    const QString targetKey = normalizeAppId(trimmed);
    if (targetKey.isEmpty()) return dedupePinnedIds(pinnedOrder);

    QStringList out;
    out.reserve(pinnedOrder.size() + 1);
    bool removed = false;
    for (const QString& id : pinnedOrder) {
        if (normalizeAppId(id) == targetKey) {
            removed = true;
            continue;
        }
        if (!id.trimmed().isEmpty()) out.push_back(id.trimmed());
    }
    if (!removed) out.push_back(trimmed);
    return dedupePinnedIds(out);
}

QStringList removeAppsSlotPin(const QStringList& pinnedOrder) {
    QStringList out;
    out.reserve(pinnedOrder.size());
    for (const QString& id : pinnedOrder) {
        if (normalizeAppId(id) == kDockAppsPinToken) continue;
        if (!id.trimmed().isEmpty()) out.push_back(id.trimmed());
    }
    return dedupePinnedIds(out);
}

int computeDockDragTarget(const QVector<double>& pinnedCenters,
                          double draggedCenterX,
                          int dragIndex,
                          bool dragTail) noexcept {
    const int p = static_cast<int>(pinnedCenters.size());
    if (p <= 0) return dragIndex;

    if (dragTail) {
        int tTail = 0;
        for (int j = 0; j < p; ++j) {
            if (pinnedCenters[j] < draggedCenterX) ++tTail;
        }
        return (tTail >= p) ? dragIndex : tTail;
    }

    int t = 0;
    for (int k = 0; k < p - 1; ++k) {
        if (draggedCenterX > 0.5 * (pinnedCenters[k] + pinnedCenters[k + 1])) {
            t = k + 1;
        }
    }
    return t;
}

QVector<DockEntry> reconcile(const QStringList& pinnedIds,
                             const QVector<WindowState>& openWindows,
                             const AppLookup& appLookup) {
    QVector<RunningGroup> runningGroups;
    std::unordered_map<QString, qsizetype> runningIndex;

    for (const WindowState& win : openWindows) {
        const QString rawClass = !win.appClass.isEmpty() ? win.appClass : win.initialClass;
        if (rawClass.trimmed().isEmpty()) {
            continue;
        }
        const auto meta = safeLookup(appLookup, rawClass);
        const QString canonicalId = (meta && !meta->appId.isEmpty()) ? meta->appId : rawClass;
        const QString key = normalizeAppId(canonicalId);
        if (key.isEmpty()) {
            continue;
        }

        if (const auto it = runningIndex.find(key); it != runningIndex.end()) {
            auto& group = runningGroups[it->second];
            if (!win.address.isEmpty() && !group.addresses.contains(win.address)) {
                group.addresses.push_back(win.address);
            }
        } else {
            RunningGroup group;
            group.key = key;
            group.rawAppId = canonicalId;
            group.fallbackTitle = !win.title.isEmpty() ? win.title : rawClass;
            group.meta = meta;
            if (!win.address.isEmpty()) {
                group.addresses.push_back(win.address);
            }
            runningIndex.emplace(key, runningGroups.size());
            runningGroups.push_back(std::move(group));
        }
    }

    QVector<DockEntry> result;
    result.reserve(pinnedIds.size() + runningGroups.size());
    std::unordered_set<QString> seenKeys;

    for (const QString& pinId : pinnedIds) {
        if (pinId.trimmed().isEmpty() || normalizeAppId(pinId) == kDockAppsPinToken) {
            continue;
        }
        const auto meta = safeLookup(appLookup, pinId);
        const QString canonicalId = (meta && !meta->appId.isEmpty()) ? meta->appId : pinId.trimmed();
        const QString key = normalizeAppId(canonicalId);
        if (key.isEmpty() || !seenKeys.insert(key).second) {
            continue;
        }

        DockEntry entry;
        entry.appId = canonicalId;
        entry.title = (meta && !meta->title.isEmpty()) ? meta->title : canonicalId;
        entry.iconName = (meta && !meta->iconName.isEmpty()) ? meta->iconName : key;
        entry.exec = meta ? meta->exec : QString{};
        entry.pinned = true;

        if (const auto it = runningIndex.find(key); it != runningIndex.end()) {
            const RunningGroup& group = runningGroups[it->second];
            entry.running = true;
            entry.windowAddresses = group.addresses;
            entry.windowCount = static_cast<int>(group.addresses.size());
        }

        result.push_back(std::move(entry));
    }

    for (const RunningGroup& group : runningGroups) {
        if (!seenKeys.insert(group.key).second) {
            continue;
        }
        DockEntry entry;
        entry.appId = group.rawAppId;
        entry.title = (group.meta && !group.meta->title.isEmpty()) ? group.meta->title
                                                                   : group.fallbackTitle;
        entry.iconName = (group.meta && !group.meta->iconName.isEmpty()) ? group.meta->iconName
                                                                         : group.key;
        entry.exec = group.meta ? group.meta->exec : QString{};
        entry.pinned = false;
        entry.running = true;
        entry.windowAddresses = group.addresses;
        entry.windowCount = static_cast<int>(group.addresses.size());
        result.push_back(std::move(entry));
    }

    return result;
}

double computeMagnifiedLayout(int count,
                              double hoverX,
                              bool hovering,
                              const DockLayoutMetrics& m,
                              QVector<SlotGeometry>& outSlots) noexcept {
    if (count <= 0) {
        outSlots.clear();
        return 0.0;
    }

    outSlots.resize(count);
    const double iconSize = m.iconSize > 0.0 ? m.iconSize : 0.0;
    const double spacing = m.spacing > 0.0 ? m.spacing : 0.0;
    const double padX = m.padX > 0.0 ? m.padX : 0.0;
    const double maxScale = m.maxScale > 1.0 ? m.maxScale : 1.0;
    const bool applyMag = hovering && maxScale > 1.0 && m.magRange > 0.0;
    const double step = iconSize + spacing;

    double cursor = padX;
    for (int i = 0; i < count; ++i) {
        double scale = 1.0;
        if (applyMag) {
            const double restCenter = padX + static_cast<double>(i) * step + 0.5 * iconSize;
            const double dist = std::abs(hoverX - restCenter);
            if (dist < m.magRange) {
                const double factor = 0.5 * (1.0 + std::cos(std::numbers::pi * dist / m.magRange));
                scale = 1.0 + (maxScale - 1.0) * factor;
            }
        }

        const double size = iconSize * scale;
        outSlots[i] = SlotGeometry{
            .centerX = cursor + 0.5 * size,
            .size = size,
            .scale = scale,
            .liftY = 0.5 * (size - iconSize),
        };
        cursor += size;
        if (i + 1 < count) {
            cursor += spacing;
        }
    }

    return cursor + padX;
}

DockLayoutResult computeMagnifiedLayout(int count,
                                        double hoverX,
                                        bool hovering,
                                        const DockLayoutMetrics& m) {
    DockLayoutResult result;
    result.capsuleWidth = computeMagnifiedLayout(count, hoverX, hovering, m, result.geometries);
    return result;
}

int hitTestSlot(const QVector<SlotGeometry>& geometries, double localX) noexcept {
    for (qsizetype i = 0; i < geometries.size(); ++i) {
        const double half = 0.5 * geometries[i].size;
        if (localX >= geometries[i].centerX - half && localX <= geometries[i].centerX + half) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool dockOwnsWindow(QStringView dockMonitor,
                    QStringView windowMonitor,
                    QStringView configuredMonitor,
                    bool onlyScreen) noexcept {
    if (!dockMonitor.isEmpty() && windowMonitor == dockMonitor) return true;
    if (!configuredMonitor.isEmpty() && dockMonitor == configuredMonitor) return true;
    if (onlyScreen && windowMonitor.isEmpty()) return true;
    return false;
}

DockMinimizeRectPlan planDockMinimizeRects(
    const QVector<DockMinimizeRectEntry>& entries,
    const std::function<bool(const QString& address)>& ownsAddress,
    const QVector<DockMinimizeRectTarget>& previous) {
    DockMinimizeRectPlan out;

    auto findIndex = [](const QVector<DockMinimizeRectTarget>& list, const QString& addr) -> qsizetype {
        for (qsizetype i = 0; i < list.size(); ++i) {
            if (list[i].address == addr) return i;
        }
        return -1;
    };

    for (const DockMinimizeRectEntry& entry : entries) {
        if (entry.rect.width() <= 0 || entry.rect.height() <= 0) continue;
        for (const QString& addr : entry.addresses) {
            if (addr.isEmpty()) continue;
            if (ownsAddress && !ownsAddress(addr)) continue;
            const DockMinimizeRectTarget target{addr, entry.rect};
            if (const qsizetype idx = findIndex(out.wanted, addr); idx >= 0) {
                out.wanted[idx] = target;
            } else {
                out.wanted.push_back(target);
            }
        }
    }

    for (const DockMinimizeRectTarget& desired : out.wanted) {
        const qsizetype oldIdx = findIndex(previous, desired.address);
        if (oldIdx < 0 || previous[oldIdx].rect != desired.rect) {
            out.toSet.push_back(desired);
        }
    }

    for (const DockMinimizeRectTarget& old : previous) {
        if (findIndex(out.wanted, old.address) < 0) {
            out.toClear.push_back(old.address);
        }
    }

    return out;
}

DockModel::DockModel(QObject* parent)
    : QObject(parent) {}

void DockModel::setAppLookup(AppLookup lookup) {
    m_appLookup = std::move(lookup);
    rebuild();
}

void DockModel::setPinnedIds(const QStringList& pinnedIds) {
    if (m_pinnedIds == pinnedIds) {
        return;
    }
    m_pinnedIds = pinnedIds;
    rebuild();
}

void DockModel::setOpenWindows(const QVector<WindowState>& windows) {
    m_openWindows = windows;
    rebuild();
}

void DockModel::refreshMetadata() {
    rebuild();
}

void DockModel::rebuild() {
    QVector<DockEntry> next = reconcile(m_pinnedIds, m_openWindows, m_appLookup);
    if (next != m_entries) {
        m_entries = std::move(next);
        emit entriesChanged();
    }
}

} // namespace lerp::shell

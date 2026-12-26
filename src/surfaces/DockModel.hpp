#pragma once

#include "platform/AppCatalog.hpp"
#include "platform/HyprClient.hpp"

#include <QObject>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <functional>
#include <optional>

namespace lerp::shell {

struct DockEntry {
    QString appId;
    QString title;
    QString iconName;
    QString exec;
    bool pinned = false;
    bool running = false;
    int windowCount = 0;
    QStringList windowAddresses;

    bool operator==(const DockEntry&) const = default;
};

using AppLookup = std::function<std::optional<AppMetadata>(const QString& appId)>;

struct DockLayoutMetrics {
    double iconSize = 52.0;
    double maxScale = 1.7;
    double spacing = 6.0;
    double padX = 10.0;
    double magRange = 150.8;
};

struct SlotGeometry {
    double centerX = 0.0;
    double size = 0.0;
    double scale = 1.0;
    double liftY = 0.0;
};

struct DockLayoutResult {
    double capsuleWidth = 0.0;
    QVector<SlotGeometry> geometries;
};

inline constexpr QLatin1StringView kDockAppsPinToken("__apps");

// Ordered fallback list of terminal emulator desktop IDs used when the default
// terminal pin ("com.mitchellh.ghostty" / "ghostty") is not installed.
inline constexpr std::array<QLatin1StringView, 12> kDefaultTerminalDesktopIds{{
    QLatin1StringView("com.mitchellh.ghostty"),
    QLatin1StringView("ghostty"),
    QLatin1StringView("org.gnome.Console"),
    QLatin1StringView("org.gnome.Terminal"),
    QLatin1StringView("kitty"),
    QLatin1StringView("foot"),
    QLatin1StringView("org.codeberg.dnkl.foot"),
    QLatin1StringView("Alacritty"),
    QLatin1StringView("alacritty"),
    QLatin1StringView("wezterm"),
    QLatin1StringView("konsole"),
    QLatin1StringView("xfce4-terminal"),
}};

inline constexpr std::array<QLatin1StringView, 4> kDefaultDockPinnedIds{{
    QLatin1StringView("org.lerp.Files"),
    QLatin1StringView("com.mitchellh.ghostty"),
    QLatin1StringView("firefox"),
    QLatin1StringView("org.lerp.Settings"),
}};

// Resolves raw pinned desktop IDs against installed .desktop entries.
// Preserves the "__apps" placement token and deduplicates canonically.
// When a default terminal pin ("com.mitchellh.ghostty" / "ghostty") is not
// installed, substitutes the first installed terminal from
// kDefaultTerminalDesktopIds (unless another terminal from that list is
// already explicitly pinned and installed).
[[nodiscard]] QStringList resolveInstalledPinnedIds(const QStringList& rawPins,
                                                    const AppLookup& findPinned);

// Reorders the pinned list in-place while preserving unseen entries.
// Supports both pinned-to-pinned moves and dragging "__apps" from tail into the pinned prefix.
// Preserves unseen entries from `pinnedOrder` at the end and deduplicates case-insensitively.
[[nodiscard]] QStringList reorderPinnedIds(const QStringList& pinnedOrder,
                                           const QStringList& visiblePinnedIds,
                                           int fromIndex,
                                           int toIndex,
                                           bool draggingTailApps = false);

// Adds `appId` if absent, or removes matching entry if already pinned.
[[nodiscard]] QStringList togglePinnedId(const QStringList& pinnedOrder, const QString& appId);

// Removes the "__apps" placement token so Apps returns to its default tail position.
[[nodiscard]] QStringList removeAppsSlotPin(const QStringList& pinnedOrder);

// Computes the target drop slot index in [0, pinnedCount-1] (or `dragIndex` when dragging
// the Apps slot from tail past the pinned prefix) using visual centers from magnification curve.
[[nodiscard]] int computeDockDragTarget(const QVector<double>& pinnedCenters,
                                        double draggedCenterX,
                                        int dragIndex,
                                        bool dragTail) noexcept;

[[nodiscard]] QVector<DockEntry> reconcile(const QStringList& pinnedIds,
                                           const QVector<WindowState>& openWindows,
                                           const AppLookup& appLookup = {});

// Pure O(N) raised-cosine macOS magnification layout. Reusing outSlots avoids heap allocations.
[[nodiscard]] double computeMagnifiedLayout(int count,
                                            double hoverX,
                                            bool hovering,
                                            const DockLayoutMetrics& m,
                                            QVector<SlotGeometry>& outSlots) noexcept;

[[nodiscard]] DockLayoutResult computeMagnifiedLayout(int count,
                                                      double hoverX,
                                                      bool hovering,
                                                      const DockLayoutMetrics& m);

[[nodiscard]] int hitTestSlot(const QVector<SlotGeometry>& geometries, double localX) noexcept;

struct DockMinimizeRectTarget {
    QString address;
    QRect rect;

    bool operator==(const DockMinimizeRectTarget&) const = default;
};

struct DockMinimizeRectEntry {
    QStringList addresses;
    QRect rect;
};

struct DockMinimizeRectPlan {
    QVector<DockMinimizeRectTarget> toSet;
    QStringList toClear;
    QVector<DockMinimizeRectTarget> wanted;
};

// Matches DockRects.owns: a dock owns windows on its monitor, all windows when
// pinned to a single monitor, or windows with no monitor yet on a single screen.
[[nodiscard]] bool dockOwnsWindow(QStringView dockMonitor,
                                  QStringView windowMonitor,
                                  QStringView configuredMonitor,
                                  bool onlyScreen) noexcept;

// Diffs desired per-window minimize target rects (later entries win) against previous.
[[nodiscard]] DockMinimizeRectPlan planDockMinimizeRects(
    const QVector<DockMinimizeRectEntry>& entries,
    const std::function<bool(const QString& address)>& ownsAddress,
    const QVector<DockMinimizeRectTarget>& previous);

class DockModel : public QObject {
    Q_OBJECT

public:
    explicit DockModel(QObject* parent = nullptr);

    void setAppLookup(AppLookup lookup);
    void setPinnedIds(const QStringList& pinnedIds);
    void setOpenWindows(const QVector<WindowState>& windows);
    void refreshMetadata();

    [[nodiscard]] const QVector<DockEntry>& entries() const noexcept { return m_entries; }
    [[nodiscard]] const QStringList& pinnedIds() const noexcept { return m_pinnedIds; }

signals:
    void entriesChanged();

private:
    void rebuild();

    AppLookup m_appLookup;
    QStringList m_pinnedIds;
    QVector<WindowState> m_openWindows;
    QVector<DockEntry> m_entries;
};

} // namespace lerp::shell

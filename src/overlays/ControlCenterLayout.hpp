#pragma once

#include "plugins/PluginTypes.hpp"

#include <QColor>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QVector>

#include <functional>
#include <optional>
#include <utility>

namespace lerp::shell {

struct ControlCategory {
    QString id;
    QString label;
    QString glyph;
    QColor c1;
    QColor c2;
};

struct ControlSize {
    int w = 1;
    int h = 1;

    constexpr bool operator==(const ControlSize& o) const noexcept = default;
};

struct ControlSpec {
    QString id;
    QString label;
    QString glyph;
    QString category;
    int defaultW = 1;
    int defaultH = 1;
    QVector<ControlSize> sizes;
    bool isSlider = false;
};

struct ParsedControlEntry {
    QString id;
    int w = 1;
    int h = 1;
    bool hasPos = false;
    int col = 0;
    int row = 0;
};

struct PlacedControl {
    QString id;
    int col = 0;
    int row = 0;
    int w = 1;
    int h = 1;
    qreal y = 0.0;
    qreal hpx = 64.0;
};

struct ControlLayoutPlan {
    QVector<PlacedControl> items;
    int rows = 0;
    qreal total = 0.0;
};

namespace cc_layout {

inline constexpr int kCols = 4;
inline constexpr qreal kCell = 64.0;
inline constexpr qreal kGap = 12.0;
inline constexpr qreal kStep = kCell + kGap;

using VisibilityFilter = std::function<bool(const QString&)>;

[[nodiscard]] const QVector<ControlCategory>& categories();
[[nodiscard]] const QVector<ControlSpec>& builtInSpecs();
[[nodiscard]] QStringList defaultControls();

[[nodiscard]] QString pluginControlId(const QString& pluginId);
[[nodiscard]] bool isPluginControlId(QStringView id) noexcept;
[[nodiscard]] QString pluginIdOf(QStringView id);
[[nodiscard]] ControlSpec makePluginSpec(const plugin::ControlTileState& tile);

[[nodiscard]] QString entryId(const QString& entry);
[[nodiscard]] const ControlSpec* findDef(const QString& id,
                                         const QVector<ControlSpec>& extraSpecs = {});
[[nodiscard]] ControlSize allowedSize(const ControlSpec* def, int w, int h);
[[nodiscard]] QString sizeLabel(int w, int h);
[[nodiscard]] qreal cornerRadiusFor(const QString& id,
                                    int w,
                                    int h,
                                    const QVector<ControlSpec>& extraSpecs = {}) noexcept;
[[nodiscard]] QRectF tileRectFor(int col, int row, int w, int h) noexcept;

[[nodiscard]] std::optional<ParsedControlEntry> parseEntry(const QString& entry,
                                                           const QVector<ControlSpec>& extraSpecs = {});
[[nodiscard]] QString formatEntry(const QString& id,
                                  int w,
                                  int h,
                                  int col,
                                  int row,
                                  bool hasPos,
                                  const QVector<ControlSpec>& extraSpecs = {});

[[nodiscard]] ControlLayoutPlan layout(const QStringList& entries,
                                       qreal cellH = kCell,
                                       qreal gap = kGap,
                                       qreal sliderGap = kGap,
                                       const QVector<ControlSpec>& extraSpecs = {});

[[nodiscard]] int indexOfControl(const QStringList& controls, const QString& id);
[[nodiscard]] bool hasAnyPos(const QStringList& controls);

[[nodiscard]] QStringList compactEmptyRows(const QStringList& controls,
                                           const VisibilityFilter& visibleFilter = {},
                                           const QVector<ControlSpec>& extraSpecs = {});

[[nodiscard]] std::optional<QStringList> moveTo(const QStringList& controls,
                                                const QString& id,
                                                int targetCol,
                                                int targetRow,
                                                const VisibilityFilter& visibleFilter = {},
                                                const QVector<ControlSpec>& extraSpecs = {});

[[nodiscard]] ControlSize nearestSize(const QString& id,
                                      qreal desiredCols,
                                      qreal desiredRows,
                                      const QVector<ControlSpec>& extraSpecs = {});

[[nodiscard]] std::optional<QStringList> setSize(const QStringList& controls,
                                                 const QString& id,
                                                 int newW,
                                                 int newH,
                                                 const VisibilityFilter& visibleFilter = {},
                                                 const QVector<ControlSpec>& extraSpecs = {});

[[nodiscard]] std::optional<QStringList> resize(const QStringList& controls,
                                                const QString& id,
                                                const VisibilityFilter& visibleFilter = {},
                                                const QVector<ControlSpec>& extraSpecs = {});

[[nodiscard]] std::optional<QStringList> add(const QStringList& controls,
                                             const QString& id,
                                             const VisibilityFilter& visibleFilter = {},
                                             const QVector<ControlSpec>& extraSpecs = {});

[[nodiscard]] std::optional<QStringList> addAt(const QStringList& controls,
                                               const QString& id,
                                               int targetCol,
                                               int targetRow,
                                               const VisibilityFilter& visibleFilter = {},
                                               const QVector<ControlSpec>& extraSpecs = {});

[[nodiscard]] QStringList remove(const QStringList& controls,
                                 const QString& id,
                                 const VisibilityFilter& visibleFilter = {},
                                 const QVector<ControlSpec>& extraSpecs = {});

} // namespace cc_layout

} // namespace lerp::shell

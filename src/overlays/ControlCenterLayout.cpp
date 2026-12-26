#include "overlays/ControlCenterLayout.hpp"

#include <QRegularExpression>

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace lerp::shell::cc_layout {

namespace {

using OccGrid = QVector<std::array<bool, kCols>>;

bool occFree(const OccGrid& occ, int r, int c, int w, int h) {
    if (c < 0 || r < 0 || c + w > kCols) return false;
    for (int y = r; y < r + h; ++y) {
        if (y >= occ.size()) continue;
        for (int x = c; x < c + w; ++x) {
            if (occ[y][static_cast<std::size_t>(x)]) return false;
        }
    }
    return true;
}

void occMark(OccGrid& occ, int r, int c, int w, int h) {
    if (r + h > occ.size()) occ.resize(r + h, std::array<bool, kCols>{false, false, false, false});
    for (int y = r; y < r + h; ++y) {
        for (int x = c; x < c + w; ++x) {
            if (x >= 0 && x < kCols) occ[y][static_cast<std::size_t>(x)] = true;
        }
    }
}

struct GridSlot {
    int col = 0;
    int row = 0;
};

GridSlot findFirstFree(const OccGrid& occ, int w, int h, int startRow = 0, int startCol = 0) {
    const int sr = std::max(0, startRow);
    const int sc = std::max(0, startCol);
    for (int r = sr;; ++r) {
        const int c0 = (r == sr) ? sc : 0;
        for (int c = c0; c + w <= kCols; ++c) {
            if (occFree(occ, r, c, w, h)) return {c, r};
        }
    }
}

GridSlot findNearestFree(const OccGrid& occ, int w, int h, int prefCol, int prefRow) {
    bool found = false;
    GridSlot best{0, 0};
    double bestScore = 1e18;
    const int maxR = std::max(static_cast<int>(occ.size()) + 2, prefRow + 4);
    for (int r = 0; r <= maxR; ++r) {
        for (int c = 0; c + w <= kCols; ++c) {
            if (!occFree(occ, r, c, w, h)) continue;
            const double dc = static_cast<double>(c - prefCol);
            const double dr = static_cast<double>(r - prefRow);
            const double score = dr * dr * 4.0 + dc * dc + (r < prefRow ? 0.25 : 0.0);
            if (score < bestScore) {
                bestScore = score;
                best = {c, r};
                found = true;
            }
        }
    }
    return found ? best : findFirstFree(occ, w, h, 0, 0);
}

bool rectsOverlap(const PlacedControl& a, const PlacedControl& b) noexcept {
    return a.col < b.col + b.w && a.col + a.w > b.col
        && a.row < b.row + b.h && a.row + a.h > b.row;
}

QStringView cleanIdView(QStringView entry) noexcept {
    const QStringView s = entry.trimmed();
    const qsizetype c = s.indexOf(u':');
    const qsizetype a = s.indexOf(u'@');
    const qsizetype i = (c >= 0 && a >= 0) ? std::min(c, a) : (c >= 0 ? c : a);
    return (i >= 0) ? s.left(i) : s;
}

struct ResolvedVisible {
    QStringList vis;
    QStringList hidden;
    ControlLayoutPlan plan;
};

ResolvedVisible resolveVisible(const QStringList& controls,
                               const VisibilityFilter& visibleFilter,
                               const QVector<ControlSpec>& extraSpecs) {
    ResolvedVisible rv;
    for (const QString& entry : controls) {
        const QString cid = entryId(entry);
        if ((!visibleFilter || visibleFilter(cid)) && findDef(cid, extraSpecs) != nullptr) {
            rv.vis.push_back(entry);
        } else {
            rv.hidden.push_back(entry);
        }
    }
    rv.plan = layout(rv.vis, kCell, kGap, kGap, extraSpecs);
    return rv;
}

QStringList serializeWithHidden(QVector<PlacedControl> items,
                                const QStringList& hidden,
                                const QVector<ControlSpec>& extraSpecs) {
    std::stable_sort(items.begin(), items.end(), [](const PlacedControl& a, const PlacedControl& b) {
        return a.row != b.row ? a.row < b.row : a.col < b.col;
    });
    QStringList out;
    out.reserve(items.size() + hidden.size());
    for (const PlacedControl& it : items) {
        out.push_back(formatEntry(it.id, it.w, it.h, it.col, it.row, true, extraSpecs));
    }
    for (const QString& h : hidden) {
        out.push_back(h);
    }
    return out;
}

QVector<PlacedControl> placeLocked(const QVector<PlacedControl>& items,
                                   const PlacedControl& lockedItem,
                                   const PlacedControl* oldRect) {
    OccGrid occ;
    occMark(occ, lockedItem.row, lockedItem.col, lockedItem.w, lockedItem.h);

    QVector<PlacedControl> result;
    result.reserve(items.size() + 1);
    result.push_back(lockedItem);

    QVector<PlacedControl> colliding;
    QVector<PlacedControl> staying;
    for (const PlacedControl& it : items) {
        if (it.id == lockedItem.id) continue;
        if (rectsOverlap(it, lockedItem)) colliding.push_back(it);
        else staying.push_back(it);
    }

    for (const PlacedControl& st : staying) {
        occMark(occ, st.row, st.col, st.w, st.h);
        result.push_back(st);
    }

    if (oldRect && colliding.size() == 1) {
        const PlacedControl& other = colliding[0];
        const int swapCol = std::clamp(oldRect->col, 0, kCols - other.w);
        const int swapRow = std::max(0, oldRect->row);
        if (occFree(occ, swapRow, swapCol, other.w, other.h)) {
            occMark(occ, swapRow, swapCol, other.w, other.h);
            PlacedControl moved = other;
            moved.col = swapCol;
            moved.row = swapRow;
            result.push_back(moved);
            return result;
        }
    }

    std::stable_sort(colliding.begin(), colliding.end(), [](const PlacedControl& a, const PlacedControl& b) {
        return a.row != b.row ? a.row < b.row : a.col < b.col;
    });

    for (const PlacedControl& colItem : colliding) {
        GridSlot slot;
        const int clampedOldCol = oldRect ? std::clamp(oldRect->col, 0, kCols - colItem.w) : 0;
        if (oldRect && occFree(occ, oldRect->row, clampedOldCol, colItem.w, colItem.h)) {
            slot = {clampedOldCol, oldRect->row};
        } else {
            slot = findNearestFree(occ, colItem.w, colItem.h, colItem.col, colItem.row);
        }
        occMark(occ, slot.row, slot.col, colItem.w, colItem.h);
        PlacedControl moved = colItem;
        moved.col = slot.col;
        moved.row = slot.row;
        result.push_back(moved);
    }

    return result;
}

} // namespace

const QVector<ControlCategory>& categories() {
    static const QVector<ControlCategory> kCats = {
        {QStringLiteral("all"), QStringLiteral("All Controls"), QStringLiteral("cc"), QColor(0x8E, 0x8E, 0x93), QColor(0x63, 0x63, 0x66)},
        {QStringLiteral("connectivity"), QStringLiteral("Connectivity"), QStringLiteral("wifi"), QColor(0x4F, 0xA8, 0xFF), QColor(0x0A, 0x6C, 0xFF)},
        {QStringLiteral("display"), QStringLiteral("Display & Brightness"), QStringLiteral("sun"), QColor(0x4F, 0xA8, 0xFF), QColor(0x0A, 0x6C, 0xFF)},
        {QStringLiteral("focus"), QStringLiteral("Focus"), QStringLiteral("moon"), QColor(0x7D, 0x7A, 0xFF), QColor(0x5E, 0x5C, 0xE6)},
        {QStringLiteral("sound"), QStringLiteral("Sound"), QStringLiteral("speaker"), QColor(0xFF, 0x64, 0x82), QColor(0xFF, 0x2D, 0x55)},
        {QStringLiteral("media"), QStringLiteral("Now Playing"), QStringLiteral("note"), QColor(0xFF, 0x64, 0x82), QColor(0xFF, 0x2D, 0x55)},
        {QStringLiteral("capture"), QStringLiteral("Screen & Capture"), QStringLiteral("monitor"), QColor(0x8E, 0x8E, 0x93), QColor(0x63, 0x63, 0x66)},
        {QStringLiteral("gaming"), QStringLiteral("Gaming"), QStringLiteral("gamepad"), QColor(0x4C, 0xD9, 0x64), QColor(0x28, 0xCD, 0x41)},
        {QStringLiteral("plugins"), QStringLiteral("Plugins"), QStringLiteral("bolt"), QColor(0xC7, 0x7D, 0xFF), QColor(0xAF, 0x52, 0xDE)},
    };
    return kCats;
}

const QVector<ControlSpec>& builtInSpecs() {
    static const QVector<ControlSize> kToggleSizes = {{1, 1}, {2, 1}, {2, 2}};
    static const QVector<ControlSize> kMediaSizes = {{2, 2}, {4, 1}, {4, 2}};
    static const QVector<ControlSize> kSliderSizes = {{4, 1}, {2, 1}, {1, 2}};

    static const QVector<ControlSpec> kSpecs = {
        {QStringLiteral("wifi"), QStringLiteral("Wi-Fi"), QStringLiteral("wifi"), QStringLiteral("connectivity"), 2, 1, kToggleSizes, false},
        {QStringLiteral("bluetooth"), QStringLiteral("Bluetooth"), QStringLiteral("bluetooth"), QStringLiteral("connectivity"), 2, 1, kToggleSizes, false},
        {QStringLiteral("airplane"), QStringLiteral("Airplane Mode"), QStringLiteral("airplane"), QStringLiteral("connectivity"), 1, 1, kToggleSizes, false},
        {QStringLiteral("focus"), QStringLiteral("Do Not Disturb"), QStringLiteral("moon"), QStringLiteral("focus"), 2, 1, kToggleSizes, false},
        {QStringLiteral("nightshift"), QStringLiteral("Night Shift"), QStringLiteral("nightshift"), QStringLiteral("display"), 1, 1, kToggleSizes, false},
        {QStringLiteral("keepawake"), QStringLiteral("Keep Awake"), QStringLiteral("coffee"), QStringLiteral("display"), 1, 1, kToggleSizes, false},
        {QStringLiteral("darkmode"), QStringLiteral("Dark Mode"), QStringLiteral("contrast"), QStringLiteral("display"), 1, 1, kToggleSizes, false},
        {QStringLiteral("gaming"), QStringLiteral("Game Mode"), QStringLiteral("gamepad"), QStringLiteral("gaming"), 2, 1, kToggleSizes, false},
        {QStringLiteral("record"), QStringLiteral("Record Screen"), QStringLiteral("record"), QStringLiteral("capture"), 2, 1, kToggleSizes, false},
        {QStringLiteral("capture"), QStringLiteral("Capture Screen"), QStringLiteral("monitor"), QStringLiteral("capture"), 2, 1, kToggleSizes, false},
        {QStringLiteral("capture_sel"), QStringLiteral("Capture Selection"), QStringLiteral("photo"), QStringLiteral("capture"), 2, 1, kToggleSizes, false},
        {QStringLiteral("nowplaying"), QStringLiteral("Now Playing"), QStringLiteral("note"), QStringLiteral("media"), 2, 2, kMediaSizes, false},
        {QStringLiteral("display"), QStringLiteral("Display"), QStringLiteral("sun"), QStringLiteral("display"), 4, 1, kSliderSizes, true},
        {QStringLiteral("sound"), QStringLiteral("Sound"), QStringLiteral("speaker"), QStringLiteral("sound"), 4, 1, kSliderSizes, true},
    };
    return kSpecs;
}

QStringList defaultControls() {
    return {
        QStringLiteral("wifi"),
        QStringLiteral("nowplaying"),
        QStringLiteral("bluetooth"),
        QStringLiteral("record"),
        QStringLiteral("airplane"),
        QStringLiteral("keepawake"),
        QStringLiteral("darkmode"),
        QStringLiteral("nightshift"),
        QStringLiteral("focus"),
        QStringLiteral("display"),
        QStringLiteral("sound"),
    };
}

QString pluginControlId(const QString& pluginId) {
    return QStringLiteral("plugin/") + pluginId;
}

bool isPluginControlId(QStringView id) noexcept {
    return cleanIdView(id).startsWith(QLatin1StringView("plugin/"));
}

QString pluginIdOf(QStringView id) {
    const QStringView clean = cleanIdView(id);
    return clean.startsWith(QLatin1StringView("plugin/")) ? clean.mid(7).toString() : QString();
}

ControlSpec makePluginSpec(const plugin::ControlTileState& tile) {
    static const QVector<ControlSize> kToggleSizes = {{1, 1}, {2, 1}, {2, 2}};
    static const QVector<ControlSize> kSliderSizes = {{4, 1}, {2, 1}, {1, 2}};
    static const QRegularExpression kSizeRe(QStringLiteral("^(\\d+)x(\\d+)$"));

    const bool slider = (tile.kind == QLatin1String("slider"));
    ControlSpec spec;
    spec.id = pluginControlId(tile.pluginId);
    spec.label = tile.title.isEmpty() ? tile.pluginId : tile.title;
    spec.glyph = tile.icon.isEmpty() ? QStringLiteral("bolt") : tile.icon;
    spec.category = QStringLiteral("plugins");
    spec.isSlider = slider;

    if (slider) {
        spec.defaultW = 4;
        spec.defaultH = 1;
        spec.sizes = kSliderSizes;
    } else {
        spec.defaultW = 2;
        spec.defaultH = 1;
        spec.sizes = kToggleSizes;
        if (const QRegularExpressionMatch m = kSizeRe.match(tile.size.trimmed()); m.hasMatch()) {
            const int w = std::clamp(m.captured(1).toInt(), 1, kCols);
            const int h = std::clamp(m.captured(2).toInt(), 1, 2);
            const ControlSize snapped = allowedSize(&spec, w, h);
            spec.defaultW = snapped.w;
            spec.defaultH = snapped.h;
        }
    }
    return spec;
}

QString entryId(const QString& entry) {
    return cleanIdView(entry).toString();
}

const ControlSpec* findDef(const QString& id, const QVector<ControlSpec>& extraSpecs) {
    const QStringView clean = cleanIdView(id);
    for (const ControlSpec& spec : extraSpecs) {
        if (spec.id == clean) return &spec;
    }
    for (const ControlSpec& spec : builtInSpecs()) {
        if (spec.id == clean) return &spec;
    }
    return nullptr;
}

ControlSize allowedSize(const ControlSpec* def, int w, int h) {
    if (!def) return {w, h};
    if (def->sizes.isEmpty()) return {def->defaultW, def->defaultH};
    for (const ControlSize& s : def->sizes) {
        if (s.w == w && s.h == h) return s;
    }
    return {def->defaultW, def->defaultH};
}

QString sizeLabel(int w, int h) {
    if (w == 1 && h == 1) return QStringLiteral("Small");
    if (w == 2 && h == 1) return QStringLiteral("Medium");
    if (w == 2 && h == 2) return QStringLiteral("Large");
    if (w == 4 && h == 1) return QStringLiteral("Wide");
    if (w == 4 && h == 2) return QStringLiteral("Extra Large");
    if (w == 1 && h == 2) return QStringLiteral("Tall");
    return QStringLiteral("%1×%2").arg(w).arg(h);
}

qreal cornerRadiusFor(const QString& id, int w, int h, const QVector<ControlSpec>& extraSpecs) noexcept {
    const QStringView clean = cleanIdView(id);
    if (clean == QLatin1StringView("nowplaying")) {
        return (w == 4 && h == 1) ? 26.0 : 28.0;
    }
    if (clean == QLatin1StringView("display") || clean == QLatin1StringView("sound")) {
        return (w == 4 && h == 1) ? 26.0 : 32.0;
    }
    for (const ControlSpec& spec : extraSpecs) {
        if (spec.id == clean) {
            if (spec.isSlider) return (w == 4 && h == 1) ? 26.0 : 32.0;
            break;
        }
    }
    return (w > 1 && h > 1) ? 28.0 : 32.0;
}

QRectF tileRectFor(int col, int row, int w, int h) noexcept {
    const qreal x = static_cast<qreal>(col) * kStep;
    const qreal y = static_cast<qreal>(row) * kStep;
    const qreal pw = static_cast<qreal>(w) * kCell + static_cast<qreal>(std::max(0, w - 1)) * kGap;
    const qreal ph = static_cast<qreal>(h) * kCell + static_cast<qreal>(std::max(0, h - 1)) * kGap;
    return QRectF(x, y, pw, ph);
}

std::optional<ParsedControlEntry> parseEntry(const QString& entry,
                                             const QVector<ControlSpec>& extraSpecs) {
    static const QRegularExpression kSizeRe(QStringLiteral("^(\\d+)x(\\d+)$"));
    static const QRegularExpression kPosRe(QStringLiteral("^(\\d+),(\\d+)$"));

    const QString s = entry.trimmed();
    if (s.isEmpty()) return std::nullopt;

    const qsizetype colon = s.indexOf(u':');
    const qsizetype at = s.indexOf(u'@');
    const qsizetype idEnd = (colon >= 0 && at >= 0) ? std::min(colon, at) : (colon >= 0 ? colon : at);
    const QString clean = idEnd >= 0 ? s.left(idEnd) : s;
    const ControlSpec* def = findDef(clean, extraSpecs);
    if (!def) return std::nullopt;

    ParsedControlEntry out;
    out.id = def->id;
    out.w = def->defaultW;
    out.h = def->defaultH;

    if (colon >= 0) {
        const QString sizePart = (at > colon) ? s.mid(colon + 1, at - colon - 1) : s.mid(colon + 1);
        if (const QRegularExpressionMatch m = kSizeRe.match(sizePart); m.hasMatch()) {
            const ControlSize snapped = allowedSize(def, m.captured(1).toInt(), m.captured(2).toInt());
            out.w = snapped.w;
            out.h = snapped.h;
        }
    }
    if (at >= 0) {
        const QString posPart = s.mid(at + 1);
        if (const QRegularExpressionMatch pm = kPosRe.match(posPart); pm.hasMatch()) {
            out.hasPos = true;
            out.col = std::clamp(pm.captured(1).toInt(), 0, kCols - out.w);
            out.row = std::max(0, pm.captured(2).toInt());
        }
    }
    return out;
}

QString formatEntry(const QString& id,
                    int w,
                    int h,
                    int col,
                    int row,
                    bool hasPos,
                    const QVector<ControlSpec>& extraSpecs) {
    const QString clean = entryId(id);
    const ControlSpec* def = findDef(clean, extraSpecs);
    if (!def) return clean;
    const ControlSize snapped = allowedSize(def, w, h);
    if (hasPos) {
        const int c = std::clamp(col, 0, kCols - snapped.w);
        const int r = std::max(0, row);
        return QStringLiteral("%1:%2x%3@%4,%5").arg(clean).arg(snapped.w).arg(snapped.h).arg(c).arg(r);
    }
    if (snapped.w == def->defaultW && snapped.h == def->defaultH) return clean;
    return QStringLiteral("%1:%2x%3").arg(clean).arg(snapped.w).arg(snapped.h);
}

ControlLayoutPlan layout(const QStringList& entries,
                         qreal cellH,
                         qreal gap,
                         qreal sliderGap,
                         const QVector<ControlSpec>& extraSpecs) {
    OccGrid occ;
    QVector<ParsedControlEntry> parsed;
    std::unordered_set<QString> seen;

    for (const QString& raw : entries) {
        const auto p = parseEntry(raw, extraSpecs);
        if (!p || seen.contains(p->id)) continue;
        seen.insert(p->id);
        parsed.push_back(*p);
    }

    std::unordered_map<QString, PlacedControl> placed;
    for (const ParsedControlEntry& e : parsed) {
        if (!e.hasPos) continue;
        if (occFree(occ, e.row, e.col, e.w, e.h)) {
            occMark(occ, e.row, e.col, e.w, e.h);
            placed[e.id] = PlacedControl{e.id, e.col, e.row, e.w, e.h, 0.0, cellH};
        }
    }

    for (const ParsedControlEntry& e : parsed) {
        if (placed.contains(e.id)) continue;
        const GridSlot slot = e.hasPos
            ? findNearestFree(occ, e.w, e.h, e.col, e.row)
            : findFirstFree(occ, e.w, e.h, 0, 0);
        occMark(occ, slot.row, slot.col, e.w, e.h);
        placed[e.id] = PlacedControl{e.id, slot.col, slot.row, e.w, e.h, 0.0, cellH};
    }

    ControlLayoutPlan plan;
    plan.items.reserve(parsed.size());
    for (const ParsedControlEntry& e : parsed) {
        auto it = placed.find(e.id);
        if (it == placed.end()) continue;
        plan.items.push_back(it->second);
        plan.rows = std::max(plan.rows, it->second.row + it->second.h);
    }

    if (plan.rows <= 0) return plan;

    QVector<bool> sliderRow(plan.rows, false);
    for (const PlacedControl& item : plan.items) {
        const ControlSpec* def = findDef(item.id, extraSpecs);
        if (def && def->isSlider) {
            for (int rr = item.row; rr < item.row + item.h && rr < plan.rows; ++rr) {
                sliderRow[rr] = true;
            }
        }
    }

    QVector<qreal> ys(plan.rows, 0.0);
    for (int r = 1; r < plan.rows; ++r) {
        const qreal rg = (sliderRow[r] || sliderRow[r - 1]) ? sliderGap : gap;
        ys[r] = ys[r - 1] + cellH + rg;
    }

    for (PlacedControl& item : plan.items) {
        item.y = ys[item.row];
        item.hpx = ys[item.row + item.h - 1] + cellH - ys[item.row];
    }
    plan.total = ys[plan.rows - 1] + cellH;
    return plan;
}

int indexOfControl(const QStringList& controls, const QString& id) {
    const QString clean = entryId(id);
    for (int i = 0; i < controls.size(); ++i) {
        if (entryId(controls[i]) == clean) return i;
    }
    return -1;
}

bool hasAnyPos(const QStringList& controls) {
    for (const QString& entry : controls) {
        if (entry.contains(u'@')) return true;
    }
    return false;
}

QStringList compactEmptyRows(const QStringList& controls,
                             const VisibilityFilter& visibleFilter,
                             const QVector<ControlSpec>& extraSpecs) {
    if (!hasAnyPos(controls)) return controls;
    const ResolvedVisible rv = resolveVisible(controls, visibleFilter, extraSpecs);
    if (rv.plan.items.isEmpty()) return rv.hidden;

    int maxRow = 0;
    std::unordered_set<int> rowUsed;
    for (const PlacedControl& item : rv.plan.items) {
        for (int r = item.row; r < item.row + item.h; ++r) {
            rowUsed.insert(r);
            maxRow = std::max(maxRow, r);
        }
    }

    std::unordered_map<int, int> remap;
    int nextR = 0;
    for (int rr = 0; rr <= maxRow; ++rr) {
        if (rowUsed.contains(rr)) remap[rr] = nextR++;
    }

    QVector<PlacedControl> out;
    out.reserve(rv.plan.items.size());
    for (PlacedControl item : rv.plan.items) {
        item.row = remap[item.row];
        out.push_back(item);
    }
    return serializeWithHidden(std::move(out), rv.hidden, extraSpecs);
}

std::optional<QStringList> moveTo(const QStringList& controls,
                                  const QString& id,
                                  int targetCol,
                                  int targetRow,
                                  const VisibilityFilter& visibleFilter,
                                  const QVector<ControlSpec>& extraSpecs) {
    const QString clean = entryId(id);
    if (indexOfControl(controls, clean) < 0) return std::nullopt;
    const ResolvedVisible rv = resolveVisible(controls, visibleFilter, extraSpecs);
    const PlacedControl* cur = nullptr;
    for (const PlacedControl& item : rv.plan.items) {
        if (item.id == clean) {
            cur = &item;
            break;
        }
    }
    if (!cur) return std::nullopt;

    const int nc = std::clamp(targetCol, 0, kCols - cur->w);
    const int nr = std::max(0, targetRow);
    if (nc == cur->col && nr == cur->row && hasAnyPos(controls)) return std::nullopt;

    PlacedControl locked = *cur;
    locked.col = nc;
    locked.row = nr;
    return serializeWithHidden(placeLocked(rv.plan.items, locked, cur), rv.hidden, extraSpecs);
}

ControlSize nearestSize(const QString& id,
                        qreal desiredCols,
                        qreal desiredRows,
                        const QVector<ControlSpec>& extraSpecs) {
    const ControlSpec* def = findDef(id, extraSpecs);
    if (!def || def->sizes.isEmpty()) return def ? ControlSize{def->defaultW, def->defaultH} : ControlSize{1, 1};
    ControlSize best = def->sizes[0];
    double bestDist = 1e18;
    for (const ControlSize& s : def->sizes) {
        const double dw = static_cast<double>(s.w) - static_cast<double>(desiredCols);
        const double dh = static_cast<double>(s.h) - static_cast<double>(desiredRows);
        const double d = dw * dw + dh * dh;
        if (d < bestDist) {
            bestDist = d;
            best = s;
        }
    }
    return best;
}

std::optional<QStringList> setSize(const QStringList& controls,
                                   const QString& id,
                                   int newW,
                                   int newH,
                                   const VisibilityFilter& visibleFilter,
                                   const QVector<ControlSpec>& extraSpecs) {
    const QString clean = entryId(id);
    const int idx = indexOfControl(controls, clean);
    const ControlSpec* def = findDef(clean, extraSpecs);
    if (idx < 0 || !def || def->sizes.size() < 2) return std::nullopt;

    const ControlSize snapped = allowedSize(def, newW, newH);
    const ResolvedVisible rv = resolveVisible(controls, visibleFilter, extraSpecs);
    const PlacedControl* cur = nullptr;
    for (const PlacedControl& item : rv.plan.items) {
        if (item.id == clean) {
            cur = &item;
            break;
        }
    }
    if (!cur) return std::nullopt;
    if (cur->w == snapped.w && cur->h == snapped.h) return std::nullopt;

    PlacedControl locked = *cur;
    locked.col = std::clamp(cur->col, 0, kCols - snapped.w);
    locked.w = snapped.w;
    locked.h = snapped.h;
    return serializeWithHidden(placeLocked(rv.plan.items, locked, nullptr), rv.hidden, extraSpecs);
}

std::optional<QStringList> resize(const QStringList& controls,
                                  const QString& id,
                                  const VisibilityFilter& visibleFilter,
                                  const QVector<ControlSpec>& extraSpecs) {
    const QString clean = entryId(id);
    const int idx = indexOfControl(controls, clean);
    const ControlSpec* def = findDef(clean, extraSpecs);
    if (idx < 0 || !def || def->sizes.size() < 2) return std::nullopt;

    const auto cur = parseEntry(controls[idx], extraSpecs);
    if (!cur) return std::nullopt;

    qsizetype nextIdx = 0;
    for (qsizetype i = 0; i < def->sizes.size(); ++i) {
        if (def->sizes[i].w == cur->w && def->sizes[i].h == cur->h) {
            nextIdx = (i + 1) % def->sizes.size();
            break;
        }
    }
    return setSize(controls, clean, def->sizes[nextIdx].w, def->sizes[nextIdx].h, visibleFilter, extraSpecs);
}

std::optional<QStringList> add(const QStringList& controls,
                               const QString& id,
                               const VisibilityFilter& visibleFilter,
                               const QVector<ControlSpec>& extraSpecs) {
    const QString clean = entryId(id);
    const ControlSpec* def = findDef(clean, extraSpecs);
    if (!def || indexOfControl(controls, clean) >= 0) return std::nullopt;

    if (!hasAnyPos(controls)) {
        QStringList next = controls;
        next.push_back(clean);
        return next;
    }

    const ResolvedVisible rv = resolveVisible(controls, visibleFilter, extraSpecs);
    OccGrid occ;
    for (const PlacedControl& item : rv.plan.items) {
        occMark(occ, item.row, item.col, item.w, item.h);
    }
    const GridSlot slot = findFirstFree(occ, def->defaultW, def->defaultH, 0, 0);
    QVector<PlacedControl> nextItems = rv.plan.items;
    nextItems.push_back(PlacedControl{clean, slot.col, slot.row, def->defaultW, def->defaultH, 0.0, kCell});
    return serializeWithHidden(std::move(nextItems), rv.hidden, extraSpecs);
}

std::optional<QStringList> addAt(const QStringList& controls,
                                 const QString& id,
                                 int targetCol,
                                 int targetRow,
                                 const VisibilityFilter& visibleFilter,
                                 const QVector<ControlSpec>& extraSpecs) {
    const QString clean = entryId(id);
    const ControlSpec* def = findDef(clean, extraSpecs);
    if (!def || indexOfControl(controls, clean) >= 0) return std::nullopt;

    const ResolvedVisible rv = resolveVisible(controls, visibleFilter, extraSpecs);
    const int nc = std::clamp(targetCol, 0, kCols - def->defaultW);
    const int nr = std::max(0, targetRow);
    const PlacedControl locked{clean, nc, nr, def->defaultW, def->defaultH, 0.0, kCell};
    return serializeWithHidden(placeLocked(rv.plan.items, locked, nullptr), rv.hidden, extraSpecs);
}

QStringList remove(const QStringList& controls,
                   const QString& id,
                   const VisibilityFilter& visibleFilter,
                   const QVector<ControlSpec>& extraSpecs) {
    const QString clean = entryId(id);
    QStringList next;
    next.reserve(controls.size());
    for (const QString& entry : controls) {
        if (entryId(entry) != clean) next.push_back(entry);
    }
    return compactEmptyRows(next, visibleFilter, extraSpecs);
}

} // namespace lerp::shell::cc_layout

#include "surfaces/DesktopLayout.hpp"

#include <QDateTime>
#include <QHash>
#include <QLinearGradient>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <limits>

namespace lerp::shell::desktop {

namespace {

constexpr std::array<FolderPaletteEntry, 13> kPalette = {{
    {"blue",   "#63C2F7", "#3CA4EA", "#58BCF4", "#3296E0", "#165C92"},
    {"red",    "#FF7A73", "#EE4B42", "#FF6860", "#DE3830", "#7E1712"},
    {"orange", "#FFBA5A", "#F78A1E", "#FFAC3E", "#E6740D", "#7D3B04"},
    {"yellow", "#FFE266", "#F2BE18", "#FFD942", "#E2AB08", "#7A5902"},
    {"green",  "#6EE482", "#34C254", "#59DC72", "#24AD43", "#115C22"},
    {"purple", "#CF85F7", "#A350E0", "#C572F4", "#8F3DD1", "#4C1978"},
    {"gray",   "#B8BDC4", "#8B919A", "#AEB3BA", "#787E87", "#3D4148"},
    {"pink",   "#FF85B0", "#EF4782", "#FF6D9E", "#DF316E", "#7E143B"},
    {"teal",   "#72DFEE", "#2EB7CE", "#5AD5E7", "#1EA2BA", "#0F5564"},
    {"indigo", "#9290F7", "#5C5AE0", "#807EF4", "#4A48CC", "#252473"},
    {"mint",   "#8CF0CF", "#43CEA4", "#74E9C2", "#2FB88E", "#135F48"},
    {"cyan",   "#8CE0FF", "#38B6F0", "#74D7FF", "#23A1DF", "#10557A"},
    {"brown",  "#CCA882", "#9E7852", "#BF9A72", "#8A6542", "#4C341E"},
}};

constexpr std::array<FolderSwatch, 7> kPrimarySwatches = {{
    {"red",    "Red",    "#FF453A"},
    {"orange", "Orange", "#FF9F0A"},
    {"yellow", "Yellow", "#FFD60A"},
    {"green",  "Green",  "#30D158"},
    {"blue",   "Blue",   "#0A84FF"},
    {"purple", "Purple", "#BF5AF2"},
    {"gray",   "Gray",   "#8E8E93"},
}};

constexpr std::array<FolderSwatch, 6> kExtraSwatches = {{
    {"pink",   "Pink",   "#FF375F"},
    {"teal",   "Teal",   "#40C8E0"},
    {"indigo", "Indigo", "#5E5CE6"},
    {"mint",   "Mint",   "#63E6BE"},
    {"cyan",   "Cyan",   "#64D2FF"},
    {"brown",  "Brown",  "#AC8E68"},
}};

struct CellScope {
    Metrics metrics;
    QVector<QRectF> widgets;
    QVector<QRectF> panelEdges;
    std::optional<QRectF> dock;
};

QVector<QRectF> panelEdgeRects(const LayoutContext& ctx, qreal screenW, qreal screenH) {
    QVector<QRectF> out;
    if (ctx.barEnabled && ctx.barHeight > 0.0) out.push_back(QRectF(0.0, 0.0, screenW, ctx.barHeight));
    if (ctx.bottomInset > 0.0) out.push_back(QRectF(0.0, screenH - ctx.bottomInset, screenW, ctx.bottomInset));
    if (ctx.leftInset > 0.0) out.push_back(QRectF(0.0, 0.0, ctx.leftInset, screenH));
    if (ctx.rightInset > 0.0) out.push_back(QRectF(screenW - ctx.rightInset, 0.0, ctx.rightInset, screenH));
    return out;
}

QRectF paddedRect(const QRectF& r, qreal amount) noexcept {
    return QRectF(r.x() - amount, r.y() - amount,
                  r.width() + amount * 2.0, r.height() + amount * 2.0);
}

bool hitsWidgets(const QVector<QRectF>& widgets, const Metrics& m, qreal x, qreal y) noexcept {
    for (const QRectF& r : widgets) {
        if (rectanglesOverlap(x, y, m.cellW, m.cellH, r, kGapWidget)) {
            return true;
        }
    }
    return false;
}

CellScope makeScope(const LayoutContext& ctx, const Metrics& m,
                    const QString& screenName, qreal screenW, qreal screenH) {
    return CellScope{m, ctx.widgetRects, panelEdgeRects(ctx, screenW, screenH), dockRect(ctx, screenName, screenW, screenH)};
}

bool isFreeInScope(const CellScope& scope, const QPointF& cell, const QVector<QRectF>& occupied) noexcept {
    if (hitsWidgets(scope.widgets, scope.metrics, cell.x(), cell.y())) {
        return false;
    }
    for (const QRectF& edge : scope.panelEdges) {
        if (rectanglesOverlap(cell.x(), cell.y(), scope.metrics.cellW, scope.metrics.cellH, edge, kGapDock)) {
            return false;
        }
    }
    if (scope.dock.has_value()
        && rectanglesOverlap(cell.x(), cell.y(), scope.metrics.cellW, scope.metrics.cellH,
                             *scope.dock, kGapDock)) {
        return false;
    }
    for (const QRectF& r : occupied) {
        if (rectanglesOverlap(cell.x(), cell.y(), scope.metrics.cellW, scope.metrics.cellH, r, 0.0)) {
            return false;
        }
    }
    return true;
}

std::optional<QPointF> firstFreeCell(const QVector<QPointF>& cells,
                                     const CellScope& scope,
                                     const QVector<QRectF>& occupied) noexcept {
    for (const QPointF& cell : cells) {
        if (isFreeInScope(scope, cell, occupied)) {
            return cell;
        }
    }
    return std::nullopt;
}

std::optional<QPointF> nearestCell(const QVector<QPointF>& cells,
                                   const CellScope& scope,
                                   const QVector<QRectF>& occupied,
                                   qreal wantedX,
                                   qreal wantedY) noexcept {
    if (!std::isfinite(wantedX) || !std::isfinite(wantedY)) {
        return std::nullopt;
    }
    std::optional<QPointF> best;
    qreal bestDist = std::numeric_limits<qreal>::infinity();
    for (const QPointF& cell : cells) {
        if (!isFreeInScope(scope, cell, occupied)) {
            continue;
        }
        const qreal dx = cell.x() - wantedX;
        const qreal dy = cell.y() - wantedY;
        const qreal dist = dx * dx + dy * dy;
        if (!best.has_value() || dist < bestDist) {
            best = cell;
            bestDist = dist;
        }
    }
    return best;
}

} // namespace

Metrics computeMetrics(int rawIconSize, bool enabled) noexcept {
    const int iconSize = std::clamp(rawIconSize > 0 ? rawIconSize : kDefaultIconSize,
                                    kMinIconSize, kMaxIconSize);
    return Metrics{
        .iconSize = iconSize,
        .cellW = std::max(108, iconSize + 48),
        .cellH = iconSize + 52,
        .enabled = enabled,
    };
}

QString positionKey(const QString& screenName, const QString& name) {
    return screenName + QStringLiteral("::") + name;
}

bool rectanglesOverlap(qreal x, qreal y, qreal w, qreal h,
                       const QRectF& r, qreal gap) noexcept {
    if (r.width() <= 0.0 || r.height() <= 0.0) {
        return false;
    }
    return x < r.x() + r.width() + gap
        && x + w + gap > r.x()
        && y < r.y() + r.height() + gap
        && y + h + gap > r.y();
}

std::optional<QRectF> dockRect(const LayoutContext& ctx,
                               const QString& screenName,
                               qreal screenW,
                               qreal screenH) {
    if (!ctx.dockEnabled) {
        return std::nullopt;
    }
    if (!ctx.dockMonitor.isEmpty() && ctx.dockMonitor != screenName) {
        return std::nullopt;
    }
    if (ctx.explicitDockRect.has_value() && ctx.explicitDockRect->isValid()) {
        return ctx.explicitDockRect;
    }
    const qreal w = std::min(screenW, std::max<qreal>(440.0, ctx.dockWidth > 0.0 ? ctx.dockWidth : 540.0));
    const qreal h = std::max<qreal>(76.0, ctx.dockHeight > 0.0 ? ctx.dockHeight : 88.0);
    return QRectF((screenW - w) * 0.5, screenH - h - 10.0, w, h + 10.0);
}

qreal barBottom(const LayoutContext& ctx) noexcept {
    return ctx.barEnabled ? std::max<qreal>(0.0, ctx.barHeight) : 0.0;
}

qreal freeBottom(const LayoutContext& ctx,
                 const QString& screenName,
                 qreal screenW,
                 qreal screenH,
                 qreal x0,
                 qreal x1) {
    qreal limit = screenH - std::max<qreal>(0.0, ctx.bottomInset);
    if (const auto d = dockRect(ctx, screenName, screenW, screenH)) {
        if (x0 < d->x() + d->width() && x1 > d->x()) {
            limit = std::min(limit, d->y());
        }
    }
    return limit;
}

QVector<QRectF> blockers(const LayoutContext& ctx,
                         const QString& screenName,
                         qreal screenW,
                         qreal screenH) {
    QVector<QRectF> out;
    out.reserve(ctx.widgetRects.size() + 4);
    for (const QRectF& r : ctx.widgetRects) {
        out.push_back(paddedRect(r, kPadWidgets));
    }
    for (const QRectF& r : panelEdgeRects(ctx, screenW, screenH)) {
        out.push_back(paddedRect(r, kPadBlockers));
    }
    if (const auto d = dockRect(ctx, screenName, screenW, screenH)) {
        out.push_back(paddedRect(*d, kPadBlockers));
    }
    return out;
}

QVector<QPointF> gridCells(qreal screenW, qreal screenH, const Metrics& metrics) {
    QVector<QPointF> out;
    if (!std::isfinite(screenW) || !std::isfinite(screenH) || metrics.cellW <= 0 || metrics.cellH <= 0) {
        return out;
    }
    const int cols = std::max(0, static_cast<int>(std::floor((screenW - 2.0 * kGridSide) / metrics.cellW)));
    const int rows = std::max(0, static_cast<int>(std::floor((screenH - kGridTop - kGridBottom) / metrics.cellH)));
    const qreal left = screenW - kGridSide - static_cast<qreal>(cols * metrics.cellW);

    out.reserve(cols * rows);
    for (int col = cols - 1; col >= 0; --col) {
        for (int row = 0; row < rows; ++row) {
            out.push_back(QPointF(left + static_cast<qreal>(col * metrics.cellW),
                                  static_cast<qreal>(kGridTop + row * metrics.cellH)));
        }
    }
    return out;
}

bool isCellFree(const LayoutContext& ctx,
                const Metrics& metrics,
                const QPointF& cell,
                const QString& screenName,
                qreal screenW,
                qreal screenH,
                const QVector<QRectF>& occupied) {
    return isFreeInScope(makeScope(ctx, metrics, screenName, screenW, screenH), cell, occupied);
}

QHash<QString, QPointF> computeLayout(const LayoutContext& ctx,
                                      const Metrics& metrics,
                                      const QStringList& itemNames,
                                      const QHash<QString, QPointF>& places,
                                      const QString& screenName,
                                      qreal screenW,
                                      qreal screenH) {
    const CellScope scope = makeScope(ctx, metrics, screenName, screenW, screenH);
    const QVector<QPointF> cells = gridCells(screenW, screenH, metrics);

    QHash<QString, QPointF> result;
    result.reserve(itemNames.size());
    QVector<QRectF> occupied;
    occupied.reserve(itemNames.size());

    for (const QString& name : itemNames) {
        const auto it = places.constFind(positionKey(screenName, name));
        std::optional<QPointF> chosen;
        if (it == places.constEnd()) {
            chosen = firstFreeCell(cells, scope, occupied);
        } else {
            qreal wx = it->x();
            if (wx < 0.0) wx = screenW + wx;
            chosen = nearestCell(cells, scope, occupied, wx, it->y());
        }
        if (chosen.has_value()) {
            result.insert(name, *chosen);
            occupied.push_back(QRectF(chosen->x(), chosen->y(), metrics.cellW, metrics.cellH));
        }
    }
    return result;
}

std::optional<QPointF> nearestFreePlace(const LayoutContext& ctx,
                                        const Metrics& metrics,
                                        const QString& name,
                                        const QString& screenName,
                                        qreal x,
                                        qreal y,
                                        qreal screenW,
                                        qreal screenH,
                                        const QHash<QString, QPointF>& currentLayout) {
    const CellScope scope = makeScope(ctx, metrics, screenName, screenW, screenH);
    const QVector<QPointF> cells = gridCells(screenW, screenH, metrics);

    QVector<QRectF> occupied;
    occupied.reserve(currentLayout.size());
    for (auto it = currentLayout.constBegin(); it != currentLayout.constEnd(); ++it) {
        if (it.key() != name) {
            occupied.push_back(QRectF(it->x(), it->y(), metrics.cellW, metrics.cellH));
        }
    }
    return nearestCell(cells, scope, occupied, x, y);
}

PlaceResult placeNear(qreal w,
                      qreal h,
                      qreal px,
                      qreal py,
                      const LayoutContext& ctx,
                      const QString& screenName,
                      qreal screenW,
                      qreal screenH) {
    const qreal x0 = 8.0;
    const qreal x1 = std::max<qreal>(8.0, screenW - w - 8.0);
    const qreal y0 = barBottom(ctx) + 8.0;
    const qreal y1 = std::max<qreal>(y0, screenH - 8.0 - h);

    const qreal clampedX = std::clamp(px, x0, x1);
    const qreal clampedY = std::clamp(py, y0, y1);
    const QVector<QRectF> rects = blockers(ctx, screenName, screenW, screenH);

    auto overlapAt = [&rects, w, h](qreal cx, qreal cy) noexcept -> qreal {
        qreal sum = 0.0;
        for (const QRectF& r : rects) {
            const qreal ox = std::min(cx + w, r.x() + r.width()) - std::max(cx, r.x());
            const qreal oy = std::min(cy + h, r.y() + r.height()) - std::max(cy, r.y());
            if (ox > 0.0 && oy > 0.0) {
                sum += ox * oy;
            }
        }
        return sum;
    };

    auto scoreAt = [&overlapAt, px, py](qreal cx, qreal cy) noexcept -> qreal {
        const qreal dx = cx - px;
        const qreal dy = cy - py;
        return overlapAt(cx, cy) * 1000.0 + dx * dx + dy * dy;
    };

    PlaceResult best{clampedX, clampedY, scoreAt(clampedX, clampedY)};
    if (overlapAt(clampedX, clampedY) == 0.0) {
        return best;
    }

    for (qreal gx = x0; gx <= x1; gx += kPlaceStep) {
        for (qreal gy = y0; gy <= y1; gy += kPlaceStep) {
            const qreal score = scoreAt(gx, gy);
            if (score < best.score) {
                best = PlaceResult{gx, gy, score};
            }
        }
    }
    return best;
}

const std::array<FolderPaletteEntry, 13>& folderPalette() noexcept {
    return kPalette;
}

const FolderPaletteEntry* findFolderPalette(const QString& name) noexcept {
    if (name.isEmpty() || name == QLatin1StringView("none")) {
        return nullptr;
    }
    const QByteArray key = name.toLatin1();
    for (const auto& entry : kPalette) {
        if (key == entry.name) {
            return &entry;
        }
    }
    return nullptr;
}

const std::array<FolderSwatch, 7>& primaryFolderSwatches() noexcept {
    return kPrimarySwatches;
}

const std::array<FolderSwatch, 6>& extraFolderSwatches() noexcept {
    return kExtraSwatches;
}

const FolderSwatch* findFolderSwatch(const QString& name) noexcept {
    if (name.isEmpty() || name == QLatin1StringView("none")) {
        return nullptr;
    }
    const QByteArray key = name.toLatin1();
    for (const auto& s : kPrimarySwatches) {
        if (key == s.name) return &s;
    }
    for (const auto& s : kExtraSwatches) {
        if (key == s.name) return &s;
    }
    return nullptr;
}

QString folderPackColor(const QString& colorName) {
    if (colorName.isEmpty() || colorName == QLatin1StringView("none")
        || colorName == QLatin1StringView("blue")) {
        return QStringLiteral("default");
    }
    if (colorName == QLatin1StringView("gray")) {
        return QStringLiteral("grey");
    }
    return colorName;
}

QColor folderBadgeTint(const QString& colorName) {
    if (const auto* p = findFolderPalette(colorName.isEmpty() ? QStringLiteral("blue") : colorName)) {
        return QColor(QString::fromLatin1(p->badgeTint));
    }
    return QColor(QStringLiteral("#165C92"));
}

const std::vector<BadgeSection>& symbolSections() noexcept {
    static const std::vector<BadgeSection> kSections = {
        {"Essentials", {"star", "heart", "home", "user", "folder", "doc",
                        "inbox", "calendar", "clock", "lock", "key", "gear"}},
        {"Creative & Tech", {"code", "terminal", "globe", "briefcase", "camera", "video",
                             "music", "headphones", "gamepad", "book", "sparkle", "bolt"}},
        {"Animals & Nature", {"sun", "sunrise", "moon", "cloud", "flame", "leaf",
                              "droplet", "snowflake", "compass", "paw", "rocket", "plane"}},
        {"More", {"trophy", "gift", "tag", "eye", "archive", "link"}},
    };
    return kSections;
}

const std::vector<BadgeSection>& emojiSections() noexcept {
    static const std::vector<BadgeSection> kSections = {
        {"Smileys & Symbols", {"\U0001F913", "\U0001F60E", "\U0001F600", "\U0001F973",
                               "\U0001F929", "\U0001F525", "\U0001F4A1", "\u2728",
                               "\u2764\uFE0F", "\u2B50", "\U0001F3AF", "\u26A1"}},
        {"Work & Tech", {"\U0001F4BB", "\U0001F4F1", "\U0001F4C1", "\U0001F4DD",
                         "\U0001F4DA", "\U0001F3A8", "\U0001F3B5", "\U0001F3AE",
                         "\U0001F4F7", "\U0001F3AC", "\U0001F512", "\U0001F511"}},
        {"Animals & Nature", {"\U0001F30D", "\u2600\uFE0F", "\U0001F319", "\U0001F308",
                              "\U0001F33F", "\U0001F338", "\U0001F30A", "\u2744\uFE0F",
                              "\U0001F680", "\u2708\uFE0F", "\U0001F3E0", "\U0001F43E"}},
        {"Objects", {"\U0001F381", "\U0001F3C6", "\U0001F48E", "\u2615",
                     "\U0001F355", "\U0001F3A7", "\U0001F6E0\uFE0F", "\U0001F4E6",
                     "\U0001F4BC", "\U0001F9EA", "\U0001F9ED", "\U0001F4CC"}},
    };
    return kSections;
}

QImage renderFolderIcon(const QString& colorName, int physPx) {
    const int size = std::clamp(physPx, 16, 512);
    const FolderPaletteEntry* entry = findFolderPalette(colorName);
    if (!entry) {
        entry = &kPalette[0];
    }

    QImage img(size, size, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);

    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    const qreal s = static_cast<qreal>(size) / 128.0;
    p.scale(s, s);
    p.setPen(Qt::NoPen);

    // Back panel + tab matching DesktopFormat.js folderSvg().
    QPainterPath back;
    back.moveTo(10, 34);
    back.arcTo(10, 24, 20, 20, 180, -90);
    back.lineTo(46, 24);
    back.quadTo(51.2, 24, 54.1, 28);
    back.lineTo(58.9, 34);
    back.lineTo(108, 34);
    back.arcTo(98, 34, 20, 20, 90, -90);
    back.lineTo(118, 58);
    back.lineTo(10, 58);
    back.closeSubpath();

    QLinearGradient backGrad(0, 24, 0, 58);
    backGrad.setColorAt(0.0, QColor(QString::fromLatin1(entry->backTop)));
    backGrad.setColorAt(1.0, QColor(QString::fromLatin1(entry->backBottom)));
    p.fillPath(back, backGrad);

    // Subtle white inner sheet lip.
    QColor paper(255, 255, 255, 224);
    p.setBrush(paper);
    p.drawRoundedRect(QRectF(16, 38, 96, 14), 5, 5);

    // Front flap.
    QLinearGradient frontGrad(0, 38, 0, 110);
    frontGrad.setColorAt(0.0, QColor(QString::fromLatin1(entry->frontTop)));
    frontGrad.setColorAt(1.0, QColor(QString::fromLatin1(entry->frontBottom)));
    QPainterPath front;
    front.addRoundedRect(QRectF(10, 38, 108, 72), 10, 10);
    p.fillPath(front, frontGrad);

    // Top specular highlight.
    QPainterPath topEdge;
    topEdge.moveTo(10, 49);
    topEdge.lineTo(10, 46);
    topEdge.arcTo(10, 38, 16, 16, 180, -90);
    topEdge.lineTo(110, 38);
    topEdge.arcTo(102, 38, 16, 16, 90, -90);
    topEdge.lineTo(118, 49);
    topEdge.closeSubpath();
    p.fillPath(topEdge, QColor(255, 255, 255, 56));

    // Bottom contact shadow rim.
    p.setClipPath(front);
    p.fillRect(QRectF(10, 107, 108, 3), QColor(0, 0, 0, 41));
    p.end();
    return img;
}

QString itemDisplayName(const QString& fileName, bool isApp) {
    if (isApp && fileName.endsWith(QLatin1StringView(".desktop"), Qt::CaseInsensitive)) {
        return fileName.left(fileName.size() - 8);
    }
    return fileName;
}

QString dirCountText(qint64 count) {
    return QStringLiteral("%1 %2").arg(count).arg(count == 1 ? QStringLiteral("item") : QStringLiteral("items"));
}

QString humanSize(qint64 bytes) {
    if (bytes < 0) return QStringLiteral("\u2014");
    static constexpr const char* kUnits[] = {"bytes", "KB", "MB", "GB", "TB"};
    double v = static_cast<double>(bytes);
    int idx = 0;
    while (v >= 1000.0 && idx < 4) {
        v /= 1000.0;
        ++idx;
    }
    if (idx == 0) {
        return QStringLiteral("%1 bytes").arg(bytes);
    }
    return QStringLiteral("%1 %2")
        .arg(QString::number(v, 'f', v >= 100.0 ? 0 : 1))
        .arg(QString::fromLatin1(kUnits[idx]));
}

QString formatTimestamp(qint64 epochSecs) {
    if (epochSecs <= 0) return QStringLiteral("\u2014");
    return QLocale().toString(QDateTime::fromSecsSinceEpoch(epochSecs), QStringLiteral("ddd d MMM yyyy, HH:mm"));
}

QString kindLabel(const QString& fileName,
                  bool isDir,
                  bool isApp,
                  bool isLink,
                  bool isImage,
                  const QString& mimeType) {
    if (isApp) return QStringLiteral("Application");
    if (isDir) return isLink ? QStringLiteral("Folder link") : QStringLiteral("Folder");

    const qsizetype dot = fileName.lastIndexOf(QLatin1Char('.'));
    const QString ext = dot > 0 ? fileName.mid(dot + 1).toUpper() : QString();
    if (isImage) return ext.isEmpty() ? QStringLiteral("Image") : QStringLiteral("Image (%1)").arg(ext);
    if (mimeType.startsWith(QLatin1StringView("text/"))) {
        return ext.isEmpty() ? QStringLiteral("Text document") : QStringLiteral("Text document (%1)").arg(ext);
    }
    if (mimeType.startsWith(QLatin1StringView("video/"))) {
        return ext.isEmpty() ? QStringLiteral("Video") : QStringLiteral("Video (%1)").arg(ext);
    }
    if (mimeType.startsWith(QLatin1StringView("audio/"))) {
        return ext.isEmpty() ? QStringLiteral("Audio") : QStringLiteral("Audio (%1)").arg(ext);
    }
    if (mimeType == QLatin1StringView("application/pdf")) {
        return QStringLiteral("PDF document");
    }
    return ext.isEmpty() ? QStringLiteral("Document") : QStringLiteral("%1 file").arg(ext);
}

QString mapSymbolToSystemGlyph(const QString& symKind) {
    // Map DesktopFormat.js symbol names onto LerpKit SystemGlyph names where identical/close.
    if (symKind == QLatin1StringView("doc")) return QStringLiteral("doc");
    if (symKind == QLatin1StringView("folder")) return QStringLiteral("folder");
    if (symKind == QLatin1StringView("lock")) return QStringLiteral("lock");
    if (symKind == QLatin1StringView("gear")) return QStringLiteral("gear");
    if (symKind == QLatin1StringView("camera")) return QStringLiteral("camera");
    if (symKind == QLatin1StringView("headphones")) return QStringLiteral("headphones");
    if (symKind == QLatin1StringView("gamepad")) return QStringLiteral("gamepad");
    if (symKind == QLatin1StringView("bolt")) return QStringLiteral("bolt");
    if (symKind == QLatin1StringView("sun")) return QStringLiteral("sun");
    if (symKind == QLatin1StringView("moon")) return QStringLiteral("moon");
    if (symKind == QLatin1StringView("link")) return QStringLiteral("link");
    if (symKind == QLatin1StringView("plane")) return QStringLiteral("airplane");
    return {};
}

} // namespace lerp::shell::desktop

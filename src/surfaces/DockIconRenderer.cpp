#include "surfaces/DockIconRenderer.hpp"

#include <lerp/kit/Glyphs.hpp>
#include <lerp/kit/LerpKit.hpp>

#include <QDir>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QImageReader>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace lerp::shell {

using namespace lerp::kit;

namespace {

QString xdgPath(const char* env, QLatin1StringView suffix) {
    const QString v = qEnvironmentVariable(env).trimmed();
    return v.isEmpty() ? (QDir::homePath() + suffix) : v;
}

} // namespace

QString trashFilesDirPath() {
    return QDir::cleanPath(
        xdgPath("XDG_DATA_HOME", QLatin1StringView("/.local/share")) + QStringLiteral("/Trash/files"));
}

QString trashInfoDirPath() {
    return QDir::cleanPath(
        xdgPath("XDG_DATA_HOME", QLatin1StringView("/.local/share")) + QStringLiteral("/Trash/info"));
}

bool isTrashFull() {
    const QDir d(trashFilesDirPath());
    return d.exists() && !d.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty();
}

void emptyTrashStorage() {
    const QString filesPath = trashFilesDirPath();
    const QString infoPath = trashInfoDirPath();
    QDir files(filesPath);
    QDir info(infoPath);
    if (files.exists()) (void)files.removeRecursively();
    if (info.exists()) (void)info.removeRecursively();
    QDir().mkpath(filesPath);
    QDir().mkpath(infoPath);
}

QImage fitSquarePremultiplied(const QImage& src, int px) {
    if (src.isNull() || px <= 0) return {};
    const QImage s = (src.width() == px && src.height() == px)
        ? src : src.scaled(px, px, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QImage out(px, px, QImage::Format_RGBA8888_Premultiplied);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.drawImage((px - s.width()) / 2, (px - s.height()) / 2, s);
    return out;
}

QImage normalizeDockIconSquare(const QImage& src, int px) {
    if (src.isNull() || px <= 0) return {};
    QImage argb = (src.format() == QImage::Format_RGBA8888_Premultiplied)
        ? src : src.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    if (argb.width() != px || argb.height() != px) {
        argb = fitSquarePremultiplied(argb, px);
    }
    int minX = px, minY = px, maxX = -1, maxY = -1;
    for (int y = 0; y < argb.height(); ++y) {
        const auto* row = reinterpret_cast<const std::uint8_t*>(argb.constScanLine(y));
        for (int x = 0; x < argb.width(); ++x) {
            if (row[x * 4 + 3] >= 128) {
                minX = std::min(minX, x);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
        }
    }
    if (maxX < minX || maxY < minY) return argb;
    const int bw = maxX - minX + 1;
    const int bh = maxY - minY + 1;
    const int targetSpan = std::max(1, static_cast<int>(std::lround(px * 0.875)));
    const int tolerance = std::max(1, static_cast<int>(std::lround(px * 0.015)));
    if (bh >= targetSpan - tolerance && bh <= targetSpan + tolerance && bw <= px) {
        return argb;
    }
    if (bh < std::max(4, px / 5) || bw < std::max(4, px / 5)) {
        return argb;
    }
    // Match opaque visual height across all dock icons (including folders, trash,
    // and uncached/absolute-path icons) without clipping horizontally.
    const double maxScaleW = static_cast<double>(px - 2) / static_cast<double>(bw);
    const double targetScaleH = static_cast<double>(targetSpan) / static_cast<double>(bh);
    const double scale = std::min(targetScaleH, maxScaleW);
    if (std::abs(scale - 1.0) < 0.015) return argb;

    const int nw = std::clamp(static_cast<int>(std::lround(argb.width() * scale)), 1, px * 4);
    const int nh = std::clamp(static_cast<int>(std::lround(argb.height() * scale)), 1, px * 4);
    const QImage scaled = argb.scaled(nw, nh, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const double scaleX = static_cast<double>(scaled.width()) / argb.width();
    const double scaleY = static_cast<double>(scaled.height()) / argb.height();
    const double cx = (minX + maxX + 1) * 0.5;
    const double cy = (minY + maxY + 1) * 0.5;
    const int dx = static_cast<int>(std::lround(px * 0.5 - cx * scaleX));
    const int dy = static_cast<int>(std::lround(px * 0.5 - cy * scaleY));

    QImage out(px, px, QImage::Format_RGBA8888_Premultiplied);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.drawImage(dx, dy, scaled);
    return out;
}

QImage loadIconFile(const QString& path, int px) {
    if (path.isEmpty() || px <= 0 || !QFileInfo::exists(path)) return {};
    QImageReader r(path);
    r.setAutoTransform(true);
    if (const QSize nat = r.size(); nat.isValid() && !nat.isEmpty()) r.setScaledSize(nat.scaled(px, px, Qt::KeepAspectRatio));
    return fitSquarePremultiplied(r.read(), px);
}

QImage renderDockTile(int physPx, const std::function<void(QPainter&, int, const QRectF&)>& drawContent) {
    const int px = std::clamp(physPx, 32, 256);
    QImage out(px, px, QImage::Format_RGBA8888_Premultiplied);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform, true);
    const qreal ins = std::max<qreal>(2.0, px * 0.06);
    const QRectF tile(ins, ins, px - 2.0 * ins, px - 2.0 * ins);
    QPainterPath path;
    path.addRoundedRect(tile, tile.width() * 0.24, tile.width() * 0.24);
    p.fillPath(path, resolveColor(ColorRole::SurfaceHigh));
    p.setPen(QPen(resolveColor(ColorRole::BorderStrong), std::max<qreal>(1.0, px * 0.015)));
    p.drawPath(path);
    drawContent(p, px, tile);
    return out;
}

QImage renderMonogramFallback(const QString& label, int physPx) {
    return renderDockTile(physPx, [&](QPainter& p, int px, const QRectF& tile) {
        QString glyph = QStringLiteral("?");
        for (const QChar c : label.trimmed()) {
            if (c.isLetterOrNumber()) {
                glyph = QString(c.toUpper());
                break;
            }
        }
        p.setFont(Theme::instance().uiFont(std::max(12, static_cast<int>(std::lround(px * 0.44))), QFont::DemiBold));
        p.setPen(resolveColor(ColorRole::Text));
        p.drawText(tile, Qt::AlignCenter, glyph);
    });
}

QImage renderGlyphDockTile(const QString& glyphKind, int physPx) {
    return renderDockTile(physPx, [&](QPainter& p, int px, const QRectF& tile) {
        const int glyphPx = std::max(16, static_cast<int>(std::lround(tile.width() * 0.56)));
        const QImage glyphImg = lerp::kit::SystemGlyph::renderGlyph(
            glyphKind, glyphPx, glyphPx, resolveColor(ColorRole::Text));
        if (!glyphImg.isNull()) {
            p.drawImage((px - glyphImg.width()) / 2, (px - glyphImg.height()) / 2, glyphImg);
        }
    });
}

QImage overlayDockBadge(QImage base, const QString& badgeText) {
    if (base.isNull() || badgeText.isEmpty()) return base;
    const int px = base.width();
    QPainter p(&base);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing, true);
    const int fontPx = std::max(10, static_cast<int>(std::lround(px * 0.22)));
    const QFont f = Theme::instance().uiFont(fontPx, QFont::Bold);
    const QFontMetricsF fm(f);
    const QString text = badgeText.left(4);
    const qreal h = std::max<qreal>(px * 0.30, std::ceil(fm.height()) + 4.0);
    const qreal w = std::max<qreal>(h, std::ceil(fm.horizontalAdvance(text)) + h * 0.55);
    const QRectF badgeRect(std::max<qreal>(0.0, px - w - px * 0.02), px * 0.02, w, h);
    QPainterPath pill;
    pill.addRoundedRect(badgeRect, h * 0.5, h * 0.5);
    p.fillPath(pill, resolveColor(ColorRole::Danger));
    p.setFont(f);
    p.setPen(resolveColor(ColorRole::AccentText));
    p.drawText(badgeRect, Qt::AlignCenter, text);
    return base;
}

} // namespace lerp::shell

#include "platform/WallpaperContrast.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QStringList>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace lerp::shell::contrast {

namespace {

constexpr int kMaxSampleDim = 512;
constexpr qint64 kMaxImageBytes = 64LL * 1024 * 1024;
constexpr int kMaxImageDim = 16384;
constexpr qint64 kMaxImagePixels = 64000000LL;
constexpr qsizetype kMaxImageCacheEntries = 8;
constexpr qsizetype kMaxRegionCacheEntries = 64;

[[nodiscard]] double clamp01(double v) noexcept {
    if (!std::isfinite(v)) return 0.0;
    return std::clamp(v, 0.0, 1.0);
}

[[nodiscard]] QString normalizeImagePath(const QString& raw) {
    QString p = raw.trimmed();
    if (p.isEmpty()) return {};
    if (p.startsWith(QLatin1String("file://"), Qt::CaseInsensitive)) {
        const QUrl url(p);
        if (url.isLocalFile()) p = url.toLocalFile();
    }
    return p;
}

[[nodiscard]] NormalizedRect clampRect(const NormalizedRect& r) noexcept {
    const double x0 = clamp01(r.x);
    const double y0 = clamp01(r.y);
    const double x1 = clamp01(r.x + std::max(0.0, r.w));
    const double y1 = clamp01(r.y + std::max(0.0, r.h));
    return {x0, y0, std::max(0.001, x1 - x0), std::max(0.001, y1 - y0)};
}

struct ImageCacheStore {
    QMutex mutex;
    QHash<QString, QImage> images;
    QStringList imageOrder;
    QHash<QString, RegionSample> regions;
    QStringList regionOrder;
};

ImageCacheStore& cacheStore() {
    static ImageCacheStore store;
    return store;
}

QImage loadCachedRgbImage(const QFileInfo& fi, const QString& fileKey) {
    auto& store = cacheStore();
    {
        QMutexLocker lock(&store.mutex);
        if (const auto it = store.images.constFind(fileKey); it != store.images.constEnd()) {
            return it.value();
        }
    }

    QImageReader reader(fi.absoluteFilePath());
    reader.setAutoTransform(true);
    if (!reader.canRead()) return {};

    const QSize origSize = reader.size();
    if (!origSize.isValid()
        || origSize.width() <= 0 || origSize.height() <= 0
        || origSize.width() > kMaxImageDim || origSize.height() > kMaxImageDim
        || static_cast<qint64>(origSize.width()) * origSize.height() > kMaxImagePixels) {
        return {};
    }

    if (origSize.width() > kMaxSampleDim || origSize.height() > kMaxSampleDim) {
        QSize target = origSize.scaled(kMaxSampleDim, kMaxSampleDim, Qt::KeepAspectRatio);
        target.setWidth(std::max(1, target.width()));
        target.setHeight(std::max(1, target.height()));
        reader.setScaledSize(target);
    }

    QImage img = reader.read();
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) return {};

    if (img.width() > kMaxSampleDim || img.height() > kMaxSampleDim) {
        img = img.scaled(kMaxSampleDim, kMaxSampleDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    if (img.format() != QImage::Format_RGB888) {
        img = img.convertToFormat(QImage::Format_RGB888);
    }

    {
        QMutexLocker lock(&store.mutex);
        if (!store.images.contains(fileKey)) {
            if (store.imageOrder.size() >= kMaxImageCacheEntries) {
                store.images.remove(store.imageOrder.takeFirst());
            }
            store.imageOrder.append(fileKey);
        }
        store.images.insert(fileKey, img);
    }
    return img;
}

} // namespace

NormalizedRect edgeStripRect(Edge edge,
                             const QSize& screenSize,
                             int thicknessPx,
                             int edgeMarginPx) noexcept {
    const double scrW = screenSize.width() > 0 ? static_cast<double>(screenSize.width()) : 1920.0;
    const double scrH = screenSize.height() > 0 ? static_cast<double>(screenSize.height()) : 1080.0;
    const double thick = static_cast<double>(std::max(1, thicknessPx));
    const double margin = static_cast<double>(std::max(0, edgeMarginPx));

    switch (edge) {
    case Edge::Top: {
        const double y = clamp01(margin / scrH);
        const double h = std::clamp(thick / scrH, 0.01, 0.25);
        return {0.0, y, 1.0, std::min(h, 1.0 - y)};
    }
    case Edge::Bottom: {
        const double h = std::clamp(thick / scrH, 0.01, 0.25);
        const double y = clamp01(1.0 - (margin / scrH) - h);
        return {0.0, y, 1.0, std::min(h, 1.0 - y)};
    }
    case Edge::Left: {
        const double x = clamp01(margin / scrW);
        const double w = std::clamp(thick / scrW, 0.01, 0.25);
        return {x, 0.0, std::min(w, 1.0 - x), 1.0};
    }
    case Edge::Right: {
        const double w = std::clamp(thick / scrW, 0.01, 0.25);
        const double x = clamp01(1.0 - (margin / scrW) - w);
        return {x, 0.0, std::min(w, 1.0 - x), 1.0};
    }
    }
    return {0.0, 0.0, 1.0, 0.025};
}

NormalizedRect screenRectNormalized(const QRectF& screenLocalRect,
                                    const QSize& screenSize) noexcept {
    const double scrW = screenSize.width() > 0 ? static_cast<double>(screenSize.width()) : 1920.0;
    const double scrH = screenSize.height() > 0 ? static_cast<double>(screenSize.height()) : 1080.0;
    return clampRect({
        screenLocalRect.x() / scrW,
        screenLocalRect.y() / scrH,
        screenLocalRect.width() / scrW,
        screenLocalRect.height() / scrH,
    });
}

double srgbToLinearY(double s) noexcept {
    s = clamp01(s);
    return (s <= 0.04045) ? (s / 12.92) : std::pow((s + 0.055) / 1.055, 2.4);
}

double apcaWhiteContrast(double s) noexcept {
    const double y = srgbToLinearY(s);
    return std::max(0.0, (1.0 - std::pow(y, 0.65)) * 1.14);
}

double apcaDarkContrast(double s) noexcept {
    static const double kDarkTxtYPow = std::pow(0.015, 0.57);
    const double y = srgbToLinearY(s);
    return std::max(0.0, (std::pow(y, 0.56) - kDarkTxtYPow) * 1.14);
}

Tone pickTone(Tone prevTone, double luma, double spread, bool darkMode) noexcept {
    const double v = clamp01(luma);
    const double sd = std::isfinite(spread) ? std::clamp(spread, 0.0, kSpreadMax) : 0.0;
    const double hi = std::min(1.0, v + 0.45 * sd);
    const double lo = std::max(0.0, v - 0.65 * sd);
    const double cw = apcaWhiteContrast(hi);
    const double cd = apcaDarkContrast(lo);

    if (prevTone == Tone::LightBackdrop) {
        return (cw > cd * kHysteresis) ? Tone::DarkBackdrop : Tone::LightBackdrop;
    }
    if (prevTone == Tone::DarkBackdrop) {
        return (cd > cw * kHysteresis) ? Tone::LightBackdrop : Tone::DarkBackdrop;
    }
    if (std::abs(cw - cd) < kTieThreshold * std::max(cw, cd)) {
        return darkMode ? Tone::DarkBackdrop : Tone::LightBackdrop;
    }
    return (cd > cw) ? Tone::LightBackdrop : Tone::DarkBackdrop;
}

bool prefersDarkForeground(Tone tone, bool fallback, bool darkMode) noexcept {
    if (fallback || tone == Tone::Unknown) return !darkMode;
    return tone == Tone::LightBackdrop;
}

RegionSample blendWithSurface(const RegionSample& wall,
                              double surfaceLuma,
                              double surfaceAlpha) noexcept {
    if (!wall.valid) return {};
    const double a = clamp01(surfaceAlpha);
    const double sLuma = clamp01(surfaceLuma);
    return {
        .valid = true,
        .luma = clamp01(wall.luma * (1.0 - a) + sLuma * a),
        .spread = std::clamp(wall.spread * (1.0 - a), 0.0, kSpreadMax),
    };
}

RegionSample sampleWallpaperRegion(const QString& imagePath,
                                   const QSize& screenSize,
                                   const NormalizedRect& rawRegion) {
    const QString path = normalizeImagePath(imagePath);
    if (path.isEmpty()) return {};

    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile() || fi.size() <= 0 || fi.size() > kMaxImageBytes) {
        return {};
    }

    const NormalizedRect region = clampRect(rawRegion);
    const int screenW = screenSize.width() > 0 ? screenSize.width() : 0;
    const int screenH = screenSize.height() > 0 ? screenSize.height() : 0;
    const int aspectMilli = (screenW > 0 && screenH > 0)
        ? qRound((static_cast<double>(screenW) / static_cast<double>(screenH)) * 1000.0)
        : 0;

    const QString fileKey = QStringLiteral("%1|%2|%3")
                                .arg(fi.absoluteFilePath())
                                .arg(fi.lastModified().toMSecsSinceEpoch())
                                .arg(fi.size());
    const QString regionKey = QStringLiteral("%1|%2|%3,%4,%5,%6")
                                  .arg(fileKey)
                                  .arg(aspectMilli)
                                  .arg(qRound(region.x * 1000.0))
                                  .arg(qRound(region.y * 1000.0))
                                  .arg(qRound(region.w * 1000.0))
                                  .arg(qRound(region.h * 1000.0));

    auto& store = cacheStore();
    {
        QMutexLocker lock(&store.mutex);
        if (const auto it = store.regions.constFind(regionKey); it != store.regions.constEnd()) {
            return it.value();
        }
    }

    const QImage img = loadCachedRgbImage(fi, fileKey);
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) return {};

    // Match center aspect-fill cropping used by awww / Wayland wallpaper renderers.
    int cropX = 0;
    int cropY = 0;
    int cropW = img.width();
    int cropH = img.height();
    if (screenW > 0 && screenH > 0) {
        const double srcAr = static_cast<double>(img.width()) / static_cast<double>(img.height());
        const double dstAr = static_cast<double>(screenW) / static_cast<double>(screenH);
        if (srcAr > dstAr * 1.005) {
            cropW = std::clamp(qRound(static_cast<double>(img.height()) * dstAr), 1, img.width());
            cropX = (img.width() - cropW) / 2;
        } else if (dstAr > srcAr * 1.005) {
            cropH = std::clamp(qRound(static_cast<double>(img.width()) / dstAr), 1, img.height());
            cropY = (img.height() - cropH) / 2;
        }
    }

    const int x0 = std::clamp(cropX + static_cast<int>(std::floor(region.x * cropW)), 0, img.width() - 1);
    const int y0 = std::clamp(cropY + static_cast<int>(std::floor(region.y * cropH)), 0, img.height() - 1);
    const int x1 = std::clamp(cropX + static_cast<int>(std::ceil((region.x + region.w) * cropW)), x0 + 1, img.width());
    const int y1 = std::clamp(cropY + static_cast<int>(std::ceil((region.y + region.h) * cropH)), y0 + 1, img.height());

    double sumL = 0.0;
    double sumL2 = 0.0;
    qint64 count = 0;
    for (int y = y0; y < y1; ++y) {
        const uchar* row = img.constScanLine(y);
        for (int x = x0; x < x1; ++x) {
            const uchar* px = row + static_cast<qsizetype>(x) * 3;
            const double l = (0.2126 * static_cast<double>(px[0])
                              + 0.7152 * static_cast<double>(px[1])
                              + 0.0722 * static_cast<double>(px[2]))
                / 255.0;
            sumL += l;
            sumL2 += l * l;
            ++count;
        }
    }
    if (count <= 0) return {};

    const double inv = 1.0 / static_cast<double>(count);
    const double luma = clamp01(sumL * inv);
    const double variance = std::max(0.0, sumL2 * inv - luma * luma);
    const double spread = std::clamp(std::sqrt(variance), 0.0, kSpreadMax);

    const RegionSample sample{true, luma, spread};
    {
        QMutexLocker lock(&store.mutex);
        if (!store.regions.contains(regionKey)) {
            if (store.regionOrder.size() >= kMaxRegionCacheEntries) {
                store.regions.remove(store.regionOrder.takeFirst());
            }
            store.regionOrder.append(regionKey);
        }
        store.regions.insert(regionKey, sample);
    }
    return sample;
}

QString parseAwwwCachePath(const QByteArray& blob) {
    if (blob.isEmpty()) return {};
    const QList<QByteArray> parts = blob.split('\0');
    for (qsizetype i = parts.size() - 1; i >= 0; --i) {
        const QString cand = QString::fromUtf8(parts.at(i)).trimmed();
        if (cand.startsWith(QLatin1Char('/'))
            && !cand.contains(QLatin1String(".."))
            && !cand.contains(QLatin1Char('\n'))
            && !cand.contains(QLatin1Char('\r'))) {
            return cand;
        }
    }
    return {};
}

QString resolveWallpaperPath(const QString& screenName, const QString& fallbackPath) {
    const QString cacheRoot = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    if (!cacheRoot.isEmpty()) {
        const QDir awwwDir(cacheRoot + QStringLiteral("/awww"));
        if (awwwDir.exists()) {
            QStringList candidateDirs;
            const QFileInfoList subdirs = awwwDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
            for (const QFileInfo& sub : subdirs) candidateDirs.append(sub.absoluteFilePath());
            candidateDirs.append(awwwDir.absolutePath());

            auto findNewestForName = [&candidateDirs](const QString& name) -> QString {
                QFileInfoList matches;
                for (const QString& dirPath : candidateDirs) {
                    const QFileInfo fi(QDir(dirPath).filePath(name));
                    if (fi.exists() && fi.isFile() && fi.size() > 0 && fi.size() <= 8192) {
                        matches.append(fi);
                    }
                }
                std::sort(matches.begin(), matches.end(), [](const QFileInfo& a, const QFileInfo& b) {
                    return a.lastModified() > b.lastModified();
                });
                for (const QFileInfo& fi : matches) {
                    QFile f(fi.absoluteFilePath());
                    if (!f.open(QIODevice::ReadOnly)) continue;
                    const QString parsed = parseAwwwCachePath(f.readAll());
                    if (!parsed.isEmpty()) {
                        const QFileInfo target(parsed);
                        if (target.exists() && target.isFile()) return target.absoluteFilePath();
                    }
                }
                return {};
            };

            const QString trimmedScreen = screenName.trimmed();
            if (!trimmedScreen.isEmpty()) {
                if (QString exact = findNewestForName(trimmedScreen); !exact.isEmpty()) return exact;
            }
            if (QString fb = findNewestForName(QStringLiteral("FALLBACK")); !fb.isEmpty()) return fb;
        }
    }
    return normalizeImagePath(fallbackPath);
}

SurfaceContrastTracker::Result SurfaceContrastTracker::evaluate(const QString& screenName,
                                                                const QSize& screenSize,
                                                                const NormalizedRect& region,
                                                                bool darkMode,
                                                                bool enabled,
                                                                const QString& fallbackWallpaper,
                                                                double surfaceLuma,
                                                                double surfaceAlpha,
                                                                bool resetHysteresis) {
    if (!enabled) {
        return {.darkForeground = !darkMode, .usedFallback = true, .sample = {}};
    }
    const QString wp = resolveWallpaperPath(screenName, fallbackWallpaper);
    if (wp.isEmpty()) {
        return {.darkForeground = !darkMode, .usedFallback = true, .sample = {}};
    }
    if (resetHysteresis || wp != m_lastWallpaper) {
        m_tone = Tone::Unknown;
        m_lastWallpaper = wp;
    }

    RegionSample sample = sampleWallpaperRegion(wp, screenSize, region);
    if (!sample.valid) {
        return {.darkForeground = !darkMode, .usedFallback = true, .sample = {}};
    }
    if (surfaceAlpha > 0.001) {
        sample = blendWithSurface(sample, surfaceLuma, surfaceAlpha);
    }

    m_tone = pickTone(m_tone, sample.luma, sample.spread, darkMode);
    return {
        .darkForeground = prefersDarkForeground(m_tone, false, darkMode),
        .usedFallback = false,
        .sample = sample,
    };
}

} // namespace lerp::shell::contrast

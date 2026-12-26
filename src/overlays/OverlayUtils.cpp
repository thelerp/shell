#include "overlays/OverlayUtils.hpp"

#include <lerp/core/IconCache.h>
#include <lerp/kit/LerpKit.hpp>

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QIcon>
#include <QImageReader>
#include <QQuickItem>
#include <QStringList>
#include <QUrl>

namespace lerp::shell {

namespace {

constexpr qint64 kAppsCacheTtlMs = 30'000;

} // namespace

QImage resolveAppIcon(const QString& iconName, const QString& appId, int physPx, IconCache* iconCache) {
    QStringList cands;
    auto push = [&](const QString& s) {
        if (!s.isEmpty() && !cands.contains(s)) cands.push_back(s);
    };
    push(iconName);
    push(appId);
    if (const qsizetype dot = appId.lastIndexOf(u'.'); dot > 0 && dot + 1 < appId.size()) {
        push(appId.mid(dot + 1).toLower());
    }

    if (!iconName.isEmpty() && QDir::isAbsolutePath(iconName) && QFileInfo::exists(iconName)) {
        QImage img(iconName);
        if (!img.isNull()) return img.scaled(physPx, physPx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    if (iconCache) {
        for (const QString& c : cands) {
            if (QDir::isAbsolutePath(c)) continue;
            if (const QString u = iconCache->url(c, physPx); !u.isEmpty()) {
                const QString lp = QUrl(u).toLocalFile();
                QImage img(lp.isEmpty() ? u : lp);
                if (!img.isNull()) return img.scaled(physPx, physPx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
        }
    }
    if (!cands.isEmpty()) {
        QImage img = lerp::kit::renderThemeColorIcon(cands, physPx);
        if (!img.isNull()) return img;
    }
    for (const QString& c : cands) {
        if (const QIcon qi = QIcon::fromTheme(c); !qi.isNull()) {
            const QImage img = qi.pixmap(physPx, physPx).toImage();
            if (!img.isNull()) return img;
        }
    }
    return {};
}

const QVector<InstalledApp>& cachedInstalledApps() {
    static QVector<InstalledApp> cache;
    static QElapsedTimer timer;
    if (cache.isEmpty() || !timer.isValid() || timer.elapsed() > kAppsCacheTtlMs) {
        cache = scanInstalledApps();
        timer.restart();
    }
    return cache;
}

QImage loadScaledImage(const QString& path, int maxDim) {
    if (maxDim <= 0 || path.isEmpty() || !QFileInfo::exists(path)) return {};
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize orig = reader.size();
    if (orig.isValid() && !orig.isEmpty() && (orig.width() > maxDim || orig.height() > maxDim)) {
        QSize target = orig;
        target.scale(maxDim, maxDim, Qt::KeepAspectRatio);
        if (target.width() > 0 && target.height() > 0) {
            reader.setScaledSize(target);
        }
    }
    QImage img = reader.read();
    if (!img.isNull() && (img.width() > maxDim || img.height() > maxDim)) {
        img = img.scaled(maxDim, maxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return img;
}

void disposeQuickItem(QQuickItem* item) {
    if (!item) return;
    item->setVisible(false);
    item->setParentItem(nullptr);
    item->deleteLater();
}

} // namespace lerp::shell

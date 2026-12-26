#pragma once

#include <QImage>
#include <QString>

#include <functional>

class QPainter;
class QRectF;

namespace lerp::shell {

[[nodiscard]] QString trashFilesDirPath();
[[nodiscard]] QString trashInfoDirPath();
[[nodiscard]] bool isTrashFull();
void emptyTrashStorage();

[[nodiscard]] QImage fitSquarePremultiplied(const QImage& src, int px);
[[nodiscard]] QImage normalizeDockIconSquare(const QImage& src, int px);
[[nodiscard]] QImage loadIconFile(const QString& path, int px);
[[nodiscard]] QImage renderDockTile(int physPx, const std::function<void(QPainter&, int, const QRectF&)>& drawContent);
[[nodiscard]] QImage renderMonogramFallback(const QString& label, int physPx);
[[nodiscard]] QImage renderGlyphDockTile(const QString& glyphKind, int physPx);
[[nodiscard]] QImage overlayDockBadge(QImage base, const QString& badgeText);

} // namespace lerp::shell

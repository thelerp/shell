#pragma once

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace lerp::shell::desktop {

inline constexpr int kGridTop = 44;
inline constexpr int kGridBottom = 24;
inline constexpr int kGridSide = 20;
inline constexpr qreal kPadWidgets = 6.0;
inline constexpr qreal kPadBlockers = 6.0;
inline constexpr qreal kGapWidget = 8.0;
inline constexpr qreal kGapDock = 4.0;
inline constexpr int kPlaceStep = 24;
inline constexpr int kDefaultIconSize = 64;
inline constexpr int kMinIconSize = 32;
inline constexpr int kMaxIconSize = 128;

struct Metrics {
    int iconSize = kDefaultIconSize;
    int cellW = 112;
    int cellH = 116;
    bool enabled = true;
};

struct LayoutContext {
    bool dockEnabled = true;
    QString dockMonitor;
    qreal dockWidth = 540.0;
    qreal dockHeight = 88.0;
    bool barEnabled = true;
    qreal barHeight = 28.0;
    qreal bottomInset = 0.0;
    qreal leftInset = 0.0;
    qreal rightInset = 0.0;
    std::optional<QRectF> explicitDockRect;
    QVector<QRectF> widgetRects;
};

struct PlaceResult {
    qreal x = 0.0;
    qreal y = 0.0;
    qreal score = 0.0;
};

struct FolderPaletteEntry {
    const char* name;
    const char* backTop;
    const char* backBottom;
    const char* frontTop;
    const char* frontBottom;
    const char* badgeTint;
};

struct FolderSwatch {
    const char* name;
    const char* label;
    const char* hex;
};

struct BadgeSection {
    const char* title;
    std::vector<const char*> items;
};

[[nodiscard]] Metrics computeMetrics(int rawIconSize, bool enabled) noexcept;
[[nodiscard]] QString positionKey(const QString& screenName, const QString& name);
[[nodiscard]] bool rectanglesOverlap(qreal x, qreal y, qreal w, qreal h,
                                     const QRectF& r, qreal gap = 0.0) noexcept;
[[nodiscard]] std::optional<QRectF> dockRect(const LayoutContext& ctx,
                                             const QString& screenName,
                                             qreal screenW,
                                             qreal screenH);
[[nodiscard]] qreal barBottom(const LayoutContext& ctx) noexcept;
[[nodiscard]] qreal freeBottom(const LayoutContext& ctx,
                               const QString& screenName,
                               qreal screenW,
                               qreal screenH,
                               qreal x0,
                               qreal x1);
[[nodiscard]] QVector<QRectF> blockers(const LayoutContext& ctx,
                                       const QString& screenName,
                                       qreal screenW,
                                       qreal screenH);
[[nodiscard]] QVector<QPointF> gridCells(qreal screenW, qreal screenH, const Metrics& metrics);
[[nodiscard]] bool isCellFree(const LayoutContext& ctx,
                              const Metrics& metrics,
                              const QPointF& cell,
                              const QString& screenName,
                              qreal screenW,
                              qreal screenH,
                              const QVector<QRectF>& occupied);
[[nodiscard]] QHash<QString, QPointF> computeLayout(const LayoutContext& ctx,
                                                    const Metrics& metrics,
                                                    const QStringList& itemNames,
                                                    const QHash<QString, QPointF>& places,
                                                    const QString& screenName,
                                                    qreal screenW,
                                                    qreal screenH);
[[nodiscard]] std::optional<QPointF> nearestFreePlace(const LayoutContext& ctx,
                                                      const Metrics& metrics,
                                                      const QString& name,
                                                      const QString& screenName,
                                                      qreal x,
                                                      qreal y,
                                                      qreal screenW,
                                                      qreal screenH,
                                                      const QHash<QString, QPointF>& currentLayout);
[[nodiscard]] PlaceResult placeNear(qreal w,
                                    qreal h,
                                    qreal px,
                                    qreal py,
                                    const LayoutContext& ctx,
                                    const QString& screenName,
                                    qreal screenW,
                                    qreal screenH);

// Folder theme & badge catalog (exact parity with DesktopFormat.js).
[[nodiscard]] const std::array<FolderPaletteEntry, 13>& folderPalette() noexcept;
[[nodiscard]] const FolderPaletteEntry* findFolderPalette(const QString& name) noexcept;
[[nodiscard]] const std::array<FolderSwatch, 7>& primaryFolderSwatches() noexcept;
[[nodiscard]] const std::array<FolderSwatch, 6>& extraFolderSwatches() noexcept;
[[nodiscard]] const FolderSwatch* findFolderSwatch(const QString& name) noexcept;
[[nodiscard]] QString folderPackColor(const QString& colorName);
[[nodiscard]] QColor folderBadgeTint(const QString& colorName);
[[nodiscard]] const std::vector<BadgeSection>& symbolSections() noexcept;
[[nodiscard]] const std::vector<BadgeSection>& emojiSections() noexcept;

// Renders the exact macOS-style layered vector folder icon with QPainter (zero Qt6::Svg).
[[nodiscard]] QImage renderFolderIcon(const QString& colorName, int physPx);

// Formatting helpers (exact parity with DesktopFormat.js).
[[nodiscard]] QString itemDisplayName(const QString& fileName, bool isApp);
[[nodiscard]] QString dirCountText(qint64 count);
[[nodiscard]] QString humanSize(qint64 bytes);
[[nodiscard]] QString formatTimestamp(qint64 epochSecs);
[[nodiscard]] QString kindLabel(const QString& fileName,
                                bool isDir,
                                bool isApp,
                                bool isLink,
                                bool isImage,
                                const QString& mimeType);
[[nodiscard]] QString mapSymbolToSystemGlyph(const QString& symKind);

} // namespace lerp::shell::desktop

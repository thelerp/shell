#pragma once

#include <QByteArray>
#include <QRectF>
#include <QSize>
#include <QString>

#include <cstdint>

namespace lerp::shell::contrast {

inline constexpr double kHysteresis = 1.2;
inline constexpr double kTieThreshold = 0.08;
inline constexpr double kSpreadMax = 0.5;

enum class Edge : std::uint8_t {
    Top = 0,
    Bottom,
    Left,
    Right,
};

enum class Tone : std::int8_t {
    Unknown = 0,
    DarkBackdrop = -1,
    LightBackdrop = 1,
};

struct RegionSample {
    bool valid = false;
    double luma = 0.0;
    double spread = 0.0;
};

// Normalized [0..1] rectangle inside the aspect-fill cropped wallpaper viewport.
struct NormalizedRect {
    double x = 0.0;
    double y = 0.0;
    double w = 1.0;
    double h = 1.0;
};

// Builds a normalized viewport rect for any screen edge strip (top/bottom/left/right panel, dock, etc.).
[[nodiscard]] NormalizedRect edgeStripRect(Edge edge,
                                           const QSize& screenSize,
                                           int thicknessPx,
                                           int edgeMarginPx = 0) noexcept;

// Converts an arbitrary screen-local pixel rect (widget, clock, card) into a normalized viewport rect.
[[nodiscard]] NormalizedRect screenRectNormalized(const QRectF& screenLocalRect,
                                                  const QSize& screenSize) noexcept;

// Perceptual contrast math (APCA).
[[nodiscard]] double srgbToLinearY(double s) noexcept;
[[nodiscard]] double apcaWhiteContrast(double s) noexcept;
[[nodiscard]] double apcaDarkContrast(double s) noexcept;

// Hysteresis-aware tone selection (LightBackdrop -> dark ink, DarkBackdrop -> light ink).
[[nodiscard]] Tone pickTone(Tone prevTone, double luma, double spread, bool darkMode) noexcept;
[[nodiscard]] bool prefersDarkForeground(Tone tone, bool fallback, bool darkMode) noexcept;

// Blends a sampled wallpaper region behind a semi-transparent surface (e.g. tinted glass).
[[nodiscard]] RegionSample blendWithSurface(const RegionSample& wall,
                                            double surfaceLuma,
                                            double surfaceAlpha) noexcept;

// Samples any normalized region of a static wallpaper after center aspect-fill cropping for screenSize.
// Caches the downscaled RGB image so multiple surfaces on the same wallpaper decode the image once.
[[nodiscard]] RegionSample sampleWallpaperRegion(const QString& imagePath,
                                                 const QSize& screenSize,
                                                 const NormalizedRect& region);

// Parses an awww cache blob (NUL-delimited fields ending in the image path).
[[nodiscard]] QString parseAwwwCachePath(const QByteArray& blob);

// Zero-subprocess lookup of the currently displayed awww wallpaper for screenName, with optional fallback.
[[nodiscard]] QString resolveWallpaperPath(const QString& screenName,
                                           const QString& fallbackPath = {});

// Stateful per-surface contrast tracker handling hysteresis and wallpaper-change resets.
class SurfaceContrastTracker {
public:
    struct Result {
        bool darkForeground = false; // true = dark ink on bright backdrop, false = white ink on dark backdrop
        bool usedFallback = true;
        RegionSample sample;
    };

    void reset() noexcept {
        m_tone = Tone::Unknown;
        m_lastWallpaper.clear();
    }

    [[nodiscard]] Result evaluate(const QString& screenName,
                                  const QSize& screenSize,
                                  const NormalizedRect& region,
                                  bool darkMode,
                                  bool enabled = true,
                                  const QString& fallbackWallpaper = {},
                                  double surfaceLuma = 0.0,
                                  double surfaceAlpha = 0.0,
                                  bool resetHysteresis = false);

private:
    Tone m_tone = Tone::Unknown;
    QString m_lastWallpaper;
};

} // namespace lerp::shell::contrast

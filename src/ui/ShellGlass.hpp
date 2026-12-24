#pragma once

#include "ShellContext.hpp"

#include <lerp/kit/Glass.hpp>
#include <lerp/kit/LerpKit.hpp>

#include <QColor>
#include <QString>

#include <algorithm>

namespace lerp::shell {

using OverlayPalette = lerp::kit::OverlayPalette;
using lerp::kit::overlayPalette;
using GlassSurface = lerp::kit::GlassSurface;
using lerp::kit::syncGlassSurface;

[[nodiscard]] inline QColor withAlpha(QColor color, int alpha) noexcept {
    color.setAlpha(std::clamp(alpha, 0, 255));
    return color;
}

[[nodiscard]] inline QColor withAlphaF(QColor color, qreal alpha) noexcept {
    color.setAlphaF(std::clamp(alpha, 0.0, 1.0));
    return color;
}

[[nodiscard]] inline QColor roleColor(lerp::kit::ColorRole role, int alpha = -1) {
    QColor c = lerp::kit::resolveColor(role);
    if (alpha >= 0) c.setAlpha(std::clamp(alpha, 0, 255));
    return c;
}

// Single canonical shell appearance & policy queries mapping TypedSettings + active
// PluginHost ThemeTokenPatch to LerpKit's OverlayPalette & Theme.
namespace policy {

inline constexpr int kMemoryTrimDelayMs = 1500;

[[nodiscard]] bool isDark(const ShellContext& ctx);
[[nodiscard]] bool isGlassEnabled(const ShellContext& ctx);
[[nodiscard]] bool isReduceTransparency(const ShellContext& ctx);
[[nodiscard]] bool isReduceMotion(const ShellContext& ctx);
[[nodiscard]] bool isCcGlassDark(const ShellContext& ctx);
[[nodiscard]] QColor accentColor(const ShellContext& ctx);
[[nodiscard]] OverlayPalette palette(const ShellContext& ctx, bool forceDarkGlass = false);
[[nodiscard]] inline lerp::kit::Palette themePalette(bool dark, const QColor& accent = {}) {
    return lerp::kit::Theme::paletteFor(dark, accent);
}
[[nodiscard]] double maxSinkVolume(const ShellContext& ctx);
[[nodiscard]] QString resolveCurrentWallpaperPath(const ShellContext& ctx);
void syncPairedWallpaper(const ShellContext& ctx);

} // namespace policy

} // namespace lerp::shell

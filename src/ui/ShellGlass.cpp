#include "ui/ShellGlass.hpp"

#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"
#include "plugins/PluginHost.hpp"

#include <lerp/core/TypedSettings.h>
#include <lerp/kit/LerpKit.hpp>

#include <QFileInfo>

#include <algorithm>

namespace lerp::shell {

namespace policy {

bool isDark(const ShellContext& ctx) {
    if (ctx.plugins) {
        const auto patch = ctx.plugins->activeThemePatch();
        if (patch.valid && patch.dark.has_value()) return *patch.dark;
    }
    if (ctx.settings) {
        return ctx.settings->bar().darkMode.get();
    }
    return lerp::kit::Theme::instance().isDark();
}

bool isGlassEnabled(const ShellContext& ctx) {
    if (ctx.settings) {
        return ctx.settings->glass().enabled.get();
    }
    return lerp::kit::Theme::instance().glassEnabled();
}

bool isReduceTransparency(const ShellContext& ctx) {
    if (ctx.plugins) {
        const auto patch = ctx.plugins->activeThemePatch();
        if (patch.valid && patch.reduceTransparency.has_value()) return *patch.reduceTransparency;
    }
    const bool s = ctx.settings && ctx.settings->glass().reduceTransparency.get();
    return s || lerp::kit::Theme::instance().reduceTransparency();
}

bool isReduceMotion(const ShellContext& ctx) {
    if (ctx.plugins) {
        const auto patch = ctx.plugins->activeThemePatch();
        if (patch.valid && patch.reduceMotion.has_value()) return *patch.reduceMotion;
    }
    const bool barRm = ctx.settings && ctx.settings->bar().reduceMotion.get();
    const bool appRm = ctx.settings && ctx.settings->appearance().reduceMotion.get();
    return barRm || appRm || lerp::kit::Theme::instance().reduceMotion();
}

bool isCcGlassDark(const ShellContext& ctx) {
    return (isGlassEnabled(ctx) && !isReduceTransparency(ctx)) ? true : isDark(ctx);
}

QColor accentColor(const ShellContext& ctx) {
    if (ctx.plugins) {
        const auto patch = ctx.plugins->activeThemePatch();
        if (patch.valid && patch.accent.has_value() && patch.accent->isValid()) return *patch.accent;
    }
    if (ctx.settings) {
        const QString raw = ctx.settings->bar().accent.get().trimmed();
        if (!raw.isEmpty()) {
            const QColor c(raw);
            if (c.isValid()) return c;
        }
    }
    return lerp::kit::Theme::instance().palette().accent;
}

OverlayPalette palette(const ShellContext& ctx, bool forceDarkGlass) {
    const bool dark = forceDarkGlass ? isCcGlassDark(ctx) : isDark(ctx);
    return overlayPalette(dark, accentColor(ctx));
}

double maxSinkVolume(const ShellContext& ctx) {
    return (ctx.settings && ctx.settings->system().overamplification.get()) ? 1.5 : 1.0;
}

QString resolveCurrentWallpaperPath(const ShellContext& ctx) {
    if (!ctx.settings) return {};
    const auto& bar = ctx.settings->bar();
    const auto tryPath = [](const QString& raw) -> QString {
        const QString p = sys::expandHomePath(raw);
        if (!p.isEmpty() && QFileInfo::exists(p) && QFileInfo(p).isFile()) {
            return QFileInfo(p).absoluteFilePath();
        }
        return {};
    };

    if (const QString p = tryPath(bar.wallpaperPath.get()); !p.isEmpty()) return p;
    if (const QString p = tryPath(bar.darkMode.get() ? bar.wpPairDark.get() : bar.wpPairLight.get()); !p.isEmpty()) return p;
    if (const QString p = tryPath(bar.wpRestorePath.get()); !p.isEmpty()) return p;
    return {};
}

void syncPairedWallpaper(const ShellContext& ctx) {
    if (!ctx.settings) return;
    const auto& bar = ctx.settings->bar();
    const QString mode = bar.wallpaperAppearance.get().trimmed().toLower();
    bool wantDark = bar.darkMode.get();
    if (mode == QLatin1String("dark")) {
        wantDark = true;
    } else if (mode == QLatin1String("light")) {
        wantDark = false;
    } else if (!mode.isEmpty() && mode != QLatin1String("auto")) {
        return;
    }

    const QString current = sys::expandHomePath(bar.wallpaperPath.get());
    const QString pairDark = sys::expandHomePath(bar.wpPairDark.get());
    const QString pairLight = sys::expandHomePath(bar.wpPairLight.get());

    QString target;
    if (!pairDark.isEmpty() && !pairLight.isEmpty()) {
        const QString cand = wantDark ? pairDark : pairLight;
        if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
            target = cand;
        }
    }
    if (target.isEmpty() && !current.isEmpty()) {
        target = sys::findOppositeWallpaperSibling(current, wantDark);
    }
    if (target.isEmpty()) return;

    const QFileInfo targetInfo(target);
    if (!targetInfo.exists() || !targetInfo.isFile()) return;
    const QString targetAbs = targetInfo.absoluteFilePath();
    const QString currentAbs = current.isEmpty() ? QString() : QFileInfo(current).absoluteFilePath();
    if (targetAbs == currentAbs) return;

    ctx.settings->set(QStringLiteral("bar.wallpaperPath"), targetAbs);
    if (ctx.actions) {
        ctx.actions->applyWallpaper(targetAbs, {}, bar.wallpaperCmd.get());
    }
}

} // namespace policy

} // namespace lerp::shell

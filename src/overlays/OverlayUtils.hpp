#pragma once

#include "ShellContext.hpp"
#include "platform/SystemActions.hpp"
#include "ui/LayerPlacement.hpp"

#include <lerp/kit/Glass.hpp>
#include <lerp/kit/ShellControls.hpp>

#include <QImage>
#include <QString>
#include <QVector>

class IconCache;
class QQuickItem;

namespace lerp::shell {

using OverlayPalette = lerp::kit::OverlayPalette;
using lerp::kit::overlayPalette;
using DismissLayer = lerp::kit::DismissLayer;
using InteractiveItem = lerp::kit::InteractiveArea;
using GlassSlider = lerp::kit::CapsuleSlider;
using lerp::kit::syncGlassSurface;

[[nodiscard]] QImage resolveAppIcon(const QString& iconName,
                                    const QString& appId,
                                    int physPx,
                                    IconCache* iconCache = nullptr);

[[nodiscard]] const QVector<InstalledApp>& cachedInstalledApps();

[[nodiscard]] QImage loadScaledImage(const QString& path, int maxDim);

void disposeQuickItem(QQuickItem* item);

} // namespace lerp::shell

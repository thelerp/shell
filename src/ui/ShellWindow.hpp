#pragma once

#include "ShellContext.hpp"
#include "ui/ShellGlass.hpp"
#include "ui/ShellMotion.hpp"

#include <lerp/kit/ShellControls.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QString>

class QScreen;

namespace lerp::shell {

using DismissLayer = lerp::kit::DismissLayer;
using ShellLayerWindow = lerp::kit::LayerWindow;

// Shell-scoped specialization of lerp::kit::OverlayWindow adding ShellContext
// appearance signal binding and Hyprland focused-monitor resolution.
class OverlayWindowBase : public lerp::kit::OverlayWindow {
    Q_OBJECT

public:
    explicit OverlayWindowBase(const ShellContext& ctx,
                               bool useDismissLayer = true,
                               QWindow* parent = nullptr);
    ~OverlayWindowBase() override = default;

protected:
    virtual void onAppearanceChanged() {}

    [[nodiscard]] QScreen* resolveTargetScreen(QScreen* preferred = nullptr) const;
    void bindAppearanceSignals();

    [[nodiscard]] bool isDark() const { return policy::isDark(m_ctx); }
    [[nodiscard]] bool isGlassEnabled() const { return policy::isGlassEnabled(m_ctx); }
    [[nodiscard]] bool isReduceTransparency() const { return policy::isReduceTransparency(m_ctx); }
    [[nodiscard]] bool isReduceMotion() const { return policy::isReduceMotion(m_ctx); }
    [[nodiscard]] bool isCcGlassDark() const { return policy::isCcGlassDark(m_ctx); }
    [[nodiscard]] OverlayPalette currentPalette(bool forceDarkGlass = false) const {
        return policy::palette(m_ctx, forceDarkGlass);
    }

    const ShellContext& m_ctx;
};

} // namespace lerp::shell

#include "ui/ShellWindow.hpp"

#include "platform/ShellSystemUtils.hpp"

#include <lerp/core/TypedSettings.h>
#include <lerp/kit/LerpKit.hpp>

namespace lerp::shell {

OverlayWindowBase::OverlayWindowBase(const ShellContext& ctx,
                                     bool useDismissLayer,
                                     QWindow* parent)
    : lerp::kit::OverlayWindow(useDismissLayer, parent)
    , m_ctx(ctx) {}

QScreen* OverlayWindowBase::resolveTargetScreen(QScreen* preferred) const {
    return sys::focusedScreen(m_ctx.hypr, preferred);
}

void OverlayWindowBase::bindAppearanceSignals() {
    connect(&lerp::kit::Theme::instance(), &lerp::kit::Theme::changed,
            this, &OverlayWindowBase::onAppearanceChanged);
    if (!m_ctx.settings) return;
    auto& bar = m_ctx.settings->bar();
    bar.darkMode.observe(this, [this]() { onAppearanceChanged(); });
    bar.accent.observe(this, [this]() { onAppearanceChanged(); });
    auto& glass = m_ctx.settings->glass();
    glass.enabled.observe(this, [this]() { onAppearanceChanged(); });
    glass.reduceTransparency.observe(this, [this]() { onAppearanceChanged(); });
}

} // namespace lerp::shell

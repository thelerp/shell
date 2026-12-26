#pragma once

#include "panels/PanelModule.hpp"

#include <memory>

namespace lerp::shell {

[[nodiscard]] std::unique_ptr<PanelModule> createDockAppsModule(const PanelModuleConfig& cfg,
                                                                const ShellContext& ctx,
                                                                QQuickItem* parentItem,
                                                                PanelModuleCallbacks cb);

} // namespace lerp::shell

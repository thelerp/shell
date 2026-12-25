#pragma once

#include "panels/PanelModule.hpp"

#include <memory>

namespace lerp::shell {

[[nodiscard]] std::unique_ptr<PanelModule> createTaskbarAppsModule(const PanelModuleConfig& cfg,
                                                                   const ShellContext& ctx,
                                                                   QQuickItem* parentItem,
                                                                   PanelModuleCallbacks callbacks);

} // namespace lerp::shell

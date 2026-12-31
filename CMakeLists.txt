cmake_minimum_required(VERSION 3.24)
project(lerp-shell VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Quick Network DBus Test)
find_package(LerpKit REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(POLKIT_AGENT QUIET IMPORTED_TARGET polkit-agent-1 polkit-gobject-1)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

function(_lerp_find_protocol out_var sys_path vendored_name)
    if(EXISTS "${sys_path}")
        set(${out_var} "${sys_path}" PARENT_SCOPE)
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/protocols/${vendored_name}")
        set(${out_var} "${CMAKE_CURRENT_SOURCE_DIR}/protocols/${vendored_name}" PARENT_SCOPE)
    else()
        message(FATAL_ERROR "Missing Wayland protocol XML: ${sys_path} (and protocols/${vendored_name})")
    endif()
endfunction()

_lerp_find_protocol(EXT_IDLE_XML
    "/usr/share/wayland-protocols/staging/ext-idle-notify/ext-idle-notify-v1.xml"
    "ext-idle-notify-v1.xml")
set(EXT_IDLE_HEADER "${CMAKE_CURRENT_BINARY_DIR}/ext-idle-notify-v1-client-protocol.h")
set(EXT_IDLE_CODE "${CMAKE_CURRENT_BINARY_DIR}/ext-idle-notify-v1-protocol.c")

add_custom_command(
    OUTPUT "${EXT_IDLE_HEADER}"
    COMMAND "${WAYLAND_SCANNER}" client-header "${EXT_IDLE_XML}" "${EXT_IDLE_HEADER}"
    DEPENDS "${EXT_IDLE_XML}"
    COMMENT "Generating ext-idle-notify-v1 client header"
)
add_custom_command(
    OUTPUT "${EXT_IDLE_CODE}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${EXT_IDLE_XML}" "${EXT_IDLE_CODE}"
    DEPENDS "${EXT_IDLE_XML}"
    COMMENT "Generating ext-idle-notify-v1 protocol glue"
)

_lerp_find_protocol(HYPR_GS_XML
    "/usr/share/hyprland-protocols/protocols/hyprland-global-shortcuts-v1.xml"
    "hyprland-global-shortcuts-v1.xml")
set(HYPR_GS_HEADER "${CMAKE_CURRENT_BINARY_DIR}/hyprland-global-shortcuts-v1-client-protocol.h")
set(HYPR_GS_CODE "${CMAKE_CURRENT_BINARY_DIR}/hyprland-global-shortcuts-v1-protocol.c")

add_custom_command(
    OUTPUT "${HYPR_GS_HEADER}"
    COMMAND "${WAYLAND_SCANNER}" client-header "${HYPR_GS_XML}" "${HYPR_GS_HEADER}"
    DEPENDS "${HYPR_GS_XML}"
    COMMENT "Generating hyprland-global-shortcuts-v1 client header"
)
add_custom_command(
    OUTPUT "${HYPR_GS_CODE}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${HYPR_GS_XML}" "${HYPR_GS_CODE}"
    DEPENDS "${HYPR_GS_XML}"
    COMMENT "Generating hyprland-global-shortcuts-v1 protocol glue"
)

set(WLR_FT_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-foreign-toplevel-management-unstable-v1.xml")
set(WLR_FT_HEADER "${CMAKE_CURRENT_BINARY_DIR}/wlr-foreign-toplevel-management-unstable-v1-client-protocol.h")
set(WLR_FT_CODE "${CMAKE_CURRENT_BINARY_DIR}/wlr-foreign-toplevel-management-unstable-v1-protocol.c")

add_custom_command(
    OUTPUT "${WLR_FT_HEADER}"
    COMMAND "${WAYLAND_SCANNER}" client-header "${WLR_FT_XML}" "${WLR_FT_HEADER}"
    DEPENDS "${WLR_FT_XML}"
    COMMENT "Generating wlr-foreign-toplevel-management-unstable-v1 client header"
)
add_custom_command(
    OUTPUT "${WLR_FT_CODE}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${WLR_FT_XML}" "${WLR_FT_CODE}"
    DEPENDS "${WLR_FT_XML}"
    COMMENT "Generating wlr-foreign-toplevel-management-unstable-v1 protocol glue"
)

_lerp_find_protocol(EXT_FT_XML
    "/usr/share/wayland-protocols/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml"
    "ext-foreign-toplevel-list-v1.xml")
set(EXT_FT_HEADER "${CMAKE_CURRENT_BINARY_DIR}/ext-foreign-toplevel-list-v1-client-protocol.h")
set(EXT_FT_CODE "${CMAKE_CURRENT_BINARY_DIR}/ext-foreign-toplevel-list-v1-protocol.c")

add_custom_command(
    OUTPUT "${EXT_FT_HEADER}"
    COMMAND "${WAYLAND_SCANNER}" client-header "${EXT_FT_XML}" "${EXT_FT_HEADER}"
    DEPENDS "${EXT_FT_XML}"
    COMMENT "Generating ext-foreign-toplevel-list-v1 client header"
)
add_custom_command(
    OUTPUT "${EXT_FT_CODE}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${EXT_FT_XML}" "${EXT_FT_CODE}"
    DEPENDS "${EXT_FT_XML}"
    COMMENT "Generating ext-foreign-toplevel-list-v1 protocol glue"
)

_lerp_find_protocol(HYPR_TM_XML
    "/usr/share/hyprland-protocols/protocols/hyprland-toplevel-mapping-v1.xml"
    "hyprland-toplevel-mapping-v1.xml")
set(HYPR_TM_HEADER "${CMAKE_CURRENT_BINARY_DIR}/hyprland-toplevel-mapping-v1-client-protocol.h")
set(HYPR_TM_CODE "${CMAKE_CURRENT_BINARY_DIR}/hyprland-toplevel-mapping-v1-protocol.c")

add_custom_command(
    OUTPUT "${HYPR_TM_HEADER}"
    COMMAND "${WAYLAND_SCANNER}" client-header "${HYPR_TM_XML}" "${HYPR_TM_HEADER}"
    DEPENDS "${HYPR_TM_XML}"
    COMMENT "Generating hyprland-toplevel-mapping-v1 client header"
)
add_custom_command(
    OUTPUT "${HYPR_TM_CODE}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${HYPR_TM_XML}" "${HYPR_TM_CODE}"
    DEPENDS "${HYPR_TM_XML}"
    COMMENT "Generating hyprland-toplevel-mapping-v1 protocol glue"
)

find_package(LerpCore REQUIRED)

# Build-time ABI signature hashing all public Plugin SDK headers + LerpKit ABI tag.
set(_LERP_PLUGIN_SDK_HASH_INPUT "LERPKIT_ABI_TAG=${LERPKIT_ABI_TAG}\n")
foreach(_hdr
    "${CMAKE_CURRENT_SOURCE_DIR}/src/plugins/PluginTypes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/plugins/PluginApi.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/plugins/SDK.hpp")
    file(SHA256 "${_hdr}" _hdr_sha)
    string(APPEND _LERP_PLUGIN_SDK_HASH_INPUT "${_hdr_sha}\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_hdr}")
endforeach()
string(SHA256 _LERP_PLUGIN_SDK_SHA256 "${_LERP_PLUGIN_SDK_HASH_INPUT}")
string(SUBSTRING "${_LERP_PLUGIN_SDK_SHA256}" 0 8 _LERP_PLUGIN_API_HEX)
set(_LERP_PLUGIN_ABI_HASH_HEADER "${CMAKE_CURRENT_BINARY_DIR}/plugins/PluginAbiHash.hpp")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins")
set(_LERP_PLUGIN_ABI_HASH_CONTENT
"#pragma once
#include <cstdint>
namespace lerp::shell::plugin {
// Generated from SHA-256 of PluginTypes.hpp + PluginApi.hpp + SDK.hpp + LERPKIT_ABI_TAG (${LERPKIT_ABI_TAG}).
inline constexpr std::uint32_t kGeneratedPluginApiSignature = 0x${_LERP_PLUGIN_API_HEX}u;
} // namespace lerp::shell::plugin
")
set(_LERP_WRITE_ABI_HASH TRUE)
if(EXISTS "${_LERP_PLUGIN_ABI_HASH_HEADER}")
    file(READ "${_LERP_PLUGIN_ABI_HASH_HEADER}" _LERP_EXISTING_ABI_HASH)
    if(_LERP_EXISTING_ABI_HASH STREQUAL _LERP_PLUGIN_ABI_HASH_CONTENT)
        set(_LERP_WRITE_ABI_HASH FALSE)
    endif()
endif()
if(_LERP_WRITE_ABI_HASH)
    file(WRITE "${_LERP_PLUGIN_ABI_HASH_HEADER}" "${_LERP_PLUGIN_ABI_HASH_CONTENT}")
endif()

add_library(lerp_shell_platform STATIC
    src/platform/HyprClient.hpp
    src/platform/HyprClient.cpp
    src/platform/IpcServer.hpp
    src/platform/IpcServer.cpp
    src/platform/TrayWatcher.hpp
    src/platform/TrayWatcher.cpp
    src/platform/MprisClient.hpp
    src/platform/MprisClient.cpp
    src/platform/NotifDaemon.hpp
    src/platform/NotifDaemon.cpp
    src/platform/IdleController.hpp
    src/platform/IdleController.cpp
    src/platform/SessionLockMonitor.hpp
    src/platform/SessionLockMonitor.cpp
    src/platform/WellbeingService.hpp
    src/platform/WellbeingService.cpp
    src/platform/AppCatalog.hpp
    src/platform/AppCatalog.cpp
    src/platform/DesktopPolicyService.hpp
    src/platform/DesktopPolicyService.cpp
    src/platform/EdgeVisibility.hpp
    src/platform/EdgeVisibility.cpp
    src/platform/IdleWayland.h
    src/platform/IdleWayland.c
    src/platform/GlobalShortcuts.hpp
    src/platform/GlobalShortcuts.cpp
    src/platform/GlobalShortcutsWayland.h
    src/platform/GlobalShortcutsWayland.c
    src/platform/ForeignToplevelClient.hpp
    src/platform/ForeignToplevelClient.cpp
    src/platform/ForeignToplevelWayland.h
    src/platform/ForeignToplevelWayland.c
    src/platform/PortalBridge.hpp
    src/platform/PortalBridge.cpp
    src/platform/PolkitAgent.hpp
    src/platform/PolkitAgent.cpp
    src/platform/NetworkSecretAgent.hpp
    src/platform/NetworkSecretAgent.cpp
    src/platform/PrivacyMonitor.hpp
    src/platform/PrivacyMonitor.cpp
    src/platform/ShellSystemUtils.hpp
    src/platform/ShellSystemUtils.cpp
    src/platform/SystemActions.hpp
    src/platform/SystemActions.cpp
    src/platform/SystemdNotify.hpp
    src/platform/SystemdNotify.cpp
    src/platform/WallpaperContrast.hpp
    src/platform/WallpaperContrast.cpp
    src/platform/WatchedJsonFile.hpp
    src/platform/WatchedJsonFile.cpp
    src/panels/PanelConfig.hpp
    src/panels/PanelConfig.cpp
    src/panels/ScreenPool.hpp
    src/panels/ScreenPool.cpp
    src/panels/PanelLayoutStore.hpp
    src/panels/PanelLayoutStore.cpp
    src/surfaces/DockModel.hpp
    src/surfaces/DockModel.cpp
    src/surfaces/DesktopLayout.hpp
    src/surfaces/DesktopLayout.cpp
    src/surfaces/DesktopStateStore.hpp
    src/surfaces/DesktopStateStore.cpp
    src/overlays/ControlCenterLayout.hpp
    src/overlays/ControlCenterLayout.cpp
    src/overlays/NotificationGrouping.hpp
    src/overlays/NotificationGrouping.cpp
    src/overlays/SpotlightSearch.hpp
    src/overlays/SpotlightSearch.cpp
    src/plugins/PluginTypes.hpp
    src/plugins/PluginApi.hpp
    src/plugins/PluginRegistry.hpp
    src/plugins/PluginRegistry.cpp
    "${EXT_IDLE_HEADER}"
    "${EXT_IDLE_CODE}"
    "${HYPR_GS_HEADER}"
    "${HYPR_GS_CODE}"
    "${WLR_FT_HEADER}"
    "${WLR_FT_CODE}"
    "${EXT_FT_HEADER}"
    "${EXT_FT_CODE}"
    "${HYPR_TM_HEADER}"
    "${HYPR_TM_CODE}"
)

target_include_directories(lerp_shell_platform
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}
)

# Deliberately link only non-QML Qt6 modules.
target_link_libraries(lerp_shell_platform
    PUBLIC
        Qt6::Core
        Qt6::Gui
        Qt6::Network
        Qt6::DBus
        PkgConfig::WAYLAND_CLIENT
)
if(TARGET PkgConfig::POLKIT_AGENT)
    target_compile_definitions(lerp_shell_platform PRIVATE LERP_HAVE_POLKIT_AGENT=1)
    target_link_libraries(lerp_shell_platform PRIVATE PkgConfig::POLKIT_AGENT)
endif()

lerp_apply_hardening(lerp_shell_platform)

add_executable(lerp-shell
    src/main.cpp
    src/ShellApp.hpp
    src/ShellApp.cpp
    src/ShellActionRegistry.hpp
    src/ShellSystemState.hpp
    src/ShellSystemState.cpp
    src/ShellIpc.cpp
    src/ShellContext.hpp
    src/ui/LayerPlacement.hpp
    src/ui/LayerPlacement.cpp
    src/ui/ShellGlass.hpp
    src/ui/ShellGlass.cpp
    src/ui/ShellWindow.hpp
    src/ui/ShellWindow.cpp
    src/ui/ShellWidgets.hpp
    src/ui/ShellMotion.hpp
    src/panels/PanelModule.hpp
    src/panels/PanelWindow.hpp
    src/panels/PanelWindow.cpp
    src/panels/PanelManager.hpp
    src/panels/PanelManager.cpp
    src/panels/modules/BarBuiltins.cpp
    src/panels/modules/DockAppsModule.hpp
    src/panels/modules/DockAppsModule.cpp
    src/panels/modules/TaskbarModule.hpp
    src/panels/modules/TaskbarModule.cpp
    src/surfaces/BarItems.hpp
    src/surfaces/BarItems.cpp
    src/surfaces/DockIconRenderer.hpp
    src/surfaces/DockIconRenderer.cpp
    src/surfaces/DesktopWindow.hpp
    src/surfaces/DesktopWindow.cpp
    src/surfaces/DesktopSheets.hpp
    src/surfaces/DesktopSheets.cpp
    src/surfaces/OsdWindow.hpp
    src/surfaces/OsdWindow.cpp
    src/overlays/OverlayUtils.hpp
    src/overlays/OverlayUtils.cpp
    src/overlays/ControlCenterWindow.hpp
    src/overlays/ControlCenterInternal.hpp
    src/overlays/ControlCenterWindow.cpp
    src/overlays/ControlCenterTiles.cpp
    src/overlays/ControlCenterSync.cpp
    src/overlays/ControlCenterGalleryWindow.hpp
    src/overlays/ControlCenterGalleryWindow.cpp
    src/overlays/NotificationWindow.hpp
    src/overlays/NotificationWindow.cpp
    src/overlays/SpotlightWindow.hpp
    src/overlays/SpotlightInternal.hpp
    src/overlays/SpotlightWindow.cpp
    src/overlays/SpotlightResults.cpp
    src/overlays/SpotlightApps.cpp
    src/overlays/PopoverWindows.hpp
    src/overlays/PopoverWindows.cpp
    src/overlays/ContextMenuWindow.hpp
    src/overlays/ContextMenuWindow.cpp
    src/overlays/SwitcherWindow.hpp
    src/overlays/SwitcherWindow.cpp
    src/overlays/WallpaperWindow.hpp
    src/overlays/WallpaperWindow.cpp
    src/overlays/SystemDialogs.hpp
    src/overlays/SystemDialogInternal.hpp
    src/overlays/SystemDialogs.cpp
    src/overlays/SystemDialogSystem.cpp
    src/overlays/SystemDialogAppChooser.cpp
    src/overlays/SystemDialogScreenShare.cpp
    src/plugins/PluginElfAbi.hpp
    src/plugins/PluginElfAbi.cpp
    src/plugins/PluginHostIo.hpp
    src/plugins/PluginHostIo.cpp
    src/plugins/PluginHost.hpp
    src/plugins/PluginHost.cpp
    src/plugins/PluginIpc.cpp
    src/plugins/PluginWindows.hpp
    src/plugins/PluginWindows.cpp
    src/plugins/BuiltinPlugins.hpp
    src/plugins/BuiltinPlugins.cpp
)

target_include_directories(lerp-shell
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}
)

target_link_libraries(lerp-shell
    PRIVATE
        lerp_shell_platform
        Lerp::Kit
        Lerp::SettingsCore
        Lerp::SystemCore
        Lerp::SystemBridges
        Lerp::FilesCore
        Qt6::Core
        Qt6::Gui
        Qt6::Network
        Qt6::DBus
)

lerp_apply_hardening(lerp-shell)
option(LERP_SHELL_ENABLE_PCH "Enable precompiled <lerp/kit/UI.hpp> header for lerp-shell" ON)
if(LERP_SHELL_ENABLE_PCH)
    target_precompile_headers(lerp-shell PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:<lerp/kit/UI.hpp>>")
endif()
target_link_options(lerp-shell PRIVATE -Wl,--as-needed)
set_target_properties(lerp-shell PROPERTIES
    INSTALL_RPATH "$ORIGIN/../lib"
    INSTALL_RPATH_USE_LINK_PATH OFF
)

add_executable(lerp-shell-ctl
    src/cli/CliCommon.hpp
    src/cli/CliFormat.cpp
    src/cli/CliHelp.cpp
    src/cli/CliCompletions.cpp
    src/cli/CliPluginCmds.cpp
    src/cli/lerp_shell_ctl.cpp
    src/plugins/PluginElfAbi.hpp
    src/plugins/PluginElfAbi.cpp
)

target_include_directories(lerp-shell-ctl
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}
        "${LERP_CORE_PREFIX}/include"
)

target_link_libraries(lerp-shell-ctl
    PRIVATE
        Qt6::Core
        Qt6::Network
)

lerp_apply_hardening(lerp-shell-ctl)

install(TARGETS lerp-shell lerp-shell-ctl
    RUNTIME DESTINATION bin
)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/presets")
    install(DIRECTORY presets/
        DESTINATION share/lerp/presets
        FILES_MATCHING PATTERN "*.json"
    )
endif()

install(FILES
    ${_LERP_PLUGIN_ABI_HASH_HEADER}
    src/plugins/PluginElfAbi.hpp
    src/plugins/PluginTypes.hpp
    src/plugins/PluginApi.hpp
    src/plugins/SDK.hpp
    DESTINATION include/lerp/shell/plugins
)

include(CMakePackageConfigHelpers)
configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/LerpPluginSDKConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/LerpPluginSDKConfig.cmake
    INSTALL_DESTINATION lib/cmake/LerpPluginSDK
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/LerpPluginSDKConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/LerpPluginSDKConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/LerpPluginSDKConfigVersion.cmake
    DESTINATION lib/cmake/LerpPluginSDK
)

include(CTest)

if(BUILD_TESTING)
    add_executable(tst_hypr_client tests/tst_hypr_client.cpp)
    target_link_libraries(tst_hypr_client PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_hypr_client)
    add_test(NAME tst_hypr_client COMMAND tst_hypr_client)
    set_tests_properties(tst_hypr_client PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_panel_layout tests/tst_panel_layout.cpp)
    target_link_libraries(tst_panel_layout PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_panel_layout)
    add_test(NAME tst_panel_layout COMMAND tst_panel_layout)
    set_tests_properties(tst_panel_layout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_desktop_policy tests/tst_desktop_policy.cpp)
    target_link_libraries(tst_desktop_policy PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_desktop_policy)
    add_test(NAME tst_desktop_policy COMMAND tst_desktop_policy)
    set_tests_properties(tst_desktop_policy PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_ipc tests/tst_ipc.cpp)
    target_link_libraries(tst_ipc PRIVATE lerp_shell_platform Qt6::Test)
    target_compile_definitions(tst_ipc PRIVATE LERP_SHELL_CTL_PATH="$<TARGET_FILE:lerp-shell-ctl>")
    lerp_apply_hardening(tst_ipc)
    add_test(NAME tst_ipc COMMAND tst_ipc)
    set_tests_properties(tst_ipc PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_dock_math tests/tst_dock_math.cpp)
    target_link_libraries(tst_dock_math PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_dock_math)
    add_test(NAME tst_dock_math COMMAND tst_dock_math)
    set_tests_properties(tst_dock_math PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_desktop_layout tests/tst_desktop_layout.cpp)
    target_link_libraries(tst_desktop_layout PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_desktop_layout)
    add_test(NAME tst_desktop_layout COMMAND tst_desktop_layout)
    set_tests_properties(tst_desktop_layout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_notif_daemon tests/tst_notif_daemon.cpp)
    target_link_libraries(tst_notif_daemon PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_notif_daemon)
    add_test(NAME tst_notif_daemon COMMAND tst_notif_daemon)
    set_tests_properties(tst_notif_daemon PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_spotlight_search tests/tst_spotlight_search.cpp)
    target_link_libraries(tst_spotlight_search PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_spotlight_search)
    add_test(NAME tst_spotlight_search COMMAND tst_spotlight_search)
    set_tests_properties(tst_spotlight_search PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_global_shortcuts tests/tst_global_shortcuts.cpp)
    target_link_libraries(tst_global_shortcuts PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_global_shortcuts)
    add_test(NAME tst_global_shortcuts COMMAND tst_global_shortcuts)
    set_tests_properties(tst_global_shortcuts PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_portal_bridge tests/tst_portal_bridge.cpp)
    target_link_libraries(tst_portal_bridge PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_portal_bridge)
    add_test(NAME tst_portal_bridge COMMAND tst_portal_bridge)
    set_tests_properties(tst_portal_bridge PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_cc_layout tests/tst_cc_layout.cpp)
    target_link_libraries(tst_cc_layout PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_cc_layout)
    add_test(NAME tst_cc_layout COMMAND tst_cc_layout)
    set_tests_properties(tst_cc_layout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_shell_motion tests/tst_shell_motion.cpp)
    target_link_libraries(tst_shell_motion PRIVATE lerp_shell_platform Lerp::Kit Qt6::Test)
    lerp_apply_hardening(tst_shell_motion)
    set_target_properties(tst_shell_motion PROPERTIES
        BUILD_RPATH "${LERP_CORE_PREFIX}/lib"
        INSTALL_RPATH "${LERP_CORE_PREFIX}/lib"
        INSTALL_RPATH_USE_LINK_PATH TRUE
    )
    add_test(NAME tst_shell_motion COMMAND tst_shell_motion)
    set_tests_properties(tst_shell_motion PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_shell_utils tests/tst_shell_utils.cpp)
    target_link_libraries(tst_shell_utils PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_shell_utils)
    add_test(NAME tst_shell_utils COMMAND tst_shell_utils)
    set_tests_properties(tst_shell_utils PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_system_actions tests/tst_system_actions.cpp)
    target_link_libraries(tst_system_actions PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_system_actions)
    add_test(NAME tst_system_actions COMMAND tst_system_actions)
    set_tests_properties(tst_system_actions PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_systemd_notify tests/tst_systemd_notify.cpp)
    target_link_libraries(tst_systemd_notify PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_systemd_notify)
    add_test(NAME tst_systemd_notify COMMAND tst_systemd_notify)
    set_tests_properties(tst_systemd_notify PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_wallpaper_contrast tests/tst_wallpaper_contrast.cpp)
    target_link_libraries(tst_wallpaper_contrast PRIVATE lerp_shell_platform Qt6::Test)
    lerp_apply_hardening(tst_wallpaper_contrast)
    add_test(NAME tst_wallpaper_contrast COMMAND tst_wallpaper_contrast)
    set_tests_properties(tst_wallpaper_contrast PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_library(tst_sample_native_plugin MODULE tests/test_native_plugin.cpp)
    target_include_directories(tst_sample_native_plugin PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}
    )
    target_link_libraries(tst_sample_native_plugin PRIVATE Qt6::Core Qt6::Gui)
    lerp_apply_hardening(tst_sample_native_plugin)

    add_executable(tst_plugin_registry tests/tst_plugin_registry.cpp)
    target_link_libraries(tst_plugin_registry PRIVATE lerp_shell_platform Qt6::Test)
    target_compile_definitions(tst_plugin_registry PRIVATE
        LERP_TEST_NATIVE_PLUGIN_PATH="$<TARGET_FILE:tst_sample_native_plugin>")
    add_dependencies(tst_plugin_registry tst_sample_native_plugin)
    lerp_apply_hardening(tst_plugin_registry)
    add_test(NAME tst_plugin_registry COMMAND tst_plugin_registry)
    set_tests_properties(tst_plugin_registry PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tst_plugin_host
        tests/tst_plugin_host.cpp
        src/plugins/PluginElfAbi.cpp
        src/plugins/PluginHostIo.cpp
        src/plugins/PluginHost.cpp
        src/plugins/PluginIpc.cpp
        src/plugins/PluginWindows.cpp
        src/overlays/OverlayUtils.hpp
        src/overlays/OverlayUtils.cpp
        src/ui/LayerPlacement.hpp
        src/ui/LayerPlacement.cpp
        src/ui/ShellGlass.cpp
        src/ui/ShellWindow.cpp
    )
    target_include_directories(tst_plugin_host PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}
    )
    target_link_libraries(tst_plugin_host PRIVATE
        lerp_shell_platform
        Lerp::Kit
        Lerp::SettingsCore
        Lerp::SystemCore
        Lerp::SystemBridges
        Lerp::FilesCore
        Qt6::Core Qt6::Gui Qt6::Network Qt6::DBus Qt6::Test
    )
    target_compile_definitions(tst_plugin_host PRIVATE
        LERP_TEST_NATIVE_PLUGIN_PATH="$<TARGET_FILE:tst_sample_native_plugin>")
    add_dependencies(tst_plugin_host tst_sample_native_plugin)
    lerp_apply_hardening(tst_plugin_host)
    set_target_properties(tst_plugin_host PROPERTIES
        INSTALL_RPATH_USE_LINK_PATH TRUE
    )
    add_test(NAME tst_plugin_host COMMAND tst_plugin_host)
    set_tests_properties(tst_plugin_host PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_test(NAME tst_no_qml_link
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/tst_no_qml_link.sh
            --allow-quick $<TARGET_FILE:lerp-shell>
            --strict
            $<TARGET_FILE:lerp-shell-ctl>
            $<TARGET_FILE:tst_hypr_client>
            $<TARGET_FILE:tst_desktop_policy>
            $<TARGET_FILE:tst_ipc>
            $<TARGET_FILE:tst_dock_math>
            $<TARGET_FILE:tst_desktop_layout>
            $<TARGET_FILE:tst_notif_daemon>
            $<TARGET_FILE:tst_spotlight_search>
            $<TARGET_FILE:tst_global_shortcuts>
            $<TARGET_FILE:tst_portal_bridge>
            $<TARGET_FILE:tst_cc_layout>
            $<TARGET_FILE:tst_shell_utils>
            $<TARGET_FILE:tst_system_actions>
            $<TARGET_FILE:tst_systemd_notify>
            $<TARGET_FILE:tst_wallpaper_contrast>
            $<TARGET_FILE:tst_plugin_registry>
    )

    add_test(NAME tst_arch_boundary
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/tst_arch_boundary.sh
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            $<TARGET_FILE:lerp-shell>
    )
endif()

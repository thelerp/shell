# Lerp Shell Plugin System (`lerp-shell`)

`lerp-shell` provides a pure C++23 native plugin system built on **LerpKit `1.0.0`** — zero QML, zero V4 JS, zero runtime scripting overhead. Plugins can extend the top bar, dock, Control Center, Spotlight search & commands, panels, popovers, overlays, desktop widgets, background services, IPC endpoints, and desktop themes.

---

## 1. Architecture, Trust Model & Crash Safety

### Trust Model
Native `.so` plugins are **full-trust native C++23 code** loaded into the `lerp-shell` process (analogous to KDE Plasma C++ plugins). They are **not** sandboxed in a VM, so users should install plugins only from trusted sources.

Even with full-trust native code, `lerp-shell` enforces layered isolation and crash-recovery guarantees so a faulty plugin cannot wedge your desktop:

1. **Compositor Isolation (`hyprlerp` stays alive):** `lerp-shell` runs as a separate Wayland client process. Even a hard native fault inside a plugin cannot crash the `hyprlerp` compositor or your open application windows.
2. **Pre-`dlopen` ELF ABI Verification (`.note.lerp.abi`):** `LERP_DECLARE_PLUGIN(MyPlugin)` automatically embeds an ELF `.note.lerp.abi` section recording `kPluginAbiVersion`, `QT_VERSION_MAJOR`, `QT_VERSION_MINOR`, and `sizeof(IPluginContext)`. `PluginHost` parses and validates this ELF note **before calling `dlopen()`** — an ABI or Qt upgrade mismatch is rejected cleanly before any static constructors execute.
3. **Atomic Startup Crash-Sentinel & Auto-Quarantine:** Before loading any non-builtin `.so` plugin, `PluginHost` writes an atomic crash-sentinel on disk and removes it once loading succeeds. If a plugin triggers a hard crash (`SIGSEGV` / `SIGABRT`) during `dlopen()`, construction, or `onLoad()`, the sentinel remains on disk. On the next startup, `PluginHost` detects the sentinel and **automatically quarantines/disables that plugin**, preventing crash loops while `hyprlerp` and the rest of the shell stay alive.
4. **Exception Boundary & Runtime Circuit Breaker:** Every `IPlugin` virtual call is executed through an exception-trapping wrapper (`try`/`catch`). If an external plugin records **5 errors within 60 seconds** (`kCircuitBreakerThreshold = 5`, `kCircuitBreakerWindowMs = 60'000`), `PluginRegistry` marks it `unhealthy`, `PluginHost` unloads it cleanly, and a desktop notification alerts the user.
5. **Safe Mode:** Start `lerp-shell` with `LERP_PLUGINS_SAFE_MODE=1` to disable all external plugins at startup while keeping required built-ins running.
6. **Clean Unload Hygiene:** Before `dlclose()`, `PluginHost`:
   - Destroys all managed panels, menus, overlays, and tracked `QQuickItem*`s created by the plugin.
   - Destroys the plugin's `lifetimeScope`, automatically cancelling all `scheduleInterval(...)` timers and terminating/killing in-flight `runCommandAsync(...)` subprocesses.
   - Unregisters all plugin IPC targets.
   - Detaches strings returned from plugin calls (`QString::detach()`) so no `QStringLiteral` references dangle into unmapped `.so` memory.

---

## 2. Directory Layout & Storage Paths

| Purpose | Path |
| :--- | :--- |
| External plugins root | `~/.config/lerp/plugins/<plugin-id>/` (or `$XDG_CONFIG_HOME/lerp/plugins/<plugin-id>/`) |
| Plugin manifest | `<plugin-dir>/manifest.json` |
| Compiled shared library | `<plugin-dir>/<library>` (relative path inside `<plugin-dir>`, e.g. `libmy_plugin.so`) |
| Optional translations | `<plugin-dir>/translations/en.json`, `<plugin-dir>/translations/<lang>.json` |
| Per-plugin user settings | `~/.config/lerp/plugins/<plugin-id>/config.json` (0700 dir, 300 ms debounced atomic save, live-watched) |
| Per-plugin ephemeral state | `$XDG_STATE_HOME/lerp/plugins/<plugin-id>/state.json` (0700 dir, 400 ms debounced atomic save) |
| Installed SDK headers | `<prefix>/include/lerp/shell/plugins/PluginApi.hpp` & `PluginTypes.hpp` |

---

## 3. Plugin Kinds (All 13)

Declare one or more kinds in `manifest.json` (`"kinds": [...]`) and override only the matching `IPlugin` / `PluginBase` methods:

| Manifest `kind` | `PluginKind` | `IPlugin` Methods to Override | `PluginChange` Flag |
| :--- | :--- | :--- | :--- |
| `"bar-widget"` | `BarWidget` | `barWidgetState()`, `onBarWidgetClicked(btn, anchor)`, or custom `createBarWidgetItem(parent)` | `PluginChange::BarWidget` |
| `"panel"` | `Panel` | `createPanelContent(parent)`, `onPanelOpen(payload)`, `onPanelClose()` | `PluginChange::Panel` |
| `"overlay"` | `Overlay` | `createOverlayContent(parent)`, `onOverlayOpen(payload)`, `onOverlayClose()` | `PluginChange::Overlay` |
| `"menu"` | `Menu` | `menuItems()`, `runMenuItem(id)`, `onMenuOpen(payload)`, `onMenuClose()` | `PluginChange::Menu` |
| `"service"` | `Service` | `startService()`, `stopService()`, `isServiceRunning()`, `serviceStatus()` | `PluginChange::Service` |
| `"dock-item"` | `DockItem` | `dockItemState()`, `onDockItemClicked()`, or `createDockItem(parent)` | `PluginChange::DockItem` |
| `"desktop-widget"` | `DesktopWidget` | `createDesktopWidget(parent)` | `PluginChange::DesktopWidget` |
| `"control-tile"` | `ControlTile` | `controlTileState()`, `toggleControlTile()`, `setControlTileValue(v)` | `PluginChange::ControlTile` |
| `"search-provider"` | `SearchProvider` | `searchQuery(text)`, `activateSearchResult(itemId, action)` | `PluginChange::Search` |
| `"settings-page"` | `SettingsPage` | Declared via `settings.schema` + `settings.defaults` in `manifest.json` | — |
| `"command"` | `Command` | `commands()`, `runCommand(commandId)` | `PluginChange::Commands` |
| `"ipc"` | `Ipc` | Call `ctx()->registerIpcTarget(target, handler)` in `onInit()` | — |
| `"theme"` | `Theme` | `themeTokens()` returning `ThemeTokenPatch` | `PluginChange::Theme` |

Any plugin can also override:
- `QString surfaceCall(const QString& method, const QString& arg, QString* errorOut)` to handle `lerp-shell-ctl plugins call <id> <method> [arg]`
- `void onSettingsChanged(const QString& key)` and `void onThemeChanged()` to react to live updates
- `bool onLoad(IPluginContext* ctx)` / `void onUnload()` (implemented automatically by `PluginBase`, which dispatches to `onInit()` / `onShutdown()`).

### Common Data Structs (`PluginTypes.hpp`)

When building with `-Wall -Wextra -Werror`, construct structs by setting fields directly (e.g., `PluginMenuItem item; item.id = ...;`) or initialize all fields to avoid `-Werror=missing-field-initializers`:

- **`PluginMenuItem`**: `{ QString id; QString label; QString subtitle; QString icon; bool checked = false; bool enabled = true; bool separator = false; }`
- **`PluginCommandItem`**: `{ QString pluginId; QString id; QString title; QString subtitle; QString icon; }`
- **`PluginSearchResult`**: `{ QString pluginId; QString id; QString title; QString subtitle; QString icon; QString kind; double score = 0.0; }`
- **`BarWidgetState`**: `{ QString text; QString icon; QString tooltip; QColor accentColor; bool active = false; bool visible = true; bool clickable = true; }`
- **`ControlTileState`**: `{ QString pluginId; QString title; QString subtitle; QString icon; QString kind = "toggle"; QString size = "2x1"; bool active = false; double value = 0.0; QString category = "plugins"; }`

### Exported C ABI Symbols & Custom `Q_OBJECT` Items
- `LERP_DECLARE_PLUGIN(MyPlugin)` exports four `extern "C"` symbols matching the typedefs in `PluginApi.hpp`:
  - `"lerp_plugin_abi_version"` → `AbiVersionFn` (`std::uint32_t (*)()`)
  - `"lerp_plugin_abi_info"` → `AbiInfoFn` (`PluginAbiInfo (*)()`) — returned **by value**
  - `"lerp_plugin_create"` → `CreatePluginFn` (`IPlugin* (*)()`)
  - `"lerp_plugin_destroy"` → `DestroyPluginFn` (`void (*)(IPlugin*)`)
- If a single-file plugin defines a custom `QQuickItem` subclass with `Q_OBJECT`, enable `set(CMAKE_AUTOMOC ON)` in `CMakeLists.txt` and add `#include "MyPlugin.moc"` at the bottom of `MyPlugin.cpp`.

---

## 4. Capabilities & `IPluginContext`

Known capabilities (declare in `manifest.json` `"capabilities": [...]`):
`exec`, `network`, `files`, `clipboard`, `notifications`, `capture`, `audio`, `bluetooth`, `power`, `hyprland`, `settings-write`, `ipc`, `keybind`.

Key `IPluginContext` APIs (accessible via `ctx()` when subclassing `PluginBase`):
- **Identity & checks:** `pluginId()`, `pluginDir()`, `manifest()`, `can(u"exec")`, `localeCode()`, `tr(key, vars)`
- **Reactive updates:** `notifyChanged(PluginChange::BarWidget | PluginChange::ControlTile)`
- **Persistence:** `setting<T>(key, fallback)`, `setSetting(key, val)`, `resetSettings()`, `state<T>(key, fallback)`, `setState(key, val)`, `clearState()`, `getShared(key)`, `setShared(key, val)`
- **Surfaces:** `openPanel(payload, anchor)`, `togglePanel(...)`, `closePanel()`, `openOverlay(payload)`, `closeOverlay()`, `openMenu(payload, anchor)`, `closeMenu()`
- **Feedback:** `log(msg)`, `showOsd(icon, label, value)`, `notify(title, body)` *(requires `"notifications"`)*, `reportError(detail)`
- **Timers & async processes:** `scheduleInterval(ms, fn)` (or `PluginBase::every(ms, fn)`), `cancelInterval(id)`, `runCommandAsync(program, args, cb, timeoutMs)` *(requires `"exec"`)*
- **System snapshots:** `theme()`, `audio()` *(`"audio"`)*, `network()` *(`"network"`)*, `bluetooth()` *(`"bluetooth"`)*, `capture()` *(`"capture"`)*
- **Custom IPC:** `registerIpcTarget(target, handler)` *(requires `"ipc"`; reserved shell targets are rejected)*

---

## 5. `manifest.json` Reference

- `schemaVersion`: must be `1`.
- `apiVersion`: must be `1` (`kHostApiVersion`).
- `id`: reverse-DNS matching `^[a-z0-9]+(\.[a-z0-9-]+)+$`. The `lerp.*` prefix is reserved for built-in plugins.
- `name`: non-empty display name.
- `version`: semver `MAJOR.MINOR.PATCH`.
- `kinds`: non-empty array of strings from Section 3.
- `library`: safe relative path to your `.so` inside the plugin directory (e.g. `"libpomodoro.so"`).
- Optional metadata blocks:
  - `barWidget`: `{ "displayName", "category", "allowMultiple", "defaultSection": "left|centerBegin|center|centerEnd|rightBegin|right", "defaultIndex": 0 }`
  - `panel`: `{ "width": 340, "height": 220, "style": "popover|window" }` *(defaults to `"popover"` when plugin also declares `"bar-widget"`)*
  - `desktopWidget`: `{ "x", "y", "width", "height", "minWidth", "minHeight", "resizable", "draggable", "sizes": ["1x1","2x1","2x2"] }`
  - `controlTile`: `{ "title", "category", "size": "1x1|2x1|2x2|4x1|1x2", "defaultVisible": true }`
  - `searchProvider`: `{ "prefix": "p:", "minChars": 1, "priority": 10.0 }`
  - `settings`: `{ "defaults": { ... }, "schema": [ { "key", "type": "bool|enum|int|real|color|string", "label", "description", "min", "max", "step", "values", "secret", "visibleWhen": { "key", "equals" } } ] }`
  - `startupCheck`: `{ "binaries": ["curl"] }`
  - `sessionModes`: `["user"]` (allowed values: `"user"`, `"lock"`, `"greeter"`)

---

## 6. Minimal Working Plugin (Copy-Paste Ready)

This example builds a Pomodoro bar widget + declarative LerpKit popover panel + Control Center toggle + Spotlight command.

### `manifest.json`
```json
{
  "schemaVersion": 1,
  "apiVersion": 1,
  "id": "dev.example.pomodoro",
  "name": "Pomodoro",
  "description": "Focus timer in the top bar with a declarative LerpKit popover",
  "version": "1.0.0",
  "author": "Example Author",
  "license": "MIT",
  "library": "libpomodoro_plugin.so",
  "kinds": ["bar-widget", "panel", "control-tile", "command"],
  "capabilities": ["notifications"],
  "barWidget": {
    "displayName": "Pomodoro",
    "defaultSection": "rightBegin",
    "defaultIndex": 10
  },
  "panel": {
    "width": 280,
    "height": 176,
    "style": "popover"
  },
  "controlTile": {
    "title": "Focus Timer",
    "size": "2x1"
  },
  "settings": {
    "defaults": { "minutes": 25 },
    "schema": [
      { "key": "minutes", "type": "int", "label": "Focus Minutes", "min": 5, "max": 90, "step": 5 }
    ]
  }
}
```

### `CMakeLists.txt`
```cmake
cmake_minimum_required(VERSION 3.24)
project(pomodoro_plugin VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LERP_PREFIX "$ENV{HOME}/.local" CACHE PATH "Lerp installation prefix")
list(PREPEND CMAKE_PREFIX_PATH "${LERP_PREFIX}")

find_package(Qt6 REQUIRED COMPONENTS Core Gui Quick)
find_package(LerpKit REQUIRED)

add_library(pomodoro_plugin MODULE MyPlugin.cpp)
target_include_directories(pomodoro_plugin PRIVATE "${LERP_PREFIX}/include/lerp/shell")
target_link_libraries(pomodoro_plugin PRIVATE Lerp::Kit Qt6::Core Qt6::Gui Qt6::Quick)
set_target_properties(pomodoro_plugin PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

set(PLUGIN_INSTALL_DIR "$ENV{HOME}/.config/lerp/plugins/dev.example.pomodoro")
install(TARGETS pomodoro_plugin LIBRARY DESTINATION "${PLUGIN_INSTALL_DIR}")
install(FILES manifest.json DESTINATION "${PLUGIN_INSTALL_DIR}")
```

### `MyPlugin.cpp`
```cpp
#include "plugins/PluginApi.hpp"

#include <lerp/kit/UI.hpp>

#include <QString>
#include <QVector>

#include <algorithm>

namespace {

using namespace lerp::shell::plugin;
using namespace lerp::kit;
namespace T = lerp::kit::Tokens;
using namespace Qt::StringLiterals;

class PomodoroPlugin final : public PluginBase {
public:
    bool onInit() override {
        resetFromSettings();
        m_timerId = every(1000, [this]() { tick(); });
        return true;
    }

    void onShutdown() override {
        if (m_timerId != 0u && hasCtx()) ctx()->cancelInterval(m_timerId);
        m_timerId = 0u;
    }

    void onSettingsChanged(const QString& key) override {
        if ((key.isEmpty() || key == u"minutes") && !m_running.peek()) {
            resetFromSettings();
        }
    }

    // Bar widget
    [[nodiscard]] BarWidgetState barWidgetState() const override {
        BarWidgetState st;
        st.icon = u"clock"_s;
        st.text = formatTime(m_secondsLeft.peek());
        st.tooltip = m_running.peek() ? u"Focus session active"_s : u"Click to open Pomodoro"_s;
        st.active = m_running.peek();
        return st;
    }

    void onBarWidgetClicked(int, const SurfaceAnchor& anchor) override {
        if (hasCtx()) ctx()->togglePanel({}, anchor);
    }

    // Declarative LerpKit popover panel
    QQuickItem* createPanelContent(QQuickItem* parent) override {
        auto timeText = computed(parent, [secs = m_secondsLeft]() {
            return formatTime(secs.get());
        });
        auto progress = computed(parent, [secs = m_secondsLeft, total = m_totalSeconds]() -> double {
            const int denom = std::max(1, total.get());
            return 1.0 - static_cast<double>(secs.get()) / static_cast<double>(denom);
        });
        auto actionLabel = computed(parent, [run = m_running]() {
            return run.get() ? u"Pause"_s : u"Start"_s;
        });

        return ui::VStack()
            .spacing(T::Space::Md)
            .padding(T::Space::Lg)
            .children(
                ui::Text(u"Focus Timer"_s)
                    .font(T::Type::Label, QFont::Medium)
                    .color(ColorRole::TextMuted),
                ui::Text(timeText)
                    .font(T::Type::Display, QFont::DemiBold),
                ui::ProgressBar()
                    .fraction(progress, ui::Anim::easeOut(200)),
                ui::HStack()
                    .spacing(T::Space::Sm)
                    .children(
                        ui::Btn(actionLabel)
                            .variant(ButtonVariant::Primary)
                            .onClick([this]() { toggleRunning(); })
                            .grow(1.0),
                        ui::Btn(u"Reset"_s)
                            .variant(ButtonVariant::Subtle)
                            .onClick([this]() { resetFromSettings(); })))
            .mount(parent);
    }

    // Control Center tile
    [[nodiscard]] ControlTileState controlTileState() const override {
        ControlTileState tile;
        tile.title = u"Focus Timer"_s;
        tile.subtitle = formatTime(m_secondsLeft.peek());
        tile.icon = u"clock"_s;
        tile.active = m_running.peek();
        return tile;
    }

    void toggleControlTile() override { toggleRunning(); }

    // Spotlight command
    [[nodiscard]] QVector<PluginCommandItem> commands() const override {
        return {PluginCommandItem{
            .id = u"toggle"_s,
            .title = u"Toggle Pomodoro Timer"_s,
            .subtitle = formatTime(m_secondsLeft.peek()),
            .icon = u"clock"_s,
        }};
    }

    bool runCommand(const QString& id) override {
        if (id != u"toggle") return false;
        toggleRunning();
        return true;
    }

private:
    static QString formatTime(int secs) {
        const int m = std::max(0, secs) / 60;
        const int s = std::max(0, secs) % 60;
        return u"%1:%2"_s.arg(m, 2, 10, u'0').arg(s, 2, 10, u'0');
    }

    void resetFromSettings() {
        const int mins = hasCtx() ? ctx()->setting<int>(u"minutes"_s, 25) : 25;
        const int secs = std::clamp(mins, 5, 90) * 60;
        {
            BatchScope batch;
            m_running.set(false);
            m_totalSeconds.set(secs);
            m_secondsLeft.set(secs);
        }
        notifyChanged(PluginChange::BarWidget | PluginChange::ControlTile);
    }

    void toggleRunning() {
        m_running.set(!m_running.peek());
        notifyChanged(PluginChange::BarWidget | PluginChange::ControlTile);
    }

    void tick() {
        if (!m_running.peek()) return;
        const int next = m_secondsLeft.peek() - 1;
        if (next <= 0) {
            m_running.set(false);
            m_secondsLeft.set(0);
            if (hasCtx()) {
                ctx()->notify(u"Pomodoro Complete"_s, u"Time for a short break."_s);
                ctx()->showOsd(u"clock"_s, u"Done!"_s);
            }
        } else {
            m_secondsLeft.set(next);
        }
        notifyChanged(PluginChange::BarWidget | PluginChange::ControlTile);
    }

    State<bool> m_running{false};
    State<int> m_totalSeconds{25 * 60};
    State<int> m_secondsLeft{25 * 60};
    std::uint64_t m_timerId = 0u;
};

} // namespace

// Exports C ABI entrypoints AND embeds the pre-dlopen ELF .note.lerp.abi section.
LERP_DECLARE_PLUGIN(PomodoroPlugin)
```

### Build, Install & Enable
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j$(nproc) && cmake --install build
lerp-shell-ctl plugins reload
lerp-shell-ctl plugins enable dev.example.pomodoro
```

---

## 7. CLI / IPC Management & Testing

### Common `lerp-shell-ctl plugins` Commands

```bash
lerp-shell-ctl plugins list                             # List all discovered plugins
lerp-shell-ctl plugins status <id>                      # Detailed state, revision & errors
lerp-shell-ctl plugins errors <id>                      # Recent error history (circuit breaker)
lerp-shell-ctl plugins enable <id>                      # Enable a plugin
lerp-shell-ctl plugins disable <id>                     # Disable a plugin
lerp-shell-ctl plugins reload                           # Rescan & hot-reload changed .so files
lerp-shell-ctl plugins reloadPlugin <id>                # Clear errors, bump revision, reload one plugin
lerp-shell-ctl plugins set <id> <key> <value>           # Update a schema-validated setting
lerp-shell-ctl plugins placements                       # List effective bar placements
lerp-shell-ctl plugins place <id> <section> [index]     # Move a bar widget
lerp-shell-ctl plugins openpanel <id> [payload]         # Open / close plugin panel
lerp-shell-ctl plugins closepanel <id>
lerp-shell-ctl plugins openmenu <id> [payload]          # Open plugin menu
lerp-shell-ctl plugins openoverlay <id> [payload]       # Open plugin overlay
lerp-shell-ctl plugins commands                         # List all plugin commands
lerp-shell-ctl plugins run <id> <commandId>             # Execute a plugin command
lerp-shell-ctl plugins search <query>                   # Query search providers
lerp-shell-ctl plugins controlTiles                     # List Control Center tiles
lerp-shell-ctl plugins services                         # Inspect running plugin services
lerp-shell-ctl plugins themes                           # List theme plugins
lerp-shell-ctl plugins theme <id>                       # Activate a theme plugin (`themeoff` clears)
lerp-shell-ctl plugins call <id> <method> [arg]         # Invoke IPlugin::surfaceCall
```

### Headless Unit Testing with `StubPluginContext`

`PluginApi.hpp` includes `StubPluginContext` so you can unit-test plugin logic headlessly under `QT_QPA_PLATFORM=offscreen` without booting `lerp-shell`:

```cpp
#include "plugins/PluginApi.hpp"

class TestCtx final : public lerp::shell::plugin::StubPluginContext {
public:
    TestCtx() { m_id = QStringLiteral("dev.example.pomodoro"); }
    void notifyChanged(std::uint32_t mask) override { lastMask = mask; }
    std::uint32_t lastMask = 0;
};
```

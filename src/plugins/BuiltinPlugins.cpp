#include "plugins/BuiltinPlugins.hpp"

#include "plugins/PluginApi.hpp"
#include "plugins/PluginHost.hpp"
#include "plugins/PluginTypes.hpp"

#include <lerp/kit/LerpKit.hpp>

#include <QClipboard>
#include <QDateTime>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <Qt>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace lerp::shell::plugin {
namespace {

using namespace Qt::StringLiterals;

[[nodiscard]] QString toQString(std::string_view sv) {
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
}

PluginManifest makeBaseManifest(const QString& id, const QString& name, const QString& description,
                                QVector<PluginKind> kinds, bool defaultEnabled) {
    PluginManifest m;
    m.schemaVersion = 1;
    m.apiVersion = 1;
    m.id = id;
    m.name = name;
    m.description = description;
    m.version = u"1.0.0"_s;
    m.author = u"Lerp"_s;
    m.license = u"MIT"_s;
    m.kinds = std::move(kinds);
    m.hasDefaultEnabled = true;
    m.defaultEnabled = defaultEnabled;
    return m;
}

class ClockPlugin final : public PluginBase {
public:
    bool onInit() override {
        m_customFormat = hasCtx() ? ctx()->setting<QString>(u"format"_s) : QString{};
        m_lastText = formatNow(QDateTime::currentDateTime());
        m_timerId = every(1000, [this]() {
            if (const QString nowText = formatNow(QDateTime::currentDateTime()); nowText != m_lastText) {
                m_lastText = nowText;
                notifyChanged(PluginChange::BarWidget);
            }
        });
        return true;
    }

    void onShutdown() override {
        if (m_timerId != 0u && hasCtx()) ctx()->cancelTask(m_timerId);
        m_timerId = 0u;
        m_lastText.clear();
    }

    void onSettingsChanged(const QString& key) override {
        if (key.isEmpty() || key == u"format") {
            m_customFormat = hasCtx() ? ctx()->setting<QString>(u"format"_s) : QString{};
            m_lastText = formatNow(QDateTime::currentDateTime());
            notifyChanged(PluginChange::BarWidget);
        }
    }

    [[nodiscard]] BarWidgetState barWidgetState() const override {
        const QDateTime now = QDateTime::currentDateTime();
        return BarWidgetState{formatNow(now), u"clock"_s, QLocale().toString(now, QLocale::LongFormat), {}, false, true, true};
    }

    void onBarWidgetClicked(int button, const SurfaceAnchor&) override {
        if (!hasCtx()) return;
        if (button == static_cast<int>(Qt::RightButton)) ctx()->openCalendar();
        else ctx()->openNotifications();
    }

private:
    [[nodiscard]] QString formatNow(const QDateTime& now) const {
        const QLocale locale;
        if (!m_customFormat.isEmpty()) return locale.toString(now, m_customFormat);
        const QJsonObject st = hasCtx() ? ctx()->queryShellStatus(u"clock"_s) : QJsonObject{};
        const bool use24h = st.value(u"use24h"_s).toBool(false);
        const bool showDate = st.value(u"showDate"_s).toBool(false);
        const bool showSeconds = st.value(u"showSeconds"_s).toBool(false);
        const QString timeFmt = use24h
            ? (showSeconds ? u"HH:mm:ss"_s : u"HH:mm"_s)
            : (showSeconds ? u"h:mm:ss ap"_s : u"h:mm ap"_s);
        const QString timeStr = locale.toString(now, timeFmt);
        return showDate ? locale.toString(now, u"ddd d MMM"_s) + u' ' + timeStr : timeStr;
    }

    QString m_customFormat;
    QString m_lastText;
    std::uint64_t m_timerId = 0u;
};

class ShellServicePlugin final : public PluginBase {
public:
    using FallbackFn = std::function<QJsonObject(bool started)>;

    ShellServicePlugin(QString subsystem, QHash<QString, QString> actions, FallbackFn fallbackStatus)
        : m_subsystem(std::move(subsystem)), m_actions(std::move(actions)), m_fallbackStatus(std::move(fallbackStatus)) {}

    void onShutdown() override { m_started = false; }

    void startService() override {
        m_started = true;
        if (hasCtx()) ctx()->log(m_subsystem + u" service started"_s);
        notifyChanged(PluginChange::Service);
    }

    void stopService() override {
        m_started = false;
        if (hasCtx()) ctx()->log(m_subsystem + u" service stopped"_s);
        notifyChanged(PluginChange::Service);
    }

    [[nodiscard]] bool isServiceRunning() const override {
        if (hasCtx()) {
            const QJsonObject st = ctx()->queryShellStatus(m_subsystem);
            if (st.contains(u"running"_s) || st.contains(u"available"_s)) {
                return st.value(u"running"_s).toBool(st.value(u"available"_s).toBool(m_started));
            }
        }
        return m_started;
    }

    [[nodiscard]] QJsonObject serviceStatus() const override {
        if (hasCtx()) {
            if (const QJsonObject st = ctx()->queryShellStatus(m_subsystem); !st.isEmpty()) return st;
        }
        return m_fallbackStatus ? m_fallbackStatus(m_started) : QJsonObject{{u"running"_s, m_started}};
    }

    QString surfaceCall(const QString& method, const QString&, QString* errorOut) override {
        if (method == u"status") {
            return QString::fromUtf8(QJsonDocument(serviceStatus()).toJson(QJsonDocument::Compact));
        }
        if (const auto it = m_actions.constFind(method); it != m_actions.cend()) {
            if (!hasCtx()) {
                if (errorOut) *errorOut = u"%1 plugin not loaded"_s.arg(m_subsystem);
                return {};
            }
            ctx()->triggerShellAction(it.value());
            return u"ok"_s;
        }
        if (errorOut) *errorOut = u"unknown %1 method: %2"_s.arg(m_subsystem, method);
        return {};
    }

private:
    QString m_subsystem;
    QHash<QString, QString> m_actions;
    FallbackFn m_fallbackStatus;
    bool m_started = false;
};

struct ToolCmdDesc {
    std::string_view id, title, subtitle, icon, program;
    std::array<std::string_view, 3> args{};
};

struct ToolPluginDesc {
    std::string_view id, name, description;
    std::span<const std::string_view> capabilities;
    std::span<const ToolCmdDesc> commands;
};

class ToolCommandPlugin final : public PluginBase {
public:
    explicit ToolCommandPlugin(std::span<const ToolCmdDesc> specs) : m_specs(specs) {}
    ~ToolCommandPlugin() override { if (m_alive) *m_alive = false; }

    bool onInit() override {
        m_alive = std::make_shared<bool>(true);
        return true;
    }

    void onShutdown() override {
        if (m_alive) *m_alive = false;
        m_alive.reset();
    }

    [[nodiscard]] QVector<PluginCommandItem> commands() const override {
        const QString pid = hasCtx() ? ctx()->pluginId() : QString{};
        QVector<PluginCommandItem> out;
        out.reserve(static_cast<qsizetype>(m_specs.size()));
        for (const ToolCmdDesc& s : m_specs) {
            out.push_back(PluginCommandItem{pid, toQString(s.id), toQString(s.title), toQString(s.subtitle), toQString(s.icon)});
        }
        return out;
    }

    bool runCommand(const QString& commandId) override {
        if (!hasCtx() || !m_alive || !*m_alive) return false;
        for (const ToolCmdDesc& s : m_specs) {
            if (toQString(s.id) != commandId) continue;
            QStringList args;
            for (const std::string_view a : s.args) {
                if (!a.empty()) args.push_back(toQString(a));
            }
            const QString cmdId = toQString(s.id);
            const QString program = toQString(s.program);
            CommandRequest req;
            req.program = program;
            req.args = args;
            return ctx()->runCommand(
                std::move(req),
                [this, alive = m_alive, cmdId, program](const CommandResult& res) {
                    if (!alive || !*alive || !hasCtx() || res.ok()) return;
                    const QString detail = res.stderrBytes.isEmpty() ? res.error : res.stderrText().trimmed();
                    ctx()->log(detail.isEmpty()
                        ? u"command '%1' (%2) exited with %3"_s.arg(cmdId, program).arg(res.exitCode)
                        : u"command '%1' (%2) exited with %3: %4"_s.arg(cmdId, program).arg(res.exitCode).arg(detail));
                }) != 0u;
        }
        return false;
    }

private:
    std::span<const ToolCmdDesc> m_specs;
    std::shared_ptr<bool> m_alive;
};

constexpr std::array<std::string_view, 1> kExecCaps{"exec"};
constexpr std::array<std::string_view, 3> kShareCaps{"exec", "clipboard", "capture"};

constexpr std::array<ToolCmdDesc, 9> kAppearanceCmds{{
    {"animations", "Toggle animations", "Turn window animations on or off", "layers", "lerp-appearance", {"animations", "toggle"}},
    {"reduce-motion", "Toggle reduce motion", "Animations, blur and shadows together", "contrast", "lerp-appearance", {"reduce-motion", "toggle"}},
    {"blur", "Toggle blur", "Window and surface blur", "layers", "lerp-appearance", {"blur", "toggle"}},
    {"shadows", "Toggle window shadows", "Window drop shadows", "layers", "lerp-appearance", {"shadows", "toggle"}},
    {"gaps", "Toggle window gaps", "No gaps and no borders, or the previous values", "monitor", "lerp-appearance", {"gaps", "toggle"}},
    {"corners-sharp", "Sharp window corners", "Override the theme with square corners", "monitor", "lerp-appearance", {"corners", "sharp"}},
    {"corners-rounded", "Rounded window corners", "6 px radius with rounding_power 3", "monitor", "lerp-appearance", {"corners", "rounded"}},
    {"corners-theme", "Restore theme corners", "Return to the rounding saved before the override", "return", "lerp-appearance", {"corners", "theme"}},
    {"aspect", "Toggle single-window square aspect", "Keep one tiled window from becoming very wide", "monitor", "lerp-appearance", {"aspect", "toggle"}},
}};

constexpr std::array<ToolCmdDesc, 5> kMonitorCmds{{
    {"external-only", "Use external displays only", "Disable the built-in panel while an external output is active", "monitor", "lerp-monitor", {"external-only"}},
    {"internal-on", "Turn built-in display on", "Re-enable the laptop panel", "monitor", "lerp-monitor", {"internal", "on"}},
    {"internal-off", "Turn built-in display off", "Keep at least one other display enabled", "monitor", "lerp-monitor", {"internal", "off"}},
    {"internal-toggle", "Toggle built-in display", "On or off, whichever is the current state", "monitor", "lerp-monitor", {"internal", "toggle"}},
    {"recover", "Recover a blank display", "Re-apply preferred mode to an enabled 0x0 output", "return", "lerp-monitor", {"recover"}},
}};

constexpr std::array<ToolCmdDesc, 6> kShareCmds{{
    {"region", "Share a screen region", "Select an area and copy it as a PNG", "photo", "lerp-share", {"screenshot", "region"}},
    {"window", "Share the focused window", "Copy a PNG of the active window", "photo", "lerp-share", {"screenshot", "window"}},
    {"screen", "Share the whole screen", "Copy a PNG of the current output", "monitor", "lerp-share", {"screenshot", "screen"}},
    {"ocr", "Extract text from screen (OCR)", "Select a region and copy recognized text", "text", "lerp-capture", {"ocr"}},
    {"color", "Pick color from screen", "Sample a pixel and copy its hex code", "eyedropper", "lerp-capture", {"color"}},
    {"qr", "Scan QR code on screen", "Select a QR code and copy its payload", "qrcode", "lerp-capture", {"qr"}},
}};

constexpr std::array<ToolCmdDesc, 9> kWindowCmds{{
    {"pop", "Pop window out", "Float, size, pin and centre the focused window", "layers", "lerp-window", {"pop"}},
    {"pop-large", "Pop window out large", "1600 x 1000, centred and pinned", "layers", "lerp-window", {"pop", "1600", "1000"}},
    {"unpop", "Put window back", "Undo a pop: unpin and tile a window this plugin floated", "layers", "lerp-window", {"unpop"}},
    {"minimize", "Minimize window", "Minimize the focused window to the Dock", "layers", "lerp-window", {"minimize"}},
    {"restore-minimized", "Restore minimized windows", "Restore all minimized windows", "return", "lerp-window", {"restore-minimized"}},
    {"show-minimized", "Show minimized windows", "Restore minimized windows", "layers", "lerp-window", {"show-minimized"}},
    {"tiled-fullscreen", "Toggle tiled fullscreen", "Fill the screen without covering the bar", "monitor", "lerp-window", {"tiled-fullscreen"}},
    {"transparency", "Toggle window transparency", "Toggle the focused window's opaque property", "layers", "lerp-window", {"transparency"}},
    {"close-all", "Close all windows", "Ask every client window to close", "power", "lerp-window", {"close-all"}},
}};

constexpr std::array<ToolCmdDesc, 5> kWorkspaceCmds{{
    {"cycle", "Cycle workspace layout", "floating, dwindle, scrolling", "layers", "lerp-workspace", {"cycle"}},
    {"cycle-back", "Cycle workspace layout back", "Reverse direction", "layers", "lerp-workspace", {"cycle", "back"}},
    {"floating", "Use floating layout", "On the active workspace", "layers", "lerp-workspace", {"set", "floating"}},
    {"dwindle", "Use dwindle layout", "On the active workspace", "layers", "lerp-workspace", {"set", "dwindle"}},
    {"scrolling", "Use scrolling layout", "On the active workspace", "layers", "lerp-workspace", {"set", "scrolling"}},
}};

constexpr std::array<ToolPluginDesc, 5> kToolPlugins{{
    {"lerp.appearance-tools", "Appearance tools",
     "Live Hyprland appearance toggles: animations, blur, shadows, reduce-motion, gaps, corners, and single-window aspect ratio. Runtime only; no user config is written.",
     kExecCaps, kAppearanceCmds},
    {"lerp.monitor-tools", "Monitor tools",
     "Live monitor helpers: external-only, internal on/off/toggle, and recovery from a 0x0 output. Session-only.",
     kExecCaps, kMonitorCmds},
    {"lerp.share-tools", "Share tools",
     "Copy a region, focused window, or screen screenshot to the clipboard using grim, slurp and wl-clipboard. These commands are separate from Lerp\xE2\x80\x99s screenshot picker.",
     kShareCaps, kShareCmds},
    {"lerp.window-tools", "Window tools",
     "Focused-window actions: pop out and back in, minimize and restore, tiled fullscreen, per-window transparency, and close all. Uses Hyprland 0.57 Lua dispatchers.",
     kExecCaps, kWindowCmds},
    {"lerp.workspace-tools", "Workspace tools",
     "Set the active workspace layout to dwindle or scrolling, or cycle between them. Uses Hyprland 0.57 hl.workspace_rule().",
     kExecCaps, kWorkspaceCmds},
}};

void registerToolPlugin(PluginHost& host, const ToolPluginDesc& desc) {
    PluginManifest m = makeBaseManifest(
        toQString(desc.id), toQString(desc.name), toQString(desc.description), {PluginKind::Command}, false);
    for (const std::string_view cap : desc.capabilities) m.capabilities.push_back(toQString(cap));
    host.registerBuiltin(m, [cmds = desc.commands]() { return std::make_unique<ToolCommandPlugin>(cmds); });
}

class KeybindCheatsheetPlugin final : public PluginBase {
public:
    ~KeybindCheatsheetPlugin() override { if (m_alive) *m_alive = false; }

    bool onInit() override {
        m_alive = std::make_shared<bool>(true);
        return true;
    }

    void onShutdown() override {
        if (m_alive) *m_alive = false;
        m_alive.reset();
        m_state = LoadState::Idle;
    }

    void onMenuOpen(const QString&) override {
        if (m_state == LoadState::Loading) return;
        const bool stale = !m_cacheTimer.isValid() || m_cacheTimer.elapsed() >= kCacheTtlMs;
        if (m_state == LoadState::Idle || m_state == LoadState::Failed || stale) startRefresh();
    }

    [[nodiscard]] QVector<PluginMenuItem> menuItems() const override {
        QVector<PluginMenuItem> out;
        auto appendRefresh = [&out]() {
            out.push_back(PluginMenuItem{u"sep"_s, {}, {}, {}, false, false, true});
            out.push_back(PluginMenuItem{u"refresh"_s, u"Refresh keybindings"_s, u"Re-read hyprctl binds"_s, u"return"_s, false, true, false});
        };

        switch (m_state) {
        case LoadState::Idle:
        case LoadState::Loading:
            return {PluginMenuItem{u"loading"_s, u"Loading keybindings\u2026"_s, u"Reading hyprctl binds"_s, u"keyboard"_s, false, false, false}};
        case LoadState::Failed:
            out.push_back(PluginMenuItem{u"error"_s, u"Keybindings unavailable"_s, m_error, u"bell"_s, false, false, false});
            appendRefresh();
            return out;
        case LoadState::Ready:
            if (m_rows.isEmpty()) {
                out.push_back(PluginMenuItem{u"empty"_s, u"No keybindings found"_s, u"hyprctl returned no active binds"_s, u"keyboard"_s, false, false, false});
            } else {
                out.reserve(m_rows.size() + 2);
                for (qsizetype i = 0; i < m_rows.size(); ++i) {
                    const auto& row = m_rows[i];
                    out.push_back(PluginMenuItem{
                        u"bind-%1"_s.arg(i), row.action.isEmpty() ? u"Binding"_s : row.action,
                        row.chord, u"keyboard"_s, false, !row.chord.isEmpty(), false});
                }
            }
            appendRefresh();
            return out;
        }
        return out;
    }

    bool runMenuItem(const QString& itemId) override {
        if (itemId == u"refresh") {
            m_cacheTimer.invalidate();
            m_error.clear();
            startRefresh();
            return true;
        }
        if (itemId.startsWith(u"bind-")) {
            bool ok = false;
            const qsizetype idx = QStringView(itemId).mid(5).toLongLong(&ok);
            if (!ok || idx < 0 || idx >= m_rows.size() || m_rows[idx].chord.isEmpty()) return false;
            const QString& chord = m_rows[idx].chord;
            if (QClipboard* cb = QGuiApplication::clipboard()) cb->setText(chord);
            if (hasCtx()) ctx()->showOsd(u"keyboard"_s, u"Copied %1"_s.arg(chord));
            return true;
        }
        return false;
    }

private:
    static constexpr qint64 kCacheTtlMs = 30'000;
    enum class LoadState : std::uint8_t { Idle, Loading, Ready, Failed };
    struct KeybindRow { QString action, chord; };

    void startRefresh() {
        if (!hasCtx() || !m_alive || !*m_alive || m_state == LoadState::Loading) return;
        m_state = LoadState::Loading;
        notifyChanged(PluginChange::Menu);

        CommandRequest req;
        req.program = u"lerp-keybinds"_s;
        req.args = {u"--json"_s};
        const bool started = ctx()->runCommand(
            std::move(req),
            [this, alive = m_alive](const CommandResult& res) {
                if (!alive || !*alive) return;
                const QJsonDocument doc = QJsonDocument::fromJson(res.stdoutBytes);
                if (!res.ok() && !doc.isArray()) {
                    const QString err = res.stderrBytes.isEmpty() ? res.error : res.stderrText().trimmed();
                    m_error = err.isEmpty() ? u"lerp-keybinds exited with %1"_s.arg(res.exitCode) : err;
                    m_state = LoadState::Failed;
                } else if (!doc.isArray()) {
                    m_error = u"hyprctl did not return a keybinding list"_s;
                    m_state = LoadState::Failed;
                } else {
                    const QJsonArray arr = doc.array();
                    m_rows.clear();
                    m_rows.reserve(arr.size());
                    for (const QJsonValue& val : arr) {
                        const QJsonObject obj = val.toObject();
                        m_rows.push_back({obj.value(u"action"_s).toString(), obj.value(u"chord"_s).toString()});
                    }
                    m_error.clear();
                    m_state = LoadState::Ready;
                    m_cacheTimer.restart();
                }
                notifyChanged(PluginChange::Menu);
            }) != 0u;

        if (!started) {
            m_error = u"Unable to execute lerp-keybinds"_s;
            m_state = LoadState::Failed;
            notifyChanged(PluginChange::Menu);
        }
    }

    LoadState m_state = LoadState::Idle;
    QVector<KeybindRow> m_rows;
    QString m_error;
    QElapsedTimer m_cacheTimer;
    std::shared_ptr<bool> m_alive;
};

class GalleryPlugin final : public PluginBase {
public:
    QQuickItem* createPanelContent(QQuickItem* parent) override {
        using namespace lerp::kit;
        namespace T = lerp::kit::Tokens;

        auto* page = new PreferencesPage(parent);
        page->setBackground(ColorRole::WindowBg, T::Radius::None);
        page->setMaximumWidth(820.0);

        auto makeStrip = [](qreal gap = T::Space::Sm) {
            auto* row = new FlexItem(FlexDirection::Row);
            row->setAlign(FlexAlign::Center);
            row->setSpacing(gap);
            return row;
        };
        auto addAction = [](PreferencesGroup* g, const QString& title, const QString& sub, QQuickItem* suffix) {
            auto* row = new ActionRow();
            row->setTitle(title);
            row->setSubtitle(sub);
            if (suffix) row->addSuffix(suffix);
            g->addRow(row);
        };

        auto* labelsGroup = new PreferencesGroup();
        labelsGroup->setTitle(u"Labels & Chips"_s);
        {
            auto* hdrTags = makeStrip(T::Space::Xs);
            auto themeBadge = makeBadge(Theme::instance().isDark() ? u"Dark"_s : u"Light"_s, ColorRole::SurfaceHigh, ColorRole::TextSecondary);
            hdrTags->addChild(themeBadge.root);
            hdrTags->addChild(makeBadge(u"LerpKit"_s, ColorRole::SurfaceHigh, ColorRole::Success).root);
            QPointer<Label> themeLbl(themeBadge.label);
            QObject::connect(&Theme::instance(), &Theme::changed, page, [themeLbl]() {
                if (auto* l = themeLbl.data()) l->setText(Theme::instance().isDark() ? u"Dark"_s : u"Light"_s);
            });
            labelsGroup->setHeaderSuffix(hdrTags);

            auto* badges = makeStrip();
            for (const auto& [txt, bg, fg] : std::array{
                     std::tuple{u"Accent"_s, ColorRole::AccentSubtle, ColorRole::Accent},
                     std::tuple{u"OK"_s, ColorRole::SurfaceHigh, ColorRole::Success},
                     std::tuple{u"Warning"_s, ColorRole::SurfaceHigh, ColorRole::Warning},
                     std::tuple{u"Danger"_s, ColorRole::DangerSoft, ColorRole::Danger},
                     std::tuple{u"Neutral"_s, ColorRole::SurfaceHigh, ColorRole::TextSecondary}}) {
                badges->addChild(makeBadge(txt, bg, fg).root);
            }
            addAction(labelsGroup, u"Semantic badges"_s, u"Tokenized ColorRole status pills"_s, badges);

            auto* chips = makeStrip();
            for (const auto& [text, ic, checked] : std::array{
                     std::tuple{u"Continuous"_s, IconId::Sparkles, true},
                     std::tuple{u"Tokenized"_s, IconId::Palette, false},
                     std::tuple{u"Native C++23"_s, IconId::Layers, true}}) {
                auto* chip = new Chip();
                chip->setText(text);
                chip->setIcon(ic);
                chip->setCheckable(true);
                chip->setChecked(checked);
                chips->addChild(chip);
            }
            addAction(labelsGroup, u"Filter chips"_s, u"Checkable pill chips with vector icons"_s, chips);
        }
        page->addGroup(labelsGroup);

        auto* btnGroup = new PreferencesGroup();
        btnGroup->setTitle(u"Buttons"_s);
        {
            auto statusBadge = makeBadge(u"Ready"_s, ColorRole::SurfaceHigh, ColorRole::TextSecondary);
            QPointer<Label> statusLbl(statusBadge.label);
            auto setStatus = [statusLbl](const QString& text) {
                if (auto* l = statusLbl.data()) l->setText(text);
            };
            btnGroup->setHeaderSuffix(statusBadge.root);

            auto* kinds = makeStrip();
            for (const auto& [label, var] : std::array{
                     std::pair{u"Primary"_s, ButtonVariant::Primary},
                     std::pair{u"Secondary"_s, ButtonVariant::Secondary},
                     std::pair{u"Ghost"_s, ButtonVariant::Ghost},
                     std::pair{u"Delete"_s, ButtonVariant::Danger}}) {
                auto* btn = new Button();
                btn->setText(label);
                btn->setVariant(var);
                btn->setControlHeight(T::ControlSize::Md);
                btn->setOnClick([setStatus, label]() { setStatus(u"Clicked %1"_s.arg(label)); });
                kinds->addChild(btn);
            }
            addAction(btnGroup, u"Button variants"_s, u"Primary, secondary, ghost and destructive"_s, kinds);

            auto* sizes = makeStrip();
            for (const auto& [label, h, var] : std::array{
                     std::tuple{u"Small"_s, T::ControlSize::Sm, ButtonVariant::Secondary},
                     std::tuple{u"Regular"_s, T::ControlSize::Md, ButtonVariant::Secondary},
                     std::tuple{u"Large"_s, T::ControlSize::Lg, ButtonVariant::Primary}}) {
                auto* btn = new Button();
                btn->setText(label);
                btn->setVariant(var);
                btn->setControlHeight(h);
                sizes->addChild(btn);
            }
            sizes->addChild(makeIconButton(IconId::Sparkles, [setStatus]() { setStatus(u"Sparkles"_s); },
                                           T::ControlSize::Md, static_cast<qreal>(T::Type::Title), ButtonVariant::Subtle, false));
            sizes->addChild(makeIconButton(IconId::Settings, [setStatus]() { setStatus(u"Settings"_s); },
                                           T::ControlSize::Md, static_cast<qreal>(T::Type::Title), ButtonVariant::Ghost, true));
            addAction(btnGroup, u"Sizes & icon controls"_s, u"Small, regular, large and circular icon buttons"_s, sizes);
        }
        page->addGroup(btnGroup);

        // Created before SliderRow so the slider drives it directly.
        auto* progDet = new ProgressBar();
        progDet->setFraction(0.61);
        progDet->setShowText(true);
        progDet->setColorRole(ColorRole::Accent);

        auto* controlsGroup = new PreferencesGroup();
        controlsGroup->setTitle(u"Controls & Inputs"_s);
        {
            auto* swRow = new SwitchRow();
            swRow->setIcon(IconId::Sliders);
            swRow->setTitle(u"Spring toggle"_s);
            swRow->setSubtitle(u"Enabled"_s);
            swRow->setChecked(true);
            QPointer<SwitchRow> swPtr(swRow);
            swRow->setOnToggled([swPtr](bool on) {
                if (auto* r = swPtr.data()) r->setSubtitle(on ? u"Enabled"_s : u"Disabled"_s);
            });
            controlsGroup->addRow(swRow);

            auto* sliderRow = new SliderRow();
            sliderRow->setTitle(u"Progress level"_s);
            sliderRow->setSubtitle(u"Coupled directly to the determinate progress bar below"_s);
            sliderRow->setRange(0.0, 100.0);
            sliderRow->setStep(1.0);
            sliderRow->setUnitSuffix(u"%"_s);
            sliderRow->setValue(61.0);
            QPointer<ProgressBar> progPtr(progDet);
            sliderRow->setOnValueChanged([progPtr](double v) {
                if (auto* p = progPtr.data()) p->setFraction(std::clamp(v / 100.0, 0.0, 1.0));
            });
            controlsGroup->addRow(sliderRow);

            auto* seg = new Segmented();
            seg->setOptions({u"Day"_s, u"Week"_s, u"Month"_s});
            seg->setSelectedIndex(1);
            seg->setControlHeight(T::ControlSize::Md);
            seg->setImplicitWidth(220.0);
            addAction(controlsGroup, u"Segmented"_s, u"Sliding capsule selector for mutually exclusive views"_s, seg);

            auto* colorRow = new ColorRow();
            colorRow->setIcon(IconId::Palette);
            colorRow->setTitle(u"Accent swatches"_s);
            colorRow->setSubtitle(u"Theme-harmonized color palette selector"_s);
            colorRow->setColors({resolveColor(ColorRole::Accent), resolveColor(ColorRole::Success),
                                 resolveColor(ColorRole::Warning), resolveColor(ColorRole::Danger),
                                 resolveColor(ColorRole::TextMuted)});
            colorRow->setSelectedIndex(0);
            controlsGroup->addRow(colorRow);

            auto* entryRow = new EntryRow();
            entryRow->setTitle(u"Text field (0 chars)"_s);
            entryRow->setPlaceholder(u"Type here"_s);
            QPointer<EntryRow> entryPtr(entryRow);
            entryRow->setOnTextChanged([entryPtr](const QString& text) {
                if (auto* r = entryPtr.data()) r->setTitle(u"Text field (%1 chars)"_s.arg(text.size()));
            });
            controlsGroup->addRow(entryRow);

            auto* shortcut = new ShortcutLabel();
            shortcut->setShortcut(u"Super+Space"_s);
            addAction(controlsGroup, u"Shortcut label"_s, u"Keycap hint pills for command accelerators"_s, shortcut);
        }
        page->addGroup(controlsGroup);

        auto* visGroup = new PreferencesGroup();
        visGroup->setTitle(u"Visuals & Activity"_s);
        {
            auto* barsWrap = new FlexItem(FlexDirection::Column);
            barsWrap->setPadding(T::Space::Md, T::Space::Lg);
            barsWrap->setSpacing(T::Space::Sm);
            barsWrap->addChild(progDet);
            auto* progIndet = new ProgressBar();
            progIndet->setIndeterminate(true);
            progIndet->setColorRole(ColorRole::Accent);
            barsWrap->addChild(progIndet);
            visGroup->addRow(barsWrap);

            auto* strip = makeStrip(T::Space::Md);
            for (const IconId ic : {IconId::Palette, IconId::Sliders, IconId::Layers, IconId::Sparkles}) {
                auto* icon = new Icon();
                icon->setIcon(ic);
                icon->setSize(T::ControlSize::ToolbarIcon);
                icon->setColorRole(ColorRole::TextMuted);
                strip->addChild(icon);
            }
            auto* avatar = new Avatar();
            avatar->setText(u"Lerp Runtime"_s);
            avatar->setSize(T::ControlSize::HeroBtn);
            strip->addChild(avatar);
            auto* spinner = new Spinner();
            spinner->setSize(T::ControlSize::Xs);
            spinner->setColorRole(ColorRole::TextMuted);
            spinner->setSpinning(true);
            strip->addChild(spinner);
            addAction(visGroup, u"Vector icons, Avatar & Spinner"_s,
                      u"GPU-atlased Lucide icons and 60fps activity indicator"_s, strip);
        }
        page->addGroup(visGroup);

        auto* msg = new InlineMessage();
        msg->setTone(MessageTone::Info);
        msg->setTitle(u"Widget Showcase"_s);
        msg->setText(u"All surfaces, controls, and typography use semantic ColorRole and Tokens values with live theme synchronization."_s);
        msg->setDismissible(false);
        page->addWidget(msg);

        page->markLayoutDirty();
        return page;
    }
};

} // namespace

void registerBuiltinPlugins(PluginHost& host) {
    {
        PluginManifest m = makeBaseManifest(
            u"lerp.clock"_s, u"Clock"_s,
            u"The menu-bar clock following system 24-hour, date, and seconds settings. Left-click opens Notification Center; right-click opens Calendar."_s,
            {PluginKind::BarWidget}, true);
        m.barWidget = {u"Clock"_s, u"Time"_s, false, u"right"_s, 1000};
        SettingFieldSpec fmt;
        fmt.key = u"format"_s;
        fmt.type = u"string"_s;
        fmt.label = u"Date and time format (empty follows the system)"_s;
        fmt.placeholder = u"ddd d MMM  HH:mm"_s;
        m.settingSchema.push_back(std::move(fmt));
        m.settingDefaults.insert(u"format"_s, QString{});
        host.registerBuiltin(m, []() { return std::make_unique<ClockPlugin>(); });
    }

    {
        PluginManifest m = makeBaseManifest(
            u"lerp.notifications"_s, u"Notifications"_s,
            u"Owns the org.freedesktop.Notifications D-Bus name for the shell; the Menu Bar renders its history, popups and sounds."_s,
            {PluginKind::Service}, true);
        m.required = true;
        m.capabilities = {u"notifications"_s};
        host.registerBuiltin(m, []() {
            return std::make_unique<ShellServicePlugin>(
                u"notifications"_s, QHash<QString, QString>{}, [](bool started) {
                    return QJsonObject{{u"state"_s, started ? u"running"_s : u"disabled"_s}, {u"running"_s, started}, {u"enabled"_s, started}};
                });
        });
    }

    {
        PluginManifest m = makeBaseManifest(
            u"lerp.media"_s, u"Media"_s,
            u"Owns MPRIS player discovery and selection for the shell. The Menu Bar's now-playing tile and the desktop Player widgets bind this service instead of each repeating the playing-first rule."_s,
            {PluginKind::Service}, true);
        m.capabilities = {u"audio"_s};
        host.registerBuiltin(m, []() {
            return std::make_unique<ShellServicePlugin>(
                u"media"_s,
                QHash<QString, QString>{{u"playPause"_s, u"media-play-pause"_s}, {u"next"_s, u"media-next"_s}, {u"previous"_s, u"media-previous"_s}},
                [](bool started) {
                    return QJsonObject{
                        {u"running"_s, started}, {u"available"_s, started}, {u"hasPlayer"_s, false},
                        {u"playerCount"_s, 0}, {u"playing"_s, false}, {u"title"_s, QString{}}, {u"artist"_s, QString{}}};
                });
        });
    }

    for (const ToolPluginDesc& desc : kToolPlugins) registerToolPlugin(host, desc);

    {
        PluginManifest m = makeBaseManifest(
            u"lerp.keybind-cheatsheet"_s, u"Keybind cheatsheet"_s,
            u"A live menu of Hyprland keybindings. lerp-keybinds reads the chords and descriptions from hyprctl binds -j; clicking a row copies its chord."_s,
            {PluginKind::Menu}, false);
        m.capabilities = {u"exec"_s, u"clipboard"_s};
        m.keepLoaded = true;
        host.registerBuiltin(m, []() { return std::make_unique<KeybindCheatsheetPlugin>(); });
    }

    {
        PluginManifest m = makeBaseManifest(
            u"lerp.gallery"_s, u"UI Gallery"_s,
            u"A first-party panel gallery of selected UI kit primitives: labels and tags, buttons, selection controls, text and colour fields, swatches, surfaces and visuals. Used to review the kit and to anchor golden screenshots."_s,
            {PluginKind::Panel}, false);
        m.keepLoaded = true;
        m.panel = {860, 620, u"window"_s};
        host.registerBuiltin(m, []() { return std::make_unique<GalleryPlugin>(); });
    }
}

} // namespace lerp::shell::plugin

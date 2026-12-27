#pragma once

#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>
#include <QVector>

#include <cstdint>
#include <optional>

namespace lerp::shell::plugin {

enum class PluginKind : std::uint8_t {
    BarWidget = 0,
    Panel,
    Overlay,
    Menu,
    Service,
    DockItem,
    DesktopWidget,
    ControlTile,
    SearchProvider,
    SettingsPage,
    Command,
    Ipc,
    Theme,
};

enum class PluginRuntime : std::uint8_t {
    Builtin = 0,
    NativeSo,
    Invalid,
};

enum class MouseButton : std::uint8_t {
    Left = 0,
    Right,
    Middle,
};

struct PluginAbiInfo {
    std::uint32_t abiVersion;
    std::uint32_t qtMajor;
    std::uint32_t qtMinor;
    std::uint32_t apiSignature;
};
static_assert(std::is_standard_layout_v<PluginAbiInfo> && std::is_trivially_copyable_v<PluginAbiInfo>,
              "PluginAbiInfo must remain a C-compatible ABI struct");

using TaskId = std::uint64_t;

enum class CommandStatus : std::uint8_t {
    Exited = 0,
    TimedOut,
    FailedToStart,
    Cancelled,
    OutputLimitExceeded,
};

struct CommandRequest {
    QString program;
    QStringList args;
    QByteArray stdinData;
    QMap<QString, QString> extraEnv;
    QString workingDir;
    int timeoutMs = 15000;
    std::size_t maxOutputBytes = 1024u * 1024u; // 1 MiB cap
    bool stripAnsi = false;
};

struct CommandResult {
    CommandStatus status = CommandStatus::FailedToStart;
    int exitCode = -1;
    QByteArray stdoutBytes;
    QByteArray stderrBytes;
    QString error;

    [[nodiscard]] bool ok() const noexcept {
        return status == CommandStatus::Exited && exitCode == 0;
    }
    [[nodiscard]] QString stdoutText() const { return QString::fromUtf8(stdoutBytes); }
    [[nodiscard]] QString stderrText() const { return QString::fromUtf8(stderrBytes); }
};

struct HttpRequest {
    QString method = QStringLiteral("GET");
    QString url;
    QString unixSocketPath; // Optional local AF_UNIX daemon (e.g. Tailscale/Docker LocalAPI)
    QMap<QString, QString> headers;
    QByteArray body;
    int timeoutMs = 15000;
    std::size_t maxResponseBytes = 4u * 1024u * 1024u; // 4 MiB cap
    bool followRedirects = true;
};

struct HttpResult {
    bool ok = false;
    bool timedOut = false;
    bool cancelled = false;
    int statusCode = 0;
    QMap<QString, QString> headers; // lowercased header names
    QByteArray body;
    QString error;

    [[nodiscard]] QString text() const { return QString::fromUtf8(body); }
};

struct FileReadResult {
    bool ok = false;
    bool truncated = false;
    QByteArray bytes;
    QString error;
};

struct JsonReadResult {
    bool ok = false;
    QJsonDocument document;
    QString error;
};

struct SecretResult {
    bool ok = false;
    bool found = false;
    QString value;
    QString error;
};

enum class PluginChange : std::uint32_t {
    None          = 0u,
    BarWidget     = 1u << 0,
    DockItem      = 1u << 1,
    DesktopWidget = 1u << 2,
    ControlTile   = 1u << 3,
    Commands      = 1u << 4,
    Search        = 1u << 5,
    Service       = 1u << 6,
    Menu          = 1u << 7,
    Panel         = 1u << 8,
    Overlay       = 1u << 9,
    Theme         = 1u << 10,
    All           = 0x7FFu,
};

[[nodiscard]] constexpr std::uint32_t operator|(PluginChange a, PluginChange b) noexcept {
    return static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b);
}
[[nodiscard]] constexpr std::uint32_t operator|(std::uint32_t a, PluginChange b) noexcept {
    return a | static_cast<std::uint32_t>(b);
}
[[nodiscard]] constexpr bool hasChange(std::uint32_t mask, PluginChange flag) noexcept {
    return (mask & static_cast<std::uint32_t>(flag)) != 0u;
}

struct SettingFieldSpec {
    QString key;
    QString type; // bool | enum | int | real | color | string
    QString label;
    QString description;
    QString placeholder;
    QStringList values;
    double min = 0.0;
    double max = 100.0;
    double step = 1.0;
    bool hasMin = false;
    bool hasMax = false;
    bool secret = false;
    QString visibleWhenKey;
    QVariant visibleWhenEquals;
};

struct BarWidgetMeta {
    QString displayName;
    QString category;
    bool allowMultiple = false;
    QString defaultSection = QStringLiteral("right");
    int defaultIndex = 0;
};

struct PanelMeta {
    int width = 420;
    int height = 320;
    QString style = QStringLiteral("window"); // "popover" | "window"
};

struct DesktopWidgetMeta {
    int x = 40;
    int y = 40;
    int width = 280;
    int height = 160;
    int minWidth = 40;
    int minHeight = 40;
    bool resizable = false;
    bool draggable = false;
    QStringList sizes;
};

struct ControlTileMeta {
    QString title;
    QString category = QStringLiteral("plugins");
    QString size = QStringLiteral("2x1"); // "1x1" | "2x1" | "2x2" | "4x1" | "1x2"
    bool defaultVisible = true;
};

struct SearchProviderMeta {
    QString prefix;
    int minChars = 0;
    double priority = 0.0;
};

struct PluginManifest {
    int schemaVersion = 1;
    int apiVersion = 1;
    QString id;
    QString name;
    QString description;
    QString version;
    QString author;
    QString license;
    QString homepage;
    QString minLerpVersion;

    QVector<PluginKind> kinds;
    QHash<QString, QString> entryPoints;
    QString libraryPath; // relative path to native .so when runtime == NativeSo
    QStringList capabilities;
    QStringList sessionModes{QStringLiteral("user")};
    QStringList requiredBinaries;
    QString startupCheckScript;

    bool keepLoaded = false;
    bool required = false;
    bool hasDefaultEnabled = false;
    bool defaultEnabled = true;
    QString clonedFrom;
    bool cloneRestoresSource = false;

    BarWidgetMeta barWidget;
    PanelMeta panel;
    DesktopWidgetMeta desktopWidget;
    ControlTileMeta controlTile;
    SearchProviderMeta searchProvider;

    QVector<SettingFieldSpec> settingSchema;
    QVariantMap settingDefaults;
    QJsonObject rawJson;

    [[nodiscard]] bool hasKind(PluginKind kind) const noexcept {
        return kinds.contains(kind);
    }
    [[nodiscard]] bool hasCapability(QStringView cap) const noexcept {
        for (const QString& c : capabilities) {
            if (c == cap) return true;
        }
        return false;
    }
};

struct PluginDescriptor {
    QString id;
    QString dir;
    bool builtin = false;
    PluginRuntime runtime = PluginRuntime::Invalid;
    PluginManifest manifest;
    bool enabled = false;
    bool trusted = false;
    bool unhealthy = false;
    QString error;
    QStringList errorHistory;
    int revision = 1;
};

struct BarPlacement {
    QString id;
    QString section = QStringLiteral("right");
    int index = 0;

    bool operator==(const BarPlacement&) const = default;
};

struct BarWidgetState {
    QString text;
    QString icon;
    QString tooltip;
    QColor accentColor;
    bool active = false;
    bool visible = true;
    bool clickable = true;

    bool operator==(const BarWidgetState&) const = default;
};

struct DockItemState {
    QString label;
    QString icon;
    QString badgeText;
    bool active = false;
    bool running = false;
    bool visible = true;

    bool operator==(const DockItemState&) const = default;
};

struct ControlTileState {
    QString pluginId;
    QString title;
    QString subtitle;
    QString icon;
    QString kind = QStringLiteral("toggle"); // "toggle" | "slider"
    QString size = QStringLiteral("2x1");
    bool active = false;
    double value = 0.0;
    QString category = QStringLiteral("plugins");

    bool operator==(const ControlTileState&) const = default;
};

struct PluginCommandItem {
    QString pluginId;
    QString id;
    QString title;
    QString subtitle;
    QString icon;
};

struct PluginSearchResult {
    QString pluginId;
    QString id;
    QString title;
    QString subtitle;
    QString icon;
    QString kind;
    double score = 0.0;
};

struct PluginMenuItem {
    QString id;
    QString label;
    QString subtitle;
    QString icon;
    bool checked = false;
    bool enabled = true;
    bool separator = false;

    bool operator==(const PluginMenuItem&) const = default;
};

struct ThemeTokenPatch {
    bool valid = false;
    std::optional<QColor> accent;
    std::optional<bool> dark;
    std::optional<bool> reduceMotion;
    std::optional<bool> reduceTransparency;
    std::optional<QString> fontFamily;
    QVariantMap space;
    QVariantMap radius;
    QVariantMap motion;
    QVariantMap type;

    [[nodiscard]] bool hasAnyToken() const noexcept {
        return accent.has_value() || dark.has_value() || reduceMotion.has_value()
            || reduceTransparency.has_value() || fontFamily.has_value()
            || !space.isEmpty() || !radius.isEmpty() || !motion.isEmpty() || !type.isEmpty();
    }

    bool operator==(const ThemeTokenPatch&) const = default;
};

struct ThemeSnapshot {
    bool dark = true;
    QColor accent{QStringLiteral("#3B82F6")};
    QString fontFamily;
    bool reduceMotion = false;
    bool highContrast = false;
    bool reduceTransparency = false;

    bool operator==(const ThemeSnapshot&) const = default;
};

struct SystemAudioSnapshot {
    bool available = false;
    double volume = 0.0;
    bool muted = false;
};

struct SystemNetworkSnapshot {
    bool available = false;
    bool wifiOn = false;
    bool connected = false;
    QString ssid;
};

struct SystemBluetoothSnapshot {
    bool available = false;
    bool powered = false;
};

struct SystemCaptureSnapshot {
    bool available = false;
    bool recording = false;
    int recordingSeconds = 0;
};

struct SurfaceAnchor {
    QString screenName;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int edge = -1; // PanelEdge enum value when triggered from a panel, -1 if unspecified
    bool valid = false;
};

} // namespace lerp::shell::plugin

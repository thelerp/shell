#pragma once

#include <QJsonObject>
#include <QString>
#include <QVariantMap>
#include <QVector>

#include <cstdint>
#include <expected>
#include <optional>

namespace lerp::shell {

enum class PanelEdge : std::uint8_t { Top, Bottom, Left, Right };
enum class FormFactor : std::uint8_t { Horizontal, Vertical };
enum class PanelLengthMode : std::uint8_t { Fill, FitContent };
enum class PanelAlignment : std::uint8_t { Start, Center, End };
enum class PanelVisibility : std::uint8_t { AlwaysVisible, AutoHide, DodgeWindows, WindowsGoBelow };
enum class PanelOpacityMode : std::uint8_t { Transparent, Adaptive, Translucent, Opaque };
enum class OutputTargetKind : std::uint8_t { All, Primary, Active, Index, Name };
enum class OverlayAnchor : std::uint8_t {
    Center,
    TopStart,
    TopCenter,
    TopEnd,
    BottomStart,
    BottomCenter,
    BottomEnd,
};

[[nodiscard]] constexpr bool isVerticalEdge(PanelEdge edge) noexcept {
    return edge == PanelEdge::Left || edge == PanelEdge::Right;
}

[[nodiscard]] constexpr FormFactor formFactorForEdge(PanelEdge edge) noexcept {
    return isVerticalEdge(edge) ? FormFactor::Vertical : FormFactor::Horizontal;
}

struct AutoHideConfig {
    int waitMs = 450;
    int transitionMs = 200;
    int unhideDelayMs = 120;
    int edgeHandlePx = 4;

    bool operator==(const AutoHideConfig&) const = default;
};

struct OutputSelector {
    OutputTargetKind kind = OutputTargetKind::All;
    int index = 0;
    QString name;

    bool operator==(const OutputSelector&) const = default;
};

struct PanelModuleConfig {
    QString id;
    QVariantMap config;

    bool operator==(const PanelModuleConfig&) const = default;
};

struct PanelConfig {
    QString id;
    bool enabled = true;
    PanelEdge edge = PanelEdge::Top;
    PanelLengthMode lengthMode = PanelLengthMode::Fill;
    PanelAlignment alignment = PanelAlignment::Center;
    int thicknessPx = 28;

    bool floating = false;
    int edgeMarginPx = 0;
    int cornerRadiusPx = 0;
    int paddingPx = 8;
    int spacingPx = 4;

    PanelVisibility visibility = PanelVisibility::AlwaysVisible;
    AutoHideConfig autoHide;
    PanelOpacityMode opacityMode = PanelOpacityMode::Adaptive;
    bool keepStyleOnMaximize = true;
    bool exclusiveZone = true;

    OutputSelector output;

    QVector<PanelModuleConfig> start;
    QVector<PanelModuleConfig> center;
    QVector<PanelModuleConfig> end;

    [[nodiscard]] bool usesMagnifiedDock() const noexcept;
    [[nodiscard]] bool reservesExclusiveZone() const noexcept;
    void normalize();

    bool operator==(const PanelConfig&) const = default;
};

struct OverlayLayoutConfig {
    OverlayAnchor launcherAnchor = OverlayAnchor::Center;
    OverlayAnchor controlCenterAnchor = OverlayAnchor::TopEnd;
    OverlayAnchor notificationsAnchor = OverlayAnchor::TopEnd;

    bool operator==(const OverlayLayoutConfig&) const = default;
};

struct ShellLayoutConfig {
    int version = 1;
    QString presetId = QStringLiteral("lerp");
    QVector<PanelConfig> panels;
    OverlayLayoutConfig overlays;

    void normalize();
    [[nodiscard]] const PanelConfig* findPanel(QStringView panelId) const noexcept;
    [[nodiscard]] PanelConfig* findPanel(QStringView panelId) noexcept;

    bool operator==(const ShellLayoutConfig&) const = default;
};

struct ShellPreset {
    int version = 1;
    QString id;
    QString name;
    QString description;
    bool userDefined = false;
    QString sourcePath;
    ShellLayoutConfig layout;

    bool operator==(const ShellPreset&) const = default;
};

[[nodiscard]] QJsonObject toJson(const PanelConfig& cfg);
[[nodiscard]] PanelConfig panelConfigFromJson(const QJsonObject& obj);
[[nodiscard]] std::expected<PanelConfig, QString> parsePanelConfigStrict(const QJsonObject& obj);

[[nodiscard]] QJsonObject toJson(const ShellLayoutConfig& cfg);
[[nodiscard]] ShellLayoutConfig shellLayoutConfigFromJson(const QJsonObject& obj);
[[nodiscard]] std::expected<ShellLayoutConfig, QString> parseShellLayoutConfigStrict(const QJsonObject& obj);

[[nodiscard]] QJsonObject toJson(const ShellPreset& preset);
[[nodiscard]] std::optional<ShellPreset> shellPresetFromJson(const QJsonObject& obj,
                                                             bool userDefined = false,
                                                             const QString& sourcePath = {});

[[nodiscard]] ShellPreset makeDefaultLerpPreset();

// Canonical dock capsule padding shared between DockWindow and settings-to-layout sync.
inline constexpr int kDockTopPadPx = 8;
inline constexpr int kDockBottomPadPx = 9;
inline constexpr int kDockVerticalPadPx = kDockTopPadPx + kDockBottomPadPx;

[[nodiscard]] constexpr int dockThicknessForIconPx(int iconPx) noexcept {
    const int clamped = iconPx < 24 ? 24 : (iconPx > 96 ? 96 : iconPx);
    return clamped + kDockVerticalPadPx;
}

[[nodiscard]] constexpr int dockIconPxForThickness(int thicknessPx) noexcept {
    const int raw = thicknessPx - kDockVerticalPadPx;
    return raw < 24 ? 24 : (raw > 96 ? 96 : raw);
}

[[nodiscard]] bool panelPriorityHigher(const PanelConfig& a, const PanelConfig& b) noexcept;

} // namespace lerp::shell

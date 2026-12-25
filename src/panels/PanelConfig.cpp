#include "panels/PanelConfig.hpp"

#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <array>
#include <tuple>

namespace lerp::shell {

using namespace Qt::StringLiterals;

namespace {

template <typename E>
struct EnumEntry {
    E value;
    QLatin1StringView key;
};

template <typename E, std::size_t N>
QString lookupKey(const std::array<EnumEntry<E>, N>& table, E v) {
    for (const auto& e : table) {
        if (e.value == v) return QString::fromLatin1(e.key.data(), e.key.size());
    }
    return QString::fromLatin1(table[0].key.data(), table[0].key.size());
}

template <typename E, std::size_t N>
std::optional<E> lookupEnumStrict(const std::array<EnumEntry<E>, N>& table, QStringView raw) {
    const QString low = raw.toString().trimmed().toLower();
    for (const auto& e : table) {
        if (low == e.key) return e.value;
    }
    return std::nullopt;
}

template <typename E, std::size_t N>
E lookupEnum(const std::array<EnumEntry<E>, N>& table, QStringView raw, E fallback) {
    return lookupEnumStrict(table, raw).value_or(fallback);
}

constexpr std::array<EnumEntry<PanelEdge>, 4> kEdgeMap{{
    {PanelEdge::Top, QLatin1StringView("top")},
    {PanelEdge::Bottom, QLatin1StringView("bottom")},
    {PanelEdge::Left, QLatin1StringView("left")},
    {PanelEdge::Right, QLatin1StringView("right")},
}};

constexpr std::array<EnumEntry<PanelLengthMode>, 2> kLengthMap{{
    {PanelLengthMode::Fill, QLatin1StringView("fill")},
    {PanelLengthMode::FitContent, QLatin1StringView("fit-content")},
}};

constexpr std::array<EnumEntry<PanelAlignment>, 3> kAlignMap{{
    {PanelAlignment::Start, QLatin1StringView("start")},
    {PanelAlignment::Center, QLatin1StringView("center")},
    {PanelAlignment::End, QLatin1StringView("end")},
}};

constexpr std::array<EnumEntry<PanelVisibility>, 4> kVisMap{{
    {PanelVisibility::AlwaysVisible, QLatin1StringView("always-visible")},
    {PanelVisibility::AutoHide, QLatin1StringView("auto-hide")},
    {PanelVisibility::DodgeWindows, QLatin1StringView("dodge-windows")},
    {PanelVisibility::WindowsGoBelow, QLatin1StringView("windows-go-below")},
}};

constexpr std::array<EnumEntry<PanelOpacityMode>, 4> kOpacityMap{{
    {PanelOpacityMode::Transparent, QLatin1StringView("transparent")},
    {PanelOpacityMode::Adaptive, QLatin1StringView("adaptive")},
    {PanelOpacityMode::Translucent, QLatin1StringView("translucent")},
    {PanelOpacityMode::Opaque, QLatin1StringView("opaque")},
}};

constexpr std::array<EnumEntry<OutputTargetKind>, 5> kOutputMap{{
    {OutputTargetKind::All, QLatin1StringView("all")},
    {OutputTargetKind::Primary, QLatin1StringView("primary")},
    {OutputTargetKind::Active, QLatin1StringView("active")},
    {OutputTargetKind::Index, QLatin1StringView("index")},
    {OutputTargetKind::Name, QLatin1StringView("name")},
}};

constexpr std::array<EnumEntry<OverlayAnchor>, 11> kAnchorMap{{
    {OverlayAnchor::Center, QLatin1StringView("center")},
    {OverlayAnchor::TopStart, QLatin1StringView("top-start")},
    {OverlayAnchor::TopCenter, QLatin1StringView("top-center")},
    {OverlayAnchor::TopEnd, QLatin1StringView("top-end")},
    {OverlayAnchor::BottomStart, QLatin1StringView("bottom-start")},
    {OverlayAnchor::BottomCenter, QLatin1StringView("bottom-center")},
    {OverlayAnchor::BottomEnd, QLatin1StringView("bottom-end")},
    {OverlayAnchor::TopStart, QLatin1StringView("top-left")},
    {OverlayAnchor::TopEnd, QLatin1StringView("top-right")},
    {OverlayAnchor::BottomStart, QLatin1StringView("bottom-left")},
    {OverlayAnchor::BottomEnd, QLatin1StringView("bottom-right")},
}};

QJsonArray modulesToJson(const QVector<PanelModuleConfig>& mods) {
    QJsonArray arr;
    for (const auto& m : mods) {
        const QString id = m.id.trimmed();
        if (id.isEmpty()) continue;
        QJsonObject obj{{u"id"_s, id}};
        if (!m.config.isEmpty()) obj.insert(u"config"_s, QJsonObject::fromVariantMap(m.config));
        arr.push_back(obj);
    }
    return arr;
}

QVector<PanelModuleConfig> modulesFromJson(const QJsonArray& arr) {
    QVector<PanelModuleConfig> out;
    out.reserve(arr.size());
    for (const QJsonValue& val : arr) {
        if (val.isString()) {
            if (const QString id = val.toString().trimmed(); !id.isEmpty()) out.push_back({id, {}});
            continue;
        }
        if (!val.isObject()) continue;
        const QJsonObject obj = val.toObject();
        const QString id = obj.value(u"id"_s).toString().trimmed();
        if (id.isEmpty()) continue;
        const QJsonValue cfgVal = obj.value(u"config"_s);
        out.push_back({id, cfgVal.isObject() ? cfgVal.toObject().toVariantMap() : QVariantMap{}});
    }
    return out;
}

auto priorityTuple(const PanelConfig& p) noexcept {
    return std::tuple{
        p.lengthMode == PanelLengthMode::Fill,
        p.visibility == PanelVisibility::AlwaysVisible,
        !p.floating,
        p.edgeMarginPx == 0,
    };
}

} // namespace

bool PanelConfig::usesMagnifiedDock() const noexcept {
    auto hasDock = [](const QVector<PanelModuleConfig>& mods) {
        return std::any_of(mods.cbegin(), mods.cend(), [](const PanelModuleConfig& m) {
            return m.id == u"builtin.dock-apps";
        });
    };
    return hasDock(start) || hasDock(center) || hasDock(end);
}

bool PanelConfig::reservesExclusiveZone() const noexcept {
    return enabled && exclusiveZone && visibility == PanelVisibility::AlwaysVisible;
}

void PanelConfig::normalize() {
    id = id.trimmed();
    thicknessPx = std::clamp(thicknessPx, 20, 128);
    edgeMarginPx = std::clamp(edgeMarginPx, 0, 48);
    cornerRadiusPx = std::clamp(cornerRadiusPx, 0, 40);
    paddingPx = std::clamp(paddingPx, 0, 32);
    spacingPx = std::clamp(spacingPx, 0, 32);
    autoHide.waitMs = std::clamp(autoHide.waitMs, 0, 5000);
    autoHide.transitionMs = std::clamp(autoHide.transitionMs, 0, 1000);
    autoHide.unhideDelayMs = std::clamp(autoHide.unhideDelayMs, 0, 1000);
    autoHide.edgeHandlePx = std::clamp(autoHide.edgeHandlePx, 1, 16);
    output.index = std::max(0, output.index);
    output.name = output.name.trimmed();
}

void ShellLayoutConfig::normalize() {
    if (version <= 0) version = 1;
    QSet<QString> seen;
    int suffix = 1;
    for (auto& panel : panels) {
        panel.normalize();
        if (panel.id.isEmpty() || seen.contains(panel.id)) {
            const QString base = panel.id.isEmpty() ? u"panel"_s : panel.id;
            QString candidate;
            do {
                candidate = u"%1-%2"_s.arg(base).arg(suffix++);
            } while (seen.contains(candidate));
            panel.id = candidate;
        }
        seen.insert(panel.id);
    }
}

const PanelConfig* ShellLayoutConfig::findPanel(QStringView panelId) const noexcept {
    for (const auto& p : panels) {
        if (p.id == panelId) return &p;
    }
    return nullptr;
}

PanelConfig* ShellLayoutConfig::findPanel(QStringView panelId) noexcept {
    for (auto& p : panels) {
        if (p.id == panelId) return &p;
    }
    return nullptr;
}

QJsonObject toJson(const PanelConfig& cfg) {
    QJsonObject outObj{{u"kind"_s, lookupKey(kOutputMap, cfg.output.kind)}};
    if (cfg.output.kind == OutputTargetKind::Index) outObj.insert(u"index"_s, cfg.output.index);
    if (cfg.output.kind == OutputTargetKind::Name) outObj.insert(u"name"_s, cfg.output.name);

    QJsonObject obj{
        {u"id"_s, cfg.id},
        {u"enabled"_s, cfg.enabled},
        {u"edge"_s, lookupKey(kEdgeMap, cfg.edge)},
        {u"lengthMode"_s, lookupKey(kLengthMap, cfg.lengthMode)},
        {u"alignment"_s, lookupKey(kAlignMap, cfg.alignment)},
        {u"thicknessPx"_s, cfg.thicknessPx},
        {u"floating"_s, cfg.floating},
        {u"edgeMarginPx"_s, cfg.edgeMarginPx},
        {u"cornerRadiusPx"_s, cfg.cornerRadiusPx},
        {u"paddingPx"_s, cfg.paddingPx},
        {u"spacingPx"_s, cfg.spacingPx},
        {u"visibility"_s, lookupKey(kVisMap, cfg.visibility)},
        {u"autoHide"_s, QJsonObject{
            {u"waitMs"_s, cfg.autoHide.waitMs},
            {u"transitionMs"_s, cfg.autoHide.transitionMs},
            {u"unhideDelayMs"_s, cfg.autoHide.unhideDelayMs},
            {u"edgeHandlePx"_s, cfg.autoHide.edgeHandlePx},
        }},
        {u"opacityMode"_s, lookupKey(kOpacityMap, cfg.opacityMode)},
        {u"keepStyleOnMaximize"_s, cfg.keepStyleOnMaximize},
        {u"exclusiveZone"_s, cfg.exclusiveZone},
        {u"output"_s, outObj},
    };
    if (!cfg.start.isEmpty()) obj.insert(u"start"_s, modulesToJson(cfg.start));
    if (!cfg.center.isEmpty()) obj.insert(u"center"_s, modulesToJson(cfg.center));
    if (!cfg.end.isEmpty()) obj.insert(u"end"_s, modulesToJson(cfg.end));
    return obj;
}

PanelConfig panelConfigFromJson(const QJsonObject& obj) {
    PanelConfig cfg;
    cfg.id = obj.value(u"id"_s).toString();
    cfg.enabled = obj.value(u"enabled"_s).toBool(true);
    cfg.edge = lookupEnum(kEdgeMap, obj.value(u"edge"_s).toString(), PanelEdge::Top);
    cfg.lengthMode = lookupEnum(kLengthMap, obj.value(u"lengthMode"_s).toString(), PanelLengthMode::Fill);
    cfg.alignment = lookupEnum(kAlignMap, obj.value(u"alignment"_s).toString(), PanelAlignment::Center);
    cfg.thicknessPx = obj.value(u"thicknessPx"_s).toInt(28);
    cfg.floating = obj.value(u"floating"_s).toBool(false);
    cfg.edgeMarginPx = obj.value(u"edgeMarginPx"_s).toInt(cfg.floating ? 6 : 0);
    cfg.cornerRadiusPx = obj.value(u"cornerRadiusPx"_s).toInt(cfg.floating ? 12 : 0);
    cfg.paddingPx = obj.value(u"paddingPx"_s).toInt(8);
    cfg.spacingPx = obj.value(u"spacingPx"_s).toInt(4);
    cfg.visibility = lookupEnum(kVisMap, obj.value(u"visibility"_s).toString(), PanelVisibility::AlwaysVisible);
    if (const QJsonValue ahv = obj.value(u"autoHide"_s); ahv.isObject()) {
        const QJsonObject ah = ahv.toObject();
        cfg.autoHide.waitMs = ah.value(u"waitMs"_s).toInt(cfg.autoHide.waitMs);
        cfg.autoHide.transitionMs = ah.value(u"transitionMs"_s).toInt(cfg.autoHide.transitionMs);
        cfg.autoHide.unhideDelayMs = ah.value(u"unhideDelayMs"_s).toInt(cfg.autoHide.unhideDelayMs);
        cfg.autoHide.edgeHandlePx = ah.value(u"edgeHandlePx"_s).toInt(cfg.autoHide.edgeHandlePx);
    }
    cfg.opacityMode = lookupEnum(kOpacityMap, obj.value(u"opacityMode"_s).toString(), PanelOpacityMode::Adaptive);
    cfg.keepStyleOnMaximize = obj.value(u"keepStyleOnMaximize"_s).toBool(true);
    cfg.exclusiveZone = obj.value(u"exclusiveZone"_s).toBool(cfg.visibility == PanelVisibility::AlwaysVisible);
    if (const QJsonValue ov = obj.value(u"output"_s); ov.isObject()) {
        const QJsonObject outObj = ov.toObject();
        cfg.output.kind = lookupEnum(kOutputMap, outObj.value(u"kind"_s).toString(), OutputTargetKind::All);
        cfg.output.index = outObj.value(u"index"_s).toInt(0);
        cfg.output.name = outObj.value(u"name"_s).toString();
    } else if (ov.isString()) {
        cfg.output.kind = lookupEnum(kOutputMap, ov.toString(), OutputTargetKind::All);
    }
    cfg.start = modulesFromJson(obj.value(u"start"_s).toArray());
    cfg.center = modulesFromJson(obj.value(u"center"_s).toArray());
    cfg.end = modulesFromJson(obj.value(u"end"_s).toArray());
    cfg.normalize();
    return cfg;
}

namespace {

QJsonObject overlayToJson(const OverlayLayoutConfig& cfg) {
    return QJsonObject{
        {u"launcherAnchor"_s, lookupKey(kAnchorMap, cfg.launcherAnchor)},
        {u"controlCenterAnchor"_s, lookupKey(kAnchorMap, cfg.controlCenterAnchor)},
        {u"notificationsAnchor"_s, lookupKey(kAnchorMap, cfg.notificationsAnchor)},
    };
}

OverlayLayoutConfig overlayFromJson(const QJsonObject& obj) {
    return {
        .launcherAnchor = lookupEnum(kAnchorMap, obj.value(u"launcherAnchor"_s).toString(), OverlayAnchor::Center),
        .controlCenterAnchor = lookupEnum(kAnchorMap, obj.value(u"controlCenterAnchor"_s).toString(), OverlayAnchor::TopEnd),
        .notificationsAnchor = lookupEnum(kAnchorMap, obj.value(u"notificationsAnchor"_s).toString(), OverlayAnchor::TopEnd),
    };
}

} // namespace

QJsonObject toJson(const ShellLayoutConfig& cfg) {
    QJsonArray arr;
    for (const auto& p : cfg.panels) arr.push_back(toJson(p));
    return QJsonObject{
        {u"version"_s, cfg.version},
        {u"presetId"_s, cfg.presetId},
        {u"overlays"_s, overlayToJson(cfg.overlays)},
        {u"panels"_s, arr},
    };
}

ShellLayoutConfig shellLayoutConfigFromJson(const QJsonObject& obj) {
    ShellLayoutConfig cfg;
    cfg.version = obj.value(u"version"_s).toInt(1);
    cfg.presetId = obj.value(u"presetId"_s).toString(u"custom"_s);
    if (const QJsonValue ov = obj.value(u"overlays"_s); ov.isObject()) {
        cfg.overlays = overlayFromJson(ov.toObject());
    }
    for (const QJsonValue& val : obj.value(u"panels"_s).toArray()) {
        if (val.isObject()) cfg.panels.push_back(panelConfigFromJson(val.toObject()));
    }
    cfg.normalize();
    return cfg;
}

std::expected<PanelConfig, QString> parsePanelConfigStrict(const QJsonObject& obj) {
    const QString id = obj.value(u"id"_s).toString().trimmed();
    if (id.isEmpty()) return std::unexpected(u"panel requires a non-empty string 'id'"_s);

    auto checkEnum = [&](QLatin1StringView key, auto& table) -> std::expected<void, QString> {
        if (!obj.contains(key)) return {};
        const QJsonValue v = obj.value(key);
        if (!v.isString() || !lookupEnumStrict(table, v.toString()).has_value()) {
            return std::unexpected(u"panel '%1' has invalid '%2' value"_s.arg(id, QString::fromLatin1(key)));
        }
        return {};
    };
    if (auto r = checkEnum("edge"_L1, kEdgeMap); !r) return std::unexpected(r.error());
    if (auto r = checkEnum("lengthMode"_L1, kLengthMap); !r) return std::unexpected(r.error());
    if (auto r = checkEnum("alignment"_L1, kAlignMap); !r) return std::unexpected(r.error());
    if (auto r = checkEnum("visibility"_L1, kVisMap); !r) return std::unexpected(r.error());
    if (auto r = checkEnum("opacityMode"_L1, kOpacityMap); !r) return std::unexpected(r.error());

    for (const auto key : {"start"_L1, "center"_L1, "end"_L1}) {
        if (!obj.contains(key)) continue;
        if (!obj.value(key).isArray()) {
            return std::unexpected(u"panel '%1' field '%2' must be an array"_s.arg(id, QString::fromLatin1(key)));
        }
        const QJsonArray modArr = obj.value(key).toArray();
        for (qsizetype i = 0; i < modArr.size(); ++i) {
            const QJsonValue mv = modArr[i];
            if (mv.isString()) {
                if (mv.toString().trimmed().isEmpty()) {
                    return std::unexpected(u"panel '%1' %2[%3] module id cannot be empty"_s.arg(id, QString::fromLatin1(key)).arg(i));
                }
            } else if (mv.isObject()) {
                const QJsonObject mo = mv.toObject();
                if (!mo.value(u"id"_s).isString() || mo.value(u"id"_s).toString().trimmed().isEmpty()) {
                    return std::unexpected(u"panel '%1' %2[%3] requires a non-empty string 'id'"_s.arg(id, QString::fromLatin1(key)).arg(i));
                }
                if (mo.contains(u"config"_s) && !mo.value(u"config"_s).isObject()) {
                    return std::unexpected(u"panel '%1' %2[%3] 'config' must be a JSON object"_s.arg(id, QString::fromLatin1(key)).arg(i));
                }
            } else {
                return std::unexpected(u"panel '%1' %2[%3] must be a string or object"_s.arg(id, QString::fromLatin1(key)).arg(i));
            }
        }
    }
    if (obj.contains(u"output"_s)) {
        const QJsonValue outVal = obj.value(u"output"_s);
        if (outVal.isString()) {
            const auto kind = lookupEnumStrict(kOutputMap, outVal.toString());
            if (!kind.has_value()) {
                return std::unexpected(u"panel '%1' has invalid 'output' value"_s.arg(id));
            }
            if (*kind == OutputTargetKind::Name) {
                return std::unexpected(u"panel '%1' output 'name' requires an object with non-empty 'name'"_s.arg(id));
            }
        } else if (outVal.isObject()) {
            const QJsonObject oo = outVal.toObject();
            OutputTargetKind kind = OutputTargetKind::All;
            if (oo.contains(u"kind"_s)) {
                const QJsonValue kv = oo.value(u"kind"_s);
                const auto parsedKind = kv.isString() ? lookupEnumStrict(kOutputMap, kv.toString()) : std::nullopt;
                if (!parsedKind.has_value()) {
                    return std::unexpected(u"panel '%1' has invalid 'output.kind' value"_s.arg(id));
                }
                kind = *parsedKind;
            }
            if (kind == OutputTargetKind::Name && oo.value(u"name"_s).toString().trimmed().isEmpty()) {
                return std::unexpected(u"panel '%1' output.kind='name' requires a non-empty 'output.name'"_s.arg(id));
            }
        } else {
            return std::unexpected(u"panel '%1' field 'output' must be a string or object"_s.arg(id));
        }
    }
    return panelConfigFromJson(obj);
}

std::expected<ShellLayoutConfig, QString> parseShellLayoutConfigStrict(const QJsonObject& obj) {
    const QJsonValue panelsVal = obj.value(u"panels"_s);
    if (!panelsVal.isArray()) {
        return std::unexpected(u"layout requires a 'panels' array"_s);
    }
    if (obj.contains(u"overlays"_s)) {
        const QJsonValue ovVal = obj.value(u"overlays"_s);
        if (!ovVal.isObject()) {
            return std::unexpected(u"layout 'overlays' must be a JSON object"_s);
        }
        const QJsonObject ov = ovVal.toObject();
        for (const auto key : {"launcherAnchor"_L1, "controlCenterAnchor"_L1, "notificationsAnchor"_L1}) {
            if (!ov.contains(key)) continue;
            const QJsonValue v = ov.value(key);
            if (!v.isString() || !lookupEnumStrict(kAnchorMap, v.toString()).has_value()) {
                return std::unexpected(u"invalid overlay anchor '%1'"_s.arg(QString::fromLatin1(key)));
            }
        }
    }
    const QJsonArray arr = panelsVal.toArray();
    QSet<QString> seenIds;
    for (qsizetype i = 0; i < arr.size(); ++i) {
        if (!arr[i].isObject()) {
            return std::unexpected(u"panel at index %1 must be a JSON object"_s.arg(i));
        }
        const auto parsedPanel = parsePanelConfigStrict(arr[i].toObject());
        if (!parsedPanel.has_value()) {
            return std::unexpected(parsedPanel.error());
        }
        if (seenIds.contains(parsedPanel->id)) {
            return std::unexpected(u"duplicate panel id '%1'"_s.arg(parsedPanel->id));
        }
        seenIds.insert(parsedPanel->id);
    }
    return shellLayoutConfigFromJson(obj);
}

QJsonObject toJson(const ShellPreset& preset) {
    return QJsonObject{
        {u"version"_s, preset.version},
        {u"id"_s, preset.id},
        {u"name"_s, preset.name},
        {u"description"_s, preset.description},
        {u"layout"_s, toJson(preset.layout)},
    };
}

std::optional<ShellPreset> shellPresetFromJson(const QJsonObject& obj,
                                               bool userDefined,
                                               const QString& sourcePath) {
    const QString id = obj.value(u"id"_s).toString().trimmed();
    const QJsonValue layoutVal = obj.value(u"layout"_s);
    if (id.isEmpty() || !layoutVal.isObject()) return std::nullopt;

    const auto strictLayout = parseShellLayoutConfigStrict(layoutVal.toObject());
    if (!strictLayout.has_value()) return std::nullopt;

    ShellPreset preset;
    preset.version = obj.value(u"version"_s).toInt(1);
    preset.id = id;
    preset.name = obj.value(u"name"_s).toString(id);
    preset.description = obj.value(u"description"_s).toString();
    preset.userDefined = userDefined;
    preset.sourcePath = sourcePath;
    preset.layout = *strictLayout;
    preset.layout.presetId = preset.id;
    return preset;
}

ShellPreset makeDefaultLerpPreset() {
    ShellPreset preset;
    preset.id = u"lerp"_s;
    preset.name = u"Lerp"_s;
    preset.description = u"Top menu bar with a floating bottom dock and centered Spotlight launcher."_s;
    preset.layout.presetId = preset.id;

    PanelConfig topBar;
    topBar.id = u"top-bar"_s;
    topBar.start = {
        {u"builtin.logo"_s, {}},
        {u"builtin.workspaces"_s, {}},
        {u"builtin.plugins"_s, {{u"section"_s, u"left"_s}}},
    };
    topBar.center = {{u"builtin.plugins"_s, {{u"section"_s, u"center"_s}}}};
    topBar.end = {
        {u"builtin.tray"_s, {}},
        {u"builtin.plugins"_s, {{u"section"_s, u"right-begin"_s}}},
        {u"builtin.bluetooth"_s, {}},
        {u"builtin.volume"_s, {}},
        {u"builtin.keyboard"_s, {}},
        {u"builtin.recording"_s, {}},
        {u"builtin.battery"_s, {}},
        {u"builtin.wifi"_s, {}},
        {u"builtin.search"_s, {}},
        {u"builtin.a11y"_s, {}},
        {u"builtin.control-center"_s, {}},
        {u"builtin.plugins"_s, {{u"section"_s, u"right"_s}}},
        {u"builtin.clock"_s, {}},
        {u"builtin.privacy"_s, {}},
    };

    PanelConfig dock;
    dock.id = u"dock"_s;
    dock.edge = PanelEdge::Bottom;
    dock.lengthMode = PanelLengthMode::FitContent;
    dock.thicknessPx = dockThicknessForIconPx(52);
    dock.floating = true;
    dock.edgeMarginPx = 6;
    dock.cornerRadiusPx = 18;
    dock.paddingPx = 10;
    dock.spacingPx = 6;
    dock.visibility = PanelVisibility::DodgeWindows;
    dock.opacityMode = PanelOpacityMode::Translucent;
    dock.exclusiveZone = true;
    dock.center = {{u"builtin.dock-apps"_s, {}}};

    preset.layout.panels = {topBar, dock};
    preset.layout.normalize();
    return preset;
}

bool panelPriorityHigher(const PanelConfig& a, const PanelConfig& b) noexcept {
    return priorityTuple(a) > priorityTuple(b);
}

} // namespace lerp::shell

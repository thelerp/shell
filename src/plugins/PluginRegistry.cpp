#include "plugins/PluginRegistry.hpp"

#include "platform/WatchedJsonFile.hpp"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLocale>
#include <QMetaType>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

namespace lerp::shell::plugin {

using namespace Qt::StringLiterals;

namespace {

constexpr int kSettingsSaveDebounceMs = 300;
constexpr int kStateSaveDebounceMs = 400;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

struct KindMeta {
    PluginKind kind;
    QStringView manifestName;
    QStringView entryKey;
};

constexpr std::array<KindMeta, 13> kKinds{{
    {PluginKind::BarWidget,      u"bar-widget",      u"barWidget"},
    {PluginKind::Panel,          u"panel",           u"panel"},
    {PluginKind::Overlay,        u"overlay",         u"overlay"},
    {PluginKind::Menu,           u"menu",            u"menu"},
    {PluginKind::Service,        u"service",         u"service"},
    {PluginKind::DockItem,       u"dock-item",       u"dockItem"},
    {PluginKind::DesktopWidget,  u"desktop-widget",  u"desktopWidget"},
    {PluginKind::ControlTile,    u"control-tile",    u"controlTile"},
    {PluginKind::SearchProvider, u"search-provider", u"searchProvider"},
    {PluginKind::SettingsPage,   u"settings-page",   u"settingsPage"},
    {PluginKind::Command,        u"command",         u"command"},
    {PluginKind::Ipc,            u"ipc",             u"ipc"},
    {PluginKind::Theme,          u"theme",           u"theme"},
}};

[[nodiscard]] bool isValidSessionMode(QStringView mode) noexcept {
    return mode == u"user" || mode == u"lock" || mode == u"greeter";
}

[[nodiscard]] bool isValidDesktopSize(QStringView size) noexcept {
    return size == u"1x1" || size == u"2x1" || size == u"2x2";
}

[[nodiscard]] bool isValidControlTileSize(QStringView size) noexcept {
    return size == u"1x1" || size == u"2x1" || size == u"2x2"
        || size == u"4x1" || size == u"1x2";
}

[[nodiscard]] bool isValidSettingType(QStringView type) noexcept {
    return type == u"bool" || type == u"enum" || type == u"int"
        || type == u"real" || type == u"color" || type == u"string";
}

[[nodiscard]] bool isVariantNumeric(const QVariant& v, double* out) noexcept {
    const int tid = v.typeId();
    if (tid == QMetaType::Bool || !v.isValid() || v.isNull()) return false;
    if (tid != QMetaType::Int && tid != QMetaType::UInt && tid != QMetaType::LongLong
        && tid != QMetaType::ULongLong && tid != QMetaType::Double && tid != QMetaType::Float) {
        return false;
    }
    bool ok = false;
    const double d = v.toDouble(&ok);
    if (!ok || !std::isfinite(d)) return false;
    if (out) *out = (d == 0.0) ? 0.0 : d;
    return true;
}

std::optional<double> parseFiniteDouble(const QVariant& value) {
    double number = 0;
    if (value.typeId() == QMetaType::QString) {
        bool ok = false;
        number = value.toString().trimmed().toDouble(&ok);
        if (!ok || !std::isfinite(number)) return std::nullopt;
    } else if (!isVariantNumeric(value, &number)) {
        return std::nullopt;
    }
    return number == 0 ? 0 : number;
}

std::optional<QColor> parseCssHexColor(QStringView raw) {
    const auto text = raw.trimmed();
    if (!text.startsWith(u'#')) return std::nullopt;
    auto hex = text.sliced(1);
    if (hex.size() != 3 && hex.size() != 4 && hex.size() != 6 && hex.size() != 8) return std::nullopt;
    for (QChar ch : hex) {
        if (!QStringView(u"0123456789abcdefABCDEF").contains(ch)) return std::nullopt;
    }
    // CSS places alpha last, Qt places it first.
    QString qtHex = u"#"_s;
    if (hex.size() == 4) {
        for (int i : {3, 0, 1, 2}) qtHex.append(hex[i]).append(hex[i]);
    } else if (hex.size() == 8) {
        qtHex.append(hex.last(2)).append(hex.first(6));
    } else {
        qtHex.append(hex);
    }
    return QColor(qtHex);
}

bool writeSecureJsonAtomic(const QString& path, const QVariantMap& data) {
    return lerp::shell::writeJsonAtomic(path, QJsonDocument(QJsonObject::fromVariantMap(data)),
                                        QJsonDocument::Indented, /*ownerOnly=*/true);
}

QJsonObject readJsonObjectFile(const QString& path, bool* okOut = nullptr) {
    return lerp::shell::readJsonObjectFile(path, okOut);
}

QString normalizeLocaleCode(QString raw) {
    raw = raw.trimmed();
    for (QChar separator : QStringView(u"_.@-")) {
        const auto pos = raw.indexOf(separator);
        if (pos >= 0) raw.truncate(pos);
    }
    return raw.isEmpty() ? u"en"_s : raw.toLower();
}

std::optional<QString> lookupTranslationKey(const QJsonObject& table, const QString& key) {
    if (table.isEmpty() || key.isEmpty()) return std::nullopt;
    const auto direct = table.value(key);
    if (direct.isString()) return direct.toString();
    QJsonValue current(table);
    for (const auto& part : key.split(u'.')) {
        current = current.toObject().value(part);
        if (current.isUndefined()) return std::nullopt;
    }
    if (current.isString()) return current.toString();
    return std::nullopt;
}

int descriptorRank(const PluginDescriptor& desc) noexcept {
    const bool valid = desc.error.isEmpty();
    if (!desc.builtin) return valid ? 3 : 1;
    return valid ? 2 : 0;
}

} // namespace

QString detectSystemLocaleCode() {
    QString raw = qEnvironmentVariable("LC_MESSAGES");
    if (raw.isEmpty()) raw = qEnvironmentVariable("LANG");
    if (raw.isEmpty()) raw = QLocale::system().name();
    return normalizeLocaleCode(raw);
}

QString kindToString(PluginKind kind) {
    const auto it = std::ranges::find(kKinds, kind, &KindMeta::kind);
    return it == kKinds.end() ? QString{} : it->manifestName.toString();
}

std::optional<PluginKind> stringToKind(QStringView raw) {
    const auto it = std::ranges::find(kKinds, raw, &KindMeta::manifestName);
    if (it == kKinds.end()) return std::nullopt;
    return it->kind;
}

QString entryPointKeyForKind(PluginKind kind) {
    const auto it = std::ranges::find(kKinds, kind, &KindMeta::kind);
    return it == kKinds.end() ? QString{} : it->entryKey.toString();
}

bool isKnownCapability(QStringView capability) noexcept {
    static constexpr std::array<QStringView, 15> capabilities = {
        u"exec", u"network", u"files", u"clipboard", u"clipboard-read", u"secrets",
        u"notifications", u"capture", u"audio", u"bluetooth", u"power",
        u"hyprland", u"settings-write", u"ipc", u"keybind",
    };
    return std::ranges::find(capabilities, capability) != capabilities.end();
}

bool isReservedIpcTarget(QStringView target) noexcept {
    if (target.isEmpty()) return false;
    static constexpr std::array<QStringView, 50> kReserved = {
        u"about", u"appearance", u"appstore", u"bar", u"clock",
        u"config", u"controlcenter", u"dock", u"files", u"gaming",
        u"glass", u"hardware", u"live", u"notifications", u"photos",
        u"plugins", u"preview", u"reminders", u"screenshot", u"settings",
        u"spotlight", u"switcher", u"tray", u"wallpapers", u"widgets",
        u"plugin", u"ping", u"metrics", u"quit", u"close",
        u"cc", u"notif", u"osd", u"privacy", u"record",
        u"overview", u"wallpaper", u"popover", u"menu", u"calendar",
        u"volume", u"wifi", u"bluetooth", u"forcequit", u"appchooser",
        u"screenshare", u"confirm", u"portal-screenshot", u"portal-color",
        u"idle",
    };
    for (const QStringView reserved : kReserved) {
        if (target.compare(reserved, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

QString normalizeBarSection(QStringView raw) {
    QString key;
    key.reserve(raw.size());
    for (const QChar ch : raw) {
        if (!ch.isSpace() && ch != u'_') key.append(ch.toLower());
    }
    if (key == u"left" || key == u"right") return key;
    if (key == u"rightbegin" || key == u"right-begin" || key == u"tray") return u"rightBegin"_s;
    if (key.startsWith(u"centre")) key.replace(0, 6, u"center"_s);
    if (key == u"center") return key;
    if (key == u"centerbegin" || key == u"center-begin") return u"centerBegin"_s;
    if (key == u"centerend" || key == u"center-end") return u"centerEnd"_s;
    return {};
}

bool isValidPluginId(QStringView id) noexcept {
    static const QRegularExpression pattern(uR"(\A[a-z0-9]+(?:\.[a-z0-9-]+)+\z)"_s);
    return pattern.matchView(id).hasMatch();
}

bool isValidSemver(QStringView version) noexcept {
    static const QRegularExpression pattern(uR"(\A[0-9]+\.[0-9]+\.[0-9]+\z)"_s);
    return pattern.matchView(version).hasMatch();
}

bool isSafeRelativePath(QStringView path) noexcept {
    if (path.isEmpty() || path.startsWith(u'/') || path.startsWith(u'\\')
        || path.contains(u'\0') || path.contains(u"://")) return false;
    qsizetype start = 0;
    while (start < path.size() && ((path[start] >= u'a' && path[start] <= u'z')
                                   || (path[start] >= u'A' && path[start] <= u'Z'))) ++start;
    if (start > 0 && start < path.size() && path[start] == u':') return false;
    start = 0;
    for (qsizetype i = 0; i < path.size(); ++i) {
        if (path[i] != u'/' && path[i] != u'\\') continue;
        if (path.sliced(start, i - start) == u"..") return false;
        start = i + 1;
    }
    return path.sliced(start) != u"..";
}

namespace {

struct JsonReader {
    QJsonObject json;
    QStringList& errors;
    QString prefix;

    QJsonValue operator[](QStringView key) const { return json.value(key); }

    void error(QStringView key, QStringView message) const {
        errors << prefix + key + u" must be " + message;
    }

    JsonReader object(QStringView key) const {
        const auto v = json.value(key);
        if (!v.isUndefined() && !v.isObject()) error(key, u"an object");
        return {v.toObject(), errors, prefix + key + u'.'};
    }

    void optBool(QStringView key, bool& out) const {
        const auto v = json.value(key);
        if (v.isBool()) out = v.toBool();
        else if (!v.isUndefined()) error(key, u"a boolean");
    }

    void optString(QStringView key, QString& out) const {
        const auto v = json.value(key);
        if (v.isString()) out = v.toString();
        else if (!v.isUndefined()) error(key, u"a string");
    }

    void optNonEmptyString(QStringView key, QString& out) const {
        if (!json.contains(key)) return;
        const auto text = json.value(key).toString();
        if (text.isEmpty()) error(key, u"a non-empty string");
        else out = text;
    }

    void optDouble(QStringView key, double& out) const {
        if (!json.contains(key)) return;
        const double n = json.value(key).toDouble(kNaN);
        if (!std::isfinite(n)) error(key, u"a number");
        else out = n;
    }

    void optInt(QStringView key, int& out, bool positive = false) const {
        if (!json.contains(key)) return;
        const double n = json.value(key).toDouble(kNaN);
        if (!std::isfinite(n)) error(key, u"a number");
        else if (positive && n <= 0) error(key, u"greater than zero");
        else out = static_cast<int>(std::llround(n));
    }

    void optPosInt(QStringView key, int& out) const {
        if (!json.contains(key)) return;
        const double n = json.value(key).toDouble(kNaN);
        if (!std::isfinite(n) || n <= 0) error(key, u"greater than zero");
        else out = static_cast<int>(std::llround(n));
    }

    void optStringArray(QStringView key, const auto& visit, bool nonEmpty = false) const {
        const auto v = json.value(key);
        if (v.isUndefined()) return;
        const auto items = v.toArray();
        if (nonEmpty && items.isEmpty()) error(key, u"a non-empty array");
        else if (!v.isArray()) error(key, u"an array");
        for (qsizetype i = 0; i < items.size(); ++i) visit(items[i].toString(), i);
    }
};

void readIdentity(const JsonReader& r, PluginManifest& m, bool builtin) {
    if (r[u"schemaVersion"].toDouble() != 1) r.errors << u"schemaVersion must be 1"_s;
    const int api = r[u"apiVersion"].toInt();
    if (api <= 0) r.error(u"apiVersion", u"a positive integer");
    else if (api > kHostApiVersion)
        r.errors << u"apiVersion %1 is newer than the supported plugin API %2"_s.arg(api).arg(kHostApiVersion);
    else m.apiVersion = api;

    m.id = r[u"id"].toString();
    if (!isValidPluginId(m.id)) r.errors << u"id must match ^[a-z0-9]+(\\.[a-z0-9-]+)+$"_s;
    else if (!builtin && m.id.startsWith(u"lerp.")) r.errors << u"id %1 uses a reserved prefix"_s.arg(m.id);
    const auto name = r[u"name"].toString();
    if (name.trimmed().isEmpty()) r.error(u"name", u"a non-empty string");
    else m.name = name;

    const auto version = r[u"version"].toString();
    if (isValidSemver(version)) m.version = version;
    else r.errors << u"version must match MAJOR.MINOR.PATCH"_s;
    m.description = r[u"description"].toString();
    m.author = r[u"author"].toString();
    m.license = r[u"license"].toString();
    if (const auto v = r[u"minLerpVersion"]; !v.isUndefined()) {
        if (isValidSemver(v.toString())) m.minLerpVersion = v.toString();
        else r.errors << u"minLerpVersion must match MAJOR.MINOR.PATCH"_s;
    }
    if (const auto v = r[u"homepage"]; !v.isUndefined()) {
        static const QRegularExpression url(uR"(^https?://\S+$)"_s);
        if (url.match(v.toString()).hasMatch()) m.homepage = v.toString();
        else r.error(u"homepage", u"an http(s) URL");
    }
    m.clonedFrom = r[u"clonedFrom"].toString();
    m.cloneRestoresSource = r[u"cloneRestoresSource"].toBool();
    m.hasDefaultEnabled = r[u"defaultEnabled"].isBool();
    m.defaultEnabled = r[u"defaultEnabled"].toBool(true);
    r.optBool(u"keepLoaded", m.keepLoaded);
    r.optBool(u"required", m.required);
    if (!builtin && m.required) r.errors << u"required is only allowed for built-in plugins"_s;
}

void readEntryPoints(const JsonReader& r, PluginManifest& m) {
    const auto kinds = r[u"kinds"].toArray();
    if (kinds.isEmpty()) r.error(u"kinds", u"a non-empty array");
    for (const auto& item : kinds) {
        const auto name = item.toString();
        const auto kind = stringToKind(name);
        if (!item.isString()) r.errors << u"unknown kind: non-string entry"_s;
        else if (name == u"bar") r.errors << u"kind \"bar\" is reserved"_s;
        else if (!kind) r.errors << u"unknown kind: %1"_s.arg(name);
        else if (m.hasKind(*kind)) r.errors << u"duplicate kind: %1"_s.arg(name);
        else m.kinds << *kind;
    }

    if (const auto lib = r[u"library"]; !lib.isUndefined()) {
        if (isSafeRelativePath(lib.toString())) m.libraryPath = lib.toString();
        else r.error(u"library", u"a safe relative path");
    }
    const auto entries = r[u"entryPoints"];
    if (entries.isUndefined() && !m.libraryPath.isEmpty()) return;
    if (!entries.isObject()) return r.error(u"entryPoints", u"an object");
    const auto paths = entries.toObject();
    QString detected;
    for (auto it = paths.begin(); it != paths.end(); ++it) {
        const auto path = it.value().toString();
        if (!isSafeRelativePath(path)) {
            r.errors << u"entryPoints.%1 must be a safe relative path"_s.arg(it.key());
            continue;
        }
        m.entryPoints.insert(it.key(), path);
        if (it.key() == u"library") {
            if (m.libraryPath.isEmpty()) m.libraryPath = path;
        } else if (detected.isEmpty() && path.endsWith(u".so")) {
            detected = path;
        }
    }
    if (!m.libraryPath.isEmpty()) return;
    for (auto kind : std::as_const(m.kinds)) {
        const auto key = entryPointKeyForKind(kind);
        if (!paths.contains(key))
            r.errors << u"missing entryPoints.%1 for kind %2"_s.arg(key, kindToString(kind));
    }
    m.libraryPath = detected;
}

void readRequirements(const JsonReader& r, PluginManifest& m) {
    r.optStringArray(u"capabilities", [&](const QString& cap, qsizetype) {
        if (!isKnownCapability(cap))
            r.errors << u"unknown capability: %1"_s.arg(cap.isNull() ? u"<non-string>"_s : cap);
        else if (!m.capabilities.contains(cap)) m.capabilities << cap;
    });
    QStringList modes;
    r.optStringArray(u"sessionModes", [&](const QString& mode, qsizetype) {
        if (!isValidSessionMode(mode))
            r.errors << u"unknown sessionMode: %1"_s.arg(mode.isNull() ? u"<non-string>"_s : mode);
        else if (!modes.contains(mode)) modes << mode;
    }, true);
    if (!modes.isEmpty()) m.sessionModes = std::move(modes);

    const auto check = r[u"startupCheck"];
    if (check.isString()) {
        if (isSafeRelativePath(check.toString())) m.startupCheckScript = check.toString();
        else r.error(u"startupCheck", u"a safe relative path");
    } else if (check.isObject()) {
        r.object(u"startupCheck").optStringArray(u"binaries", [&](const QString& bin, qsizetype i) {
            if (bin.trimmed().isEmpty())
                r.errors << u"startupCheck.binaries[%1] must be a non-empty string"_s.arg(i);
            else m.requiredBinaries << bin.trimmed();
        });
    } else if (!check.isUndefined()) {
        r.error(u"startupCheck", u"a relative path or an object");
    }
}

void readMetadata(const JsonReader& r, PluginManifest& m) {
    const auto bar = r.object(u"barWidget");
    bar.optNonEmptyString(u"displayName", m.barWidget.displayName);
    bar.optString(u"category", m.barWidget.category);
    bar.optBool(u"allowMultiple", m.barWidget.allowMultiple);
    if (const auto v = bar[u"defaultSection"]; !v.isUndefined()) {
        const auto section = normalizeBarSection(v.toString());
        if (section.isEmpty())
            bar.error(u"defaultSection", u"one of left, centerBegin, center, centerEnd, rightBegin, right");
        else m.barWidget.defaultSection = section;
    }
    bar.optInt(u"defaultIndex", m.barWidget.defaultIndex);

    const auto panel = r.object(u"panel");
    panel.optPosInt(u"width", m.panel.width);
    panel.optPosInt(u"height", m.panel.height);
    if (m.hasKind(PluginKind::BarWidget)) m.panel.style = u"popover"_s;
    const auto style = panel[u"style"].toString();
    if (style == u"popover" || style == u"window") {
        m.panel.style = style;
    } else {
        if (panel.json.contains(u"style")) panel.error(u"style", u"popover or window");
        bool popover = false;
        panel.optBool(u"popover", popover);
        if (popover) m.panel.style = u"popover"_s;
    }

    const auto desktop = r.object(u"desktopWidget");
    auto& widget = m.desktopWidget;
    desktop.optInt(u"x", widget.x);
    desktop.optInt(u"y", widget.y);
    desktop.optInt(u"width", widget.width, true);
    desktop.optInt(u"height", widget.height, true);
    desktop.optInt(u"minWidth", widget.minWidth, true);
    desktop.optInt(u"minHeight", widget.minHeight, true);
    desktop.optBool(u"resizable", widget.resizable);
    desktop.optBool(u"draggable", widget.draggable);
    desktop.optStringArray(u"sizes", [&](const QString& size, qsizetype i) {
        if (isValidDesktopSize(size)) widget.sizes << size;
        else r.errors << u"desktopWidget.sizes[%1] must be one of 1x1, 2x1, 2x2"_s.arg(i);
    });

    const auto tile = r.object(u"controlTile");
    tile.optNonEmptyString(u"title", m.controlTile.title);
    tile.optString(u"category", m.controlTile.category);
    if (const auto size = tile[u"size"]; !size.isUndefined()) {
        if (isValidControlTileSize(size.toString())) m.controlTile.size = size.toString();
        else tile.error(u"size", u"one of 1x1, 2x1, 2x2, 4x1, 1x2");
    }
    tile.optBool(u"defaultVisible", m.controlTile.defaultVisible);

    const auto search = r.object(u"searchProvider");
    search.optString(u"prefix", m.searchProvider.prefix);
    if (const auto chars = search[u"minChars"]; !chars.isUndefined()) {
        if (chars.toInt(-1) < 0) search.error(u"minChars", u"a non-negative integer");
        else m.searchProvider.minChars = chars.toInt();
    }
    search.optDouble(u"priority", m.searchProvider.priority);
}

void readSettings(const JsonReader& r, PluginManifest& m) {
    const auto settings = r.object(u"settings");
    if (!r[u"settings"].isObject()) return;
    m.settingDefaults = settings[u"defaults"].toObject().toVariantMap();
    const auto schema = settings[u"schema"];
    if (!schema.isArray()) return settings.error(u"schema", u"an array");
    const auto fields = schema.toArray();
    QSet<QString> seen;
    for (qsizetype i = 0; i < fields.size(); ++i) {
        const auto where = u"settings.schema[%1]"_s.arg(i);
        if (!fields[i].isObject()) {
            r.errors << where + u" must be an object";
            continue;
        }
        const JsonReader field{fields[i].toObject(), r.errors, where + u'.'};
        SettingFieldSpec spec;
        spec.key = field[u"key"].toString();
        const bool unique = !spec.key.isEmpty() && !seen.contains(spec.key);
        if (spec.key.isEmpty()) field.error(u"key", u"a non-empty string");
        else if (!unique) r.errors << u"settings.schema has duplicate key: %1"_s.arg(spec.key);
        else seen.insert(spec.key);

        spec.type = field[u"type"].toString();
        if (!isValidSettingType(spec.type)) {
            field.error(u"type", u"one of bool, enum, int, real, color, string");
            continue;
        }
        if (spec.type == u"enum") {
            const auto values = field[u"values"].toArray();
            if (values.isEmpty()) field.error(u"values", u"a non-empty array");
            for (const auto& v : values) spec.values << v.toVariant().toString();
            const auto def = m.settingDefaults.constFind(spec.key);
            if (unique && !values.isEmpty() && def != m.settingDefaults.cend()
                && !spec.values.contains(def.value().toString()))
                r.errors << where + u" default is not one of its enum values";
        } else if (spec.type == u"int" || spec.type == u"real") {
            const double min = field[u"min"].toDouble(kNaN);
            const double max = field[u"max"].toDouble(kNaN);
            if (std::isfinite(min) && std::isfinite(max) && min < max) {
                spec.min = min;
                spec.max = max;
                spec.hasMin = spec.hasMax = true;
            } else {
                r.errors << where + u" needs numeric min and max with min < max";
            }
            const double step = field[u"step"].toDouble();
            if (std::isfinite(step) && step > 0) spec.step = step;
        }
        spec.label = field[u"label"].toString();
        spec.description = field[u"description"].toString();
        spec.placeholder = field[u"placeholder"].toString();
        field.optBool(u"secret", spec.secret);
        if (const auto v = field[u"visibleWhen"]; !v.isUndefined()) {
            const auto condition = v.toObject();
            spec.visibleWhenKey = condition.value(u"key").toString();
            if (spec.visibleWhenKey.isEmpty()) field.error(u"visibleWhen", u"an object with a non-empty key");
            else spec.visibleWhenEquals = condition.value(u"equals").toVariant();
        }
        m.settingSchema << std::move(spec);
    }
}

} // namespace

ManifestValidationResult validateManifest(const QJsonObject& json, bool builtin, const QString&) {
    ManifestValidationResult result;
    auto& m = result.manifest;
    m.rawJson = json;
    QStringList errors;
    const JsonReader root{json, errors, {}};
    readIdentity(root, m, builtin);
    readEntryPoints(root, m);
    readRequirements(root, m);
    readMetadata(root, m);
    readSettings(root, m);
    result.ok = errors.isEmpty();
    if (!result.ok) {
        result.error = errors.join(u"; "_s);
        result.runtime = PluginRuntime::Invalid;
    } else if (builtin) {
        result.runtime = PluginRuntime::Builtin;
    } else if (m.libraryPath.isEmpty()) {
        result.ok = false;
        result.error = u"missing native library (.so)"_s;
        result.runtime = PluginRuntime::Invalid;
    } else {
        result.runtime = PluginRuntime::NativeSo;
    }
    return result;
}

SettingCoercionResult coerceSettingValue(const SettingFieldSpec& spec, const QVariant& raw) {
    auto fail = [](QString error) { return SettingCoercionResult{false, {}, std::move(error)}; };
    auto accept = [](QVariant value) { return SettingCoercionResult{true, std::move(value), {}}; };
    if (spec.type == u"bool") {
        if (raw.typeId() == QMetaType::Bool) return accept(raw.toBool());
        if (raw.typeId() == QMetaType::QString) {
            const auto text = raw.toString().trimmed().toLower();
            if (text == u"true" || text == u"1") return accept(true);
            if (text == u"false" || text == u"0") return accept(false);
        }
        double num = 0;
        if (isVariantNumeric(raw, &num) && (num == 0 || num == 1)) return accept(num == 1);
        return fail(u"expected boolean value"_s);
    }
    if (spec.type == u"enum") {
        if (raw.isNull()) return fail(u"enum value must not be null"_s);
        const auto text = raw.toString();
        if (!spec.values.contains(text)) return fail(u"value \"%1\" is not one of the allowed enum values"_s.arg(text));
        return accept(text);
    }
    if (spec.type == u"int" || spec.type == u"real") {
        const bool integer = spec.type == u"int";
        const auto parsed = parseFiniteDouble(raw);
        if (!parsed) {
            if (integer) return fail(u"expected integer value"_s);
            if (raw.isNull() || raw.typeId() == QMetaType::Bool
                || (raw.typeId() == QMetaType::QString && raw.toString().trimmed().isEmpty()))
                return fail(u"expected numeric value"_s);
            return fail(u"expected finite number"_s);
        }
        const double num = *parsed;
        if (integer && (std::floor(num) != num || num < std::numeric_limits<int>::min()
                        || num > std::numeric_limits<int>::max()))
            return fail(u"expected whole integer value"_s);
        if (spec.hasMin && num < spec.min) return fail(u"value %1 is below minimum %2"_s.arg(num).arg(spec.min));
        if (spec.hasMax && num > spec.max) return fail(u"value %1 exceeds maximum %2"_s.arg(num).arg(spec.max));
        return integer ? accept(static_cast<int>(num)) : accept(num);
    }
    if (spec.type == u"color") {
        if (raw.typeId() == QMetaType::QColor) {
            const auto c = raw.value<QColor>();
            if (!c.isValid()) return fail(u"invalid color value"_s);
            return accept(c.name(c.alpha() < 255 ? QColor::HexArgb : QColor::HexRgb));
        }
        if (raw.typeId() != QMetaType::QString) return fail(u"expected color string"_s);
        const auto text = raw.toString().trimmed();
        if (text.isEmpty()) return fail(u"invalid color value"_s);
        if (parseCssHexColor(text) || QColor(text).isValid()) return accept(text);
        return fail(u"invalid color value: %1"_s.arg(text));
    }
    if (spec.type == u"string") {
        if (raw.typeId() != QMetaType::QString && raw.isNull()) return fail(u"expected string value"_s);
        return accept(raw.toString());
    }
    return fail(u"unknown setting type: %1"_s.arg(spec.type));
}

ThemeTokenPatch normalizeThemeTokens(const QVariantMap& raw) {
    ThemeTokenPatch patch;
    const auto accent = raw.value(u"accent"_s);
    if (accent.typeId() == QMetaType::QColor && accent.value<QColor>().isValid())
        patch.accent = accent.value<QColor>();
    else if (accent.typeId() == QMetaType::QString)
        patch.accent = parseCssHexColor(accent.toString());

    auto flag = [&](const QString& key) -> std::optional<bool> {
        const auto value = raw.value(key);
        if (value.typeId() == QMetaType::Bool) return value.toBool();
        return std::nullopt;
    };
    patch.dark = flag(u"dark"_s);
    patch.reduceMotion = flag(u"reduceMotion"_s);
    patch.reduceTransparency = flag(u"reduceTransparency"_s);
    const auto family = raw.value(u"fontFamily"_s);
    if (family.typeId() == QMetaType::QString && !family.toString().isEmpty()) patch.fontFamily = family.toString();

    auto numericMap = [&](const QString& name, const QStringList& keys) {
        const auto value = raw.value(name);
        QVariantMap result;
        if (value.typeId() != QMetaType::QVariantMap) return result;
        const auto src = value.toMap();
        for (const auto& key : keys) {
            double n = 0;
            if (isVariantNumeric(src.value(key), &n) && n >= 0) result.insert(key, n);
        }
        return result;
    };
    patch.space = numericMap(u"space"_s, {u"xs"_s, u"sm"_s, u"md"_s, u"lg"_s, u"xl"_s, u"xxl"_s});
    patch.radius = numericMap(u"radius"_s, {u"sm"_s, u"md"_s, u"lg"_s, u"xl"_s, u"pill"_s});
    patch.type = numericMap(u"type"_s, {u"caption"_s, u"small"_s, u"footnote"_s, u"body"_s,
                                       u"nav"_s, u"title"_s, u"large"_s});
    patch.motion = numericMap(u"motion"_s, {u"fast"_s, u"base"_s, u"slow"_s});
    const auto motion = raw.value(u"motion"_s);
    if (motion.typeId() == QMetaType::QVariantMap) {
        for (const auto& key : {u"easeOut"_s, u"easeInOut"_s}) {
            const auto v = motion.toMap().value(key);
            if (v.typeId() == QMetaType::QString && !v.toString().isEmpty()) patch.motion.insert(key, v);
        }
    }
    patch.valid = patch.hasAnyToken();
    return patch;
}

PluginSettingsStore::PluginSettingsStore(QString pluginId,
                                         QString configRoot,
                                         QVector<SettingFieldSpec> schema,
                                         QVariantMap defaults,
                                         QObject* parent)
    : QObject(parent)
    , m_pluginId(std::move(pluginId))
    , m_configRoot(std::move(configRoot))
    , m_schema(std::move(schema))
    , m_defaults(std::move(defaults)) {
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(kSettingsSaveDebounceMs);
    connect(&m_saveTimer, &QTimer::timeout, this, &PluginSettingsStore::saveToDisk);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this](const QString&) {
        if (!m_loaded) return;
        const QVariantMap before = allValues();
        loadFromDisk();
        watchFile();
        const QVariantMap after = allValues();

        QSet<QString> keys;
        for (auto it = before.constBegin(); it != before.constEnd(); ++it) keys.insert(it.key());
        for (auto it = after.constBegin(); it != after.constEnd(); ++it) keys.insert(it.key());
        for (const QString& key : keys) {
            if (before.value(key) != after.value(key)) {
                emit changed(key);
            }
        }
    });
}

PluginSettingsStore::~PluginSettingsStore() {
    flushNow();
}

QString PluginSettingsStore::filePath() const {
    if (m_configRoot.isEmpty() || !isValidPluginId(m_pluginId)) return {};
    return QDir(m_configRoot).filePath(m_pluginId + u"/config.json"_s);
}

QVariant PluginSettingsStore::value(const QString& key) const {
    ensureLoaded();
    return m_overrides.value(key, m_defaults.value(key));
}

QVariantMap PluginSettingsStore::allValues() const {
    ensureLoaded();
    QVariantMap merged = m_defaults;
    merged.insert(m_overrides);
    return merged;
}

namespace {

void validateOverrides(QVariantMap& values, const QVector<SettingFieldSpec>& schema) {
    for (const auto& spec : schema) {
        auto it = values.find(spec.key);
        if (it == values.end()) continue;
        const auto coerced = coerceSettingValue(spec, it.value());
        if (coerced.ok) it.value() = coerced.value;
        else values.erase(it);
    }
}

} // namespace

void PluginSettingsStore::updateSchema(QVector<SettingFieldSpec> schema, QVariantMap defaults) {
    m_schema = std::move(schema);
    m_defaults = std::move(defaults);
    if (!m_loaded) return;
    validateOverrides(m_overrides, m_schema);
    validateOverrides(m_pendingWrites, m_schema);
}

bool PluginSettingsStore::setValue(const QString& key, const QVariant& rawValue, QString* errorOut) {
    if (key.isEmpty()) {
        if (errorOut) *errorOut = u"setting key must not be empty"_s;
        return false;
    }

    ensureLoaded();
    if (!m_resetPending && m_diskState == DiskState::Corrupt) {
        if (errorOut) *errorOut = m_diskError;
        return false;
    }

    const auto spec = std::ranges::find(std::as_const(m_schema), key, &SettingFieldSpec::key);
    if (spec != m_schema.cend() && spec->secret) {
        if (errorOut) *errorOut = u"secret setting must be stored via Secret Service (ctx()->setSecret), not config.json"_s;
        return false;
    }
    const auto result = spec == m_schema.cend() ? SettingCoercionResult{true, rawValue, {}}
                                               : coerceSettingValue(*spec, rawValue);
    if (!result.ok) {
        if (errorOut) *errorOut = result.error;
        return false;
    }
    m_overrides.insert(key, result.value);
    m_pendingWrites.insert(key, result.value);
    scheduleSave();
    emit changed(key);
    return true;
}

void PluginSettingsStore::reset() {
    ensureLoaded();
    const QStringList clearedKeys = m_overrides.keys();
    m_resetPending = true;
    m_overrides.clear();
    m_pendingWrites.clear();
    scheduleSave();
    for (const QString& key : clearedKeys) {
        emit changed(key);
    }
}

void PluginSettingsStore::flushNow() {
    if (m_resetPending || !m_pendingWrites.isEmpty()) saveToDisk();
}

void PluginSettingsStore::ensureLoaded() const {
    if (m_loaded) return;
    m_loaded = true;
    loadFromDisk();
    watchFile();
}

void PluginSettingsStore::loadFromDisk() const {
    const auto path = filePath();
    if (m_resetPending || path.isEmpty()) return;
    if (!QFileInfo::exists(path)) {
        m_diskState = DiskState::Missing;
        m_diskError.clear();
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        m_diskState = DiskState::Corrupt;
        m_diskError = u"failed to read %1: %2"_s.arg(path, file.errorString());
        return;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        m_diskState = DiskState::Corrupt;
        m_diskError = u"malformed JSON in %1: %2"_s.arg(path, parseError.errorString());
        return;
    }
    if (!doc.isObject()) {
        m_diskState = DiskState::Corrupt;
        m_diskError = u"invalid JSON in %1: root value must be an object"_s.arg(path);
        return;
    }
    m_diskState = DiskState::Valid;
    m_diskError.clear();
    auto values = doc.object().toVariantMap();
    validateOverrides(values, m_schema);
    values.insert(m_pendingWrites);
    m_overrides = std::move(values);
}

void PluginSettingsStore::scheduleSave() {
    m_saveTimer.start();
}

void PluginSettingsStore::saveToDisk() {
    m_saveTimer.stop();
    if (!m_resetPending && m_diskState == DiskState::Corrupt) return;
    if (!writeSecureJsonAtomic(filePath(), m_overrides)) return;
    m_resetPending = false;
    m_diskState = DiskState::Valid;
    m_diskError.clear();
    m_pendingWrites.clear();
    watchFile();
}

void PluginSettingsStore::watchFile() const {
    const auto path = filePath();
    if (!path.isEmpty() && QFileInfo::exists(path) && !m_watcher.files().contains(path))
        m_watcher.addPath(path);
}

PluginStateStore::PluginStateStore(QString pluginId, QString stateRoot, QObject* parent)
    : QObject(parent)
    , m_pluginId(std::move(pluginId))
    , m_stateRoot(std::move(stateRoot)) {
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(kStateSaveDebounceMs);
    connect(&m_saveTimer, &QTimer::timeout, this, &PluginStateStore::saveToDisk);
}

PluginStateStore::~PluginStateStore() {
    flushNow();
}

QString PluginStateStore::filePath() const {
    if (m_stateRoot.isEmpty() || !isValidPluginId(m_pluginId)) return {};
    return QDir(m_stateRoot).filePath(m_pluginId + u"/state.json"_s);
}

QVariant PluginStateStore::value(const QString& key, const QVariant& fallback) const {
    ensureLoaded();
    return m_data.value(key, fallback);
}

void PluginStateStore::setValue(const QString& key, const QVariant& val) {
    if (key.isEmpty()) return;
    ensureLoaded();
    m_data.insert(key, val);
    m_saveTimer.start();
}

void PluginStateStore::clear() {
    ensureLoaded();
    m_data.clear();
    m_saveTimer.start();
}

void PluginStateStore::flushNow() {
    if (m_saveTimer.isActive()) saveToDisk();
}

void PluginStateStore::ensureLoaded() const {
    if (m_loaded) return;
    m_loaded = true;
    const auto path = filePath();
    if (!path.isEmpty()) m_data = readJsonObjectFile(path).toVariantMap();
}

void PluginStateStore::saveToDisk() {
    m_saveTimer.stop();
    writeSecureJsonAtomic(filePath(), m_data);
}

void PluginTranslations::configure(QString pluginDir, QString localeCode) {
    m_pluginDir = std::move(pluginDir);
    m_localeCode = normalizeLocaleCode(localeCode);
    m_loaded = false;
    m_fallbackCatalog = {};
    m_localeCatalog = {};
}

void PluginTranslations::ensureLoaded() const {
    if (m_loaded) return;
    m_loaded = true;
    if (m_pluginDir.isEmpty()) return;

    const QDir dir(m_pluginDir);
    m_fallbackCatalog = readJsonObjectFile(dir.filePath(u"translations/en.json"_s));
    if (!m_localeCode.isEmpty() && m_localeCode != u"en") {
        m_localeCatalog = readJsonObjectFile(
            dir.filePath(u"translations/%1.json"_s.arg(m_localeCode)));
    }
}

QString PluginTranslations::translate(const QString& key, const QVariantMap& vars) const {
    if (key.isEmpty()) return {};
    ensureLoaded();

    auto text = lookupTranslationKey(m_localeCatalog, key);
    if (!text) text = lookupTranslationKey(m_fallbackCatalog, key);
    auto out = text.value_or(key);
    for (auto it = vars.constBegin(); it != vars.constEnd(); ++it) {
        out.replace(u"{%1}"_s.arg(it.key()), it.value().toString());
    }
    return out;
}

PluginRegistry::PluginRegistry(QObject* parent)
    : QObject(parent)
    , m_safeMode(qEnvironmentVariable("LERP_PLUGINS_SAFE_MODE") == u"1") {}

PluginRegistry::~PluginRegistry() {
    flushAllStores();
}

void PluginRegistry::setPaths(QString userPluginRoot, QString stateRoot) {
    m_userPluginRoot = std::move(userPluginRoot);
    m_stateRoot = std::move(stateRoot);
}

void PluginRegistry::setSafeMode(bool safeMode) {
    if (m_safeMode == safeMode) return;
    m_safeMode = safeMode;
    requestRebuild();
}

void PluginRegistry::setSessionMode(QString mode) {
    if (mode.isEmpty()) mode = u"user"_s;
    if (m_sessionMode == mode) return;
    m_sessionMode = std::move(mode);
    requestRebuild();
}

void PluginRegistry::beginUpdate() {
    ++m_updateDepth;
}

void PluginRegistry::endUpdate() {
    if (m_updateDepth == 0) return;
    if (--m_updateDepth == 0 && m_rebuildPending) requestRebuild();
}

void PluginRegistry::requestRebuild() {
    m_rebuildPending = m_updateDepth > 0;
    if (m_rebuildPending) return;
    rebuildDescriptors();
    emit registryChanged();
}

void PluginRegistry::registerBuiltinManifest(const PluginManifest& manifest) {
    if (manifest.id.isEmpty()) return;
    const auto it = std::ranges::find(m_builtins, manifest.id, &PluginManifest::id);
    if (it == m_builtins.end()) m_builtins << manifest;
    else *it = manifest;
    requestRebuild();
}

void PluginRegistry::setPolicyState(const QStringList& enabledIds,
                                    const QStringList& disabledIds,
                                    const QStringList& trustedClones,
                                    const QVector<BarPlacement>& placements) {
    m_enabledIds = enabledIds;
    m_disabledIds = disabledIds;
    m_trustedClones = trustedClones;
    m_placements = placements;
    requestRebuild();
}

void PluginRegistry::setEnabledLists(const QStringList& enabledIds, const QStringList& disabledIds) {
    m_enabledIds = enabledIds;
    m_disabledIds = disabledIds;
    requestRebuild();
}

void PluginRegistry::setPlacements(const QVector<BarPlacement>& placements) {
    m_placements = placements;
    requestRebuild();
}

void PluginRegistry::ingestScannedRows(const QVariantList& rows) {
    m_parsedRows.clear();
    m_parsedRows.reserve(rows.size());
    for (const auto& raw : rows) {
        QVariantMap row;
        if (raw.typeId() == QMetaType::QString)
            row = QJsonDocument::fromJson(raw.toString().toUtf8()).object().toVariantMap();
        else if (raw.typeId() == QMetaType::QJsonObject) row = raw.toJsonObject().toVariantMap();
        else row = raw.toMap();
        ParsedScanRow parsed;
        parsed.dir = row.value(u"dir"_s).toString();
        if (parsed.dir.isEmpty()) continue;
        parsed.id = parsed.dir;
        parsed.builtin = row.value(u"builtin"_s).toBool();
        const auto error = row.value(u"error"_s).toString();
        const auto manifest = QJsonValue::fromVariant(row.value(u"manifest"_s));
        if (!error.isEmpty()) {
            parsed.error = u"manifest: "_s + error;
        } else if (!manifest.isObject()) {
            parsed.error = u"manifest must be an object"_s;
        } else {
            auto result = validateManifest(manifest.toObject(), parsed.builtin, parsed.dir);
            parsed.manifest = std::move(result.manifest);
            if (!parsed.manifest.id.isEmpty()) parsed.id = parsed.manifest.id;
            parsed.runtime = result.runtime;
            parsed.error = std::move(result.error);
        }
        m_parsedRows << std::move(parsed);
    }
    requestRebuild();
}

const PluginDescriptor* PluginRegistry::find(QStringView id) const noexcept {
    const auto it = m_descriptorIndex.find(QString::fromRawData(id.data(), id.size()));
    return it == m_descriptorIndex.end() ? nullptr : &m_descriptors.at(it->second);
}

QVector<const PluginDescriptor*> PluginRegistry::enabledForKind(PluginKind kind) const {
    QVector<const PluginDescriptor*> result;
    for (const PluginDescriptor& desc : m_descriptors) {
        if (desc.enabled && desc.manifest.hasKind(kind)) result << &desc;
    }
    return result;
}

QVector<BarPlacement> PluginRegistry::effectivePlacements() const {
    QVector<BarPlacement> result;
    for (const auto& p : m_cachedPlacements) {
        if (const auto* desc = find(p.id); desc && desc->enabled) result << p;
    }
    return result;
}

QVector<const PluginDescriptor*> PluginRegistry::barWidgetsFor(QStringView section, bool includeErrored) const {
    const auto wanted = normalizeBarSection(section);
    QVector<const PluginDescriptor*> result;
    for (const auto& p : m_cachedPlacements) {
        if (p.section != wanted) continue;
        const auto* desc = find(p.id);
        if (desc && (desc->enabled || includeErrored)) result << desc;
    }
    return result;
}

QString PluginRegistry::activeThemePluginId(QStringView configuredThemeId) const {
    if (configuredThemeId.isEmpty()) return {};

    const QVector<const PluginDescriptor*> themes = enabledForKind(PluginKind::Theme);
    for (const PluginDescriptor* desc : themes) {
        if (desc->id == configuredThemeId) return desc->id;
    }
    if (!themes.isEmpty()) return themes.first()->id;
    return {};
}

bool PluginRegistry::recordError(const QString& pluginId,
                                 const QString& detail,
                                 bool isLoadError,
                                 qint64 nowMs) {
    if (pluginId.isEmpty()) return false;

    if (nowMs < 0) {
        using namespace std::chrono;
        nowMs = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }
    auto& tracker = m_errorTrackers[pluginId];
    const auto msg = detail.isEmpty() ? u"plugin error"_s : detail;
    tracker.history << msg;
    if (tracker.history.size() > kMaxErrorHistory) tracker.history.removeFirst();

    auto& times = tracker.timestampsMs;
    times.removeIf([nowMs](qint64 ts) { return nowMs - ts > kCircuitBreakerWindowMs; });
    times << nowMs;
    if (times.size() > kCircuitBreakerThreshold) times.removeFirst();
    const auto slot = m_descriptorIndex.find(pluginId);
    const bool builtin = slot != m_descriptorIndex.end() && m_descriptors.at(slot->second).builtin;
    if (!tracker.unhealthy && !builtin && times.size() >= kCircuitBreakerThreshold) {
        tracker.unhealthy = true;
        tracker.isLoadError = isLoadError;
        tracker.runtimeError = u"unhealthy: "_s + msg;
        const auto id = pluginId;
        const auto reason = tracker.runtimeError;
        requestRebuild();
        emit pluginTrippedUnhealthy(id, reason);
        return true;
    }
    if (isLoadError && tracker.runtimeError.isEmpty()) {
        tracker.isLoadError = true;
        tracker.runtimeError = u"load: "_s + msg;
        requestRebuild();
    } else if (slot != m_descriptorIndex.end()) {
        m_descriptors[slot->second].errorHistory = tracker.history;
    }
    return false;
}

void PluginRegistry::clearErrorsAndBumpRevision(const QString& pluginId) {
    if (pluginId.isEmpty()) return;
    auto& tracker = m_errorTrackers[pluginId];
    const int revision = tracker.revision;
    tracker = {};
    tracker.revision = revision + 1;
    requestRebuild();
}

void PluginRegistry::clearLoadErrors() {
    bool changed = false;
    for (auto& [id, tracker] : m_errorTrackers) {
        if (!tracker.isLoadError) continue;
        const int revision = tracker.revision;
        tracker = {};
        tracker.revision = revision;
        changed = true;
    }
    if (changed) requestRebuild();
}

PluginSettingsStore* PluginRegistry::settingsStore(const QString& pluginId) {
    if (!isValidPluginId(pluginId)) return nullptr;
    auto& store = m_settingsStores[pluginId];
    if (!store) {
        const auto* desc = find(pluginId);
        store = std::make_unique<PluginSettingsStore>(
            pluginId, m_userPluginRoot, desc ? desc->manifest.settingSchema : QVector<SettingFieldSpec>{},
            desc ? desc->manifest.settingDefaults : QVariantMap{}, this);
        connect(store.get(), &PluginSettingsStore::changed, this, [this, pluginId](const QString& key) {
            emit pluginSettingChanged(pluginId, key);
        });
    }
    return store.get();
}

PluginStateStore* PluginRegistry::stateStore(const QString& pluginId) {
    if (!isValidPluginId(pluginId)) return nullptr;
    auto& store = m_stateStores[pluginId];
    if (!store) store = std::make_unique<PluginStateStore>(pluginId, m_stateRoot, this);
    return store.get();
}

PluginTranslations* PluginRegistry::translations(const QString& pluginId) {
    if (pluginId.isEmpty()) return nullptr;
    auto& catalog = m_translations[pluginId];
    if (!catalog) {
        catalog = std::make_unique<PluginTranslations>();
        const auto* desc = find(pluginId);
        catalog->configure(desc ? desc->dir : QString{}, detectSystemLocaleCode());
    }
    return catalog.get();
}

void PluginRegistry::flushAllStores() {
    for (auto& [id, store] : m_settingsStores) store->flushNow();
    for (auto& [id, store] : m_stateStores) store->flushNow();
}

QVariant PluginRegistry::getShared(const QString& pluginId, const QString& key, const QVariant& fallback) const {
    const auto it = m_sharedData.find(pluginId);
    return it == m_sharedData.end() ? fallback : it->second.value(key, fallback);
}

void PluginRegistry::setShared(const QString& pluginId, const QString& key, const QVariant& value) {
    if (pluginId.isEmpty() || key.isEmpty()) return;
    m_sharedData[pluginId].insert(key, value);
}

void PluginRegistry::clearShared(const QString& pluginId) {
    if (pluginId.isEmpty()) return;
    m_sharedData.erase(pluginId);
}

void PluginRegistry::rebuildDescriptors() {
    m_descriptors.clear();
    m_descriptorIndex.clear();
    m_descriptors.reserve(m_builtins.size() + m_parsedRows.size());
    auto add = [this](PluginDescriptor desc) {
        const auto [it, inserted] = m_descriptorIndex.try_emplace(desc.id, m_descriptors.size());
        if (inserted) m_descriptors << std::move(desc);
        else if (descriptorRank(desc) > descriptorRank(m_descriptors[it->second]))
            m_descriptors[it->second] = std::move(desc);
    };
    for (const auto& m : std::as_const(m_builtins)) {
        PluginDescriptor desc;
        desc.id = m.id;
        desc.dir = u"builtin://"_s + m.id;
        desc.builtin = true;
        desc.runtime = PluginRuntime::Builtin;
        desc.manifest = m;
        add(std::move(desc));
    }
    for (const auto& row : std::as_const(m_parsedRows)) {
        PluginDescriptor desc;
        desc.id = row.id;
        desc.dir = row.dir;
        desc.builtin = row.builtin;
        desc.runtime = row.runtime;
        desc.manifest = row.manifest;
        desc.error = row.error;
        add(std::move(desc));
    }

    QHash<QString, BarPlacement> overrides;
    for (const auto& p : std::as_const(m_placements)) {
        if (p.id.isEmpty() || overrides.contains(p.id)) continue;
        const auto section = normalizeBarSection(p.section);
        if (!section.isEmpty()) overrides.insert(p.id, {p.id, section, p.index});
    }
    m_cachedPlacements.clear();
    for (auto& desc : m_descriptors) {
        desc.trusted = resolveTrust(desc);
        const bool allowed = isEnabledByPolicy(desc);
        if (const auto it = m_errorTrackers.find(desc.id); it != m_errorTrackers.end()) {
            const auto& tracker = it->second;
            desc.errorHistory = tracker.history;
            desc.unhealthy = tracker.unhealthy;
            desc.revision = tracker.revision;
            if (desc.error.isEmpty()) desc.error = tracker.runtimeError;
        }
        desc.enabled = allowed && !desc.unhealthy && desc.error.isEmpty();

        if (const auto it = m_settingsStores.find(desc.id); it != m_settingsStores.end())
            it->second->updateSchema(desc.manifest.settingSchema, desc.manifest.settingDefaults);
        if (const auto it = m_translations.find(desc.id); it != m_translations.end())
            it->second->configure(desc.dir, detectSystemLocaleCode());

        // Keep policy-eligible external failures in position for the bar's retry action.
        if (!allowed || !desc.manifest.hasKind(PluginKind::BarWidget) || (desc.builtin && !desc.enabled)) continue;
        if (const auto it = overrides.constFind(desc.id); it != overrides.cend()) {
            m_cachedPlacements << it.value();
        } else {
            const auto& bar = desc.manifest.barWidget;
            auto section = normalizeBarSection(bar.defaultSection);
            if (section.isEmpty()) section = u"right"_s;
            m_cachedPlacements << BarPlacement{desc.id, section, bar.defaultIndex};
        }
    }
    std::ranges::sort(m_cachedPlacements, [](const BarPlacement& a, const BarPlacement& b) {
        return a.index == b.index ? a.id < b.id : a.index < b.index;
    });
}

bool PluginRegistry::resolveTrust(const PluginDescriptor& desc) const {
    if (desc.builtin) return true;
    const auto& source = desc.manifest.clonedFrom;
    if (source.isEmpty() || !m_trustedClones.contains(desc.id)) return false;
    const auto* other = find(source);
    return (other && other->builtin) || std::ranges::find(m_builtins, source, &PluginManifest::id) != m_builtins.end();
}

bool PluginRegistry::checkStartupBinaries(const PluginManifest& m, QString* missingOut) const {
    for (const QString& bin : m.requiredBinaries) {
        if (bin.isEmpty()) continue;
        if (QStandardPaths::findExecutable(bin).isEmpty()) {
            if (missingOut) *missingOut = bin;
            return false;
        }
    }
    return true;
}

bool PluginRegistry::isEnabledByPolicy(const PluginDescriptor& desc) const {
    if (desc.runtime == PluginRuntime::Invalid || !desc.error.isEmpty() || desc.id.isEmpty()) return false;
    if (m_safeMode && !desc.builtin) return false;

    const auto& modes = desc.manifest.sessionModes;
    if (modes.isEmpty() ? m_sessionMode != u"user" : !modes.contains(m_sessionMode)) return false;
    if (!checkStartupBinaries(desc.manifest, nullptr)) return false;
    if (desc.builtin && desc.manifest.required) return true;
    const bool onByDefault = desc.builtin && (!desc.manifest.hasDefaultEnabled || desc.manifest.defaultEnabled);
    return onByDefault ? !m_disabledIds.contains(desc.id) : m_enabledIds.contains(desc.id);
}

} // namespace lerp::shell::plugin

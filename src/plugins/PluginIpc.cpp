#include "plugins/PluginHost.hpp"
#include "plugins/PluginWindows.hpp"

#include <lerp/core/TypedSettings.h>

#include <QJsonArray>
#include <QJsonDocument>

#include <cmath>

namespace lerp::shell::plugin {
using namespace Qt::StringLiterals;

namespace {

QString compact(const auto& value) {
    return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));
}

QJsonArray toJsonArray(const auto& items, auto convert) {
    QJsonArray rows;
    for (const auto& item : items) rows.append(convert(item));
    return rows;
}

QString runtimeName(PluginRuntime runtime) {
    switch (runtime) {
    case PluginRuntime::Builtin: return u"builtin"_s;
    case PluginRuntime::NativeSo: return u"native"_s;
    case PluginRuntime::Invalid: return u"invalid"_s;
    }
    return u"invalid"_s;
}

QJsonObject settingsSection(const PluginManifest& m) {
    const auto raw = m.rawJson.value(u"settings"_s);
    if (raw.isObject()) return raw.toObject();
    if (m.settingSchema.isEmpty() && m.settingDefaults.isEmpty()) return {};
    const auto schema = toJsonArray(m.settingSchema, [](const SettingFieldSpec& spec) {
        QJsonObject field{{u"key"_s, spec.key}, {u"type"_s, spec.type}};
        if (!spec.label.isEmpty()) field.insert(u"label"_s, spec.label);
        if (!spec.description.isEmpty()) field.insert(u"description"_s, spec.description);
        if (!spec.placeholder.isEmpty()) field.insert(u"placeholder"_s, spec.placeholder);
        if (!spec.values.isEmpty()) field.insert(u"values"_s, QJsonArray::fromStringList(spec.values));
        if (spec.hasMin) field.insert(u"min"_s, spec.min);
        if (spec.hasMax) field.insert(u"max"_s, spec.max);
        if (spec.step != 1.0) field.insert(u"step"_s, spec.step);
        if (spec.secret) field.insert(u"secret"_s, true);
        if (!spec.visibleWhenKey.isEmpty()) {
            field.insert(u"visibleWhen"_s, QJsonObject{{u"key"_s, spec.visibleWhenKey},
                {u"equals"_s, QJsonValue::fromVariant(spec.visibleWhenEquals)}});
        }
        return field;
    });
    return {{u"schema"_s, schema}, {u"defaults"_s, QJsonObject::fromVariantMap(m.settingDefaults)}};
}

QJsonObject pluginRow(const PluginDescriptor& d) {
    const auto& m = d.manifest;
    return {{u"id"_s, d.id}, {u"name"_s, m.name.isEmpty() ? d.id : m.name},
            {u"description"_s, m.description}, {u"version"_s, m.version},
            {u"builtin"_s, d.builtin}, {u"required"_s, d.builtin && m.required},
            {u"runtime"_s, runtimeName(d.runtime)}, {u"enabled"_s, d.enabled},
            {u"unhealthy"_s, d.unhealthy}, {u"error"_s, d.error},
            {u"dir"_s, d.dir}, {u"kinds"_s, toJsonArray(m.kinds, kindToString)}};
}

QJsonObject commandRow(const auto& c) {
    return {{u"id"_s, c.id}, {u"pluginId"_s, c.pluginId}, {u"title"_s, c.title},
            {u"subtitle"_s, c.subtitle}, {u"icon"_s, c.icon}};
}

} // namespace

IpcResult PluginHost::handleControlIpc(const QStringList& args) {
    if (args.isEmpty()) return std::unexpected(u"usage: plugins <action> [args...]"_s);
    const auto action = args.first().trimmed();
    const auto id = args.value(1);
    const auto ok = u"ok"_s;
    QString error;

    if (action == u"list" || action == u"settingsList") {
        return compact(toJsonArray(m_registry.allDescriptors(), [&](const PluginDescriptor& d) {
            auto row = pluginRow(d);
            if (action == u"list") {
                row.insert(u"warnings"_s, QJsonArray{});
                return row;
            }
            const auto& m = d.manifest;
            row.insert(u"manifest"_s, QJsonObject{{u"capabilities"_s, QJsonArray::fromStringList(m.capabilities)},
                                                 {u"settings"_s, settingsSection(m)}});
            if (!m.settingSchema.isEmpty()) {
                if (auto* store = m_registry.settingsStore(d.id))
                    row.insert(u"values"_s, QJsonObject::fromVariantMap(store->allValues()));
            }
            return row;
        }));
    }
    if (action == u"reload") {
        reloadAll();
        return ok;
    }
    if (action == u"reloadPlugin") return reloadPlugin(id) ? u"true"_s : u"false"_s;
    if (action == u"status" || action == u"errors") {
        const auto* d = m_registry.find(id);
        const auto errors = d ? QJsonArray::fromStringList(d->errorHistory) : QJsonArray{};
        if (action == u"errors") return compact(errors);
        if (!d) return compact(QJsonObject{{u"error"_s, u"not found"_s}});
        auto row = pluginRow(*d);
        row.insert(u"loaded"_s, m_loaded.contains(d->id));
        row.insert(u"revision"_s, d->revision);
        row.insert(u"errors"_s, errors);
        row.insert(u"warnings"_s, QJsonArray{});
        return compact(row);
    }
    if (action == u"enable" || action == u"disable") {
        if (args.size() < 2) return std::unexpected(u"usage: plugins %1 <id>"_s.arg(action));
        if (!setPluginEnabled(id, action == u"enable", &error)) return std::unexpected(error);
        return ok;
    }
    if (action == u"set") {
        if (args.size() < 4) return std::unexpected(u"usage: plugins set <id> <key> <value>"_s);
        if (!setPluginSetting(id, args[2], args.mid(3).join(u' '))) {
            return std::unexpected(u"failed to set plugin setting '%1' on '%2'"_s.arg(args[2], id));
        }
        return ok;
    }
    if (action == u"placements") {
        return compact(toJsonArray(m_registry.effectivePlacements(), [&](const BarPlacement& p) {
            const auto* d = m_registry.find(p.id);
            const auto name = d && !d->manifest.name.isEmpty() ? d->manifest.name : p.id;
            return QJsonObject{{u"id"_s, p.id}, {u"name"_s, name}, {u"section"_s, p.section}, {u"index"_s, p.index}};
        }));
    }
    if (action == u"place") {
        if (args.size() < 3) return std::unexpected(u"usage: plugins place <id> <section> [index]"_s);
        bool valid = true;
        const int index = args.size() >= 4 ? args[3].toInt(&valid) : 0;
        if (!valid) return std::unexpected(u"invalid placement index"_s);
        const bool placed = setBarPlacement(id, args[2], index);
        QJsonObject row{{u"ok"_s, placed}, {u"id"_s, id}, {u"section"_s, QJsonValue::Null}, {u"index"_s, 0}};
        for (const auto& p : m_registry.effectivePlacements()) {
            if (p.id != id) continue;
            row.insert(u"section"_s, p.section);
            row.insert(u"index"_s, p.index);
            break;
        }
        return compact(row);
    }

    if (action == u"widgets" || action == u"panels" || action == u"menus") {
        auto kind = PluginKind::BarWidget;
        if (action == u"panels") kind = PluginKind::Panel;
        if (action == u"menus") kind = PluginKind::Menu;
        return compact(toJsonArray(m_registry.enabledForKind(kind), [&](const PluginDescriptor* d) {
            QJsonObject row{{u"id"_s, d->id}, {u"url"_s, d->manifest.libraryPath}};
            if (kind == PluginKind::Panel) {
                const auto* lp = findLoaded(d->id);
                row.insert(u"hasPanel"_s, lp && !lp->unavailable);
                row.insert(u"open"_s, m_panels.contains(d->id) && m_panels.at(d->id)->isOpen());
            } else if (kind == PluginKind::Menu) {
                row.insert(u"open"_s, m_menus.contains(d->id) && m_menus.at(d->id)->isOpen());
            }
            return row;
        }));
    }
    if (action == u"openpanel" || action == u"openoverlay" || action == u"openmenu") {
        if (args.size() < 2) return std::unexpected(u"usage: plugins %1 <id> [payload]"_s.arg(action));
        const auto payload = args.mid(2).join(u' ');
        const bool opened = action == u"openpanel" ? openPanel(id, payload)
                          : action == u"openmenu" ? openMenu(id, payload) : openOverlay(id, payload);
        if (!opened) return std::unexpected(action.mid(4) + u" not available: "_s + id);
        return ok;
    }
    if (action == u"closepanel" || action == u"closeoverlay" || action == u"closemenu") {
        if (action == u"closepanel") closePanel(id);
        else if (action == u"closemenu") closeMenu(id);
        else closeOverlay(id);
        return ok;
    }
    if (action == u"call") {
        if (args.size() < 3) return std::unexpected(u"usage: plugins call <id> <method> [arg]"_s);
        const auto out = surfaceCall(id, args[2], args.mid(3).join(u' '), &error);
        if (!error.isEmpty()) return std::unexpected(error);
        return out.isEmpty() ? ok : out;
    }

    if (action == u"commands") {
        return compact(toJsonArray(commands(), [](const auto& c) { return commandRow(c); }));
    }
    if (action == u"run") {
        if (args.size() < 3) return std::unexpected(u"usage: plugins run <pluginId> <commandId>"_s);
        if (!runCommand(id, args[2])) return std::unexpected(u"command failed: "_s + id + u'/' + args[2]);
        return ok;
    }
    if (action == u"searchProviders") {
        return compact(toJsonArray(m_registry.enabledForKind(PluginKind::SearchProvider), [](const auto* d) {
            const auto& sp = d->manifest.searchProvider;
            return QJsonObject{{u"pluginId"_s, d->id}, {u"prefix"_s, sp.prefix},
                               {u"minChars"_s, sp.minChars}, {u"priority"_s, sp.priority}};
        }));
    }
    if (action == u"search") {
        return compact(toJsonArray(search(args.mid(1).join(u' ')), [](const auto& r) {
            auto row = commandRow(r);
            row.insert(u"score"_s, r.score);
            row.insert(u"kind"_s, r.kind);
            return row;
        }));
    }
    if (action == u"activateSearch") {
        if (args.size() < 3) return std::unexpected(u"usage: plugins activateSearch <pluginId> <itemId> [action]"_s);
        if (!activateSearchResult(id, args[2], args.value(3))) return std::unexpected(u"activateSearch failed"_s);
        return ok;
    }
    if (action == u"controlTiles") {
        return compact(toJsonArray(controlTiles(), [](const ControlTileState& t) {
            return QJsonObject{{u"pluginId"_s, t.pluginId}, {u"title"_s, t.title}, {u"subtitle"_s, t.subtitle},
                               {u"icon"_s, t.icon}, {u"active"_s, t.active}, {u"size"_s, t.size},
                               {u"kind"_s, t.kind}, {u"value"_s, t.value}, {u"category"_s, t.category}};
        }));
    }
    if (action == u"toggleControlTile") {
        if (args.size() < 2) return std::unexpected(u"usage: plugins toggleControlTile <pluginId>"_s);
        if (!toggleControlTile(id)) return std::unexpected(u"toggleControlTile failed"_s);
        return ok;
    }
    if (action == u"setControlTileValue") {
        if (args.size() < 3) return std::unexpected(u"usage: plugins setControlTileValue <pluginId> <value>"_s);
        bool valid = false;
        const double value = args[2].toDouble(&valid);
        if (!valid || !std::isfinite(value)) return std::unexpected(u"invalid control tile value"_s);
        if (!setControlTileValue(id, value)) return std::unexpected(u"setControlTileValue failed"_s);
        return ok;
    }

    if (action == u"services") {
        QStringList ids;
        for (const auto* d : m_registry.enabledForKind(PluginKind::Service)) ids.append(d->id);
        return compact(toJsonArray(ids, [&](const QString& service) {
            const bool running = isServiceRunning(service);
            const auto status = serviceStatus(service);
            auto text = running ? u"running"_s : u"stopped"_s;
            if (status.value(u"status"_s).isString()) text = status.value(u"status"_s).toString();
            else if (!status.isEmpty()) text = compact(status);
            return QJsonObject{{u"id"_s, service}, {u"running"_s, running}, {u"status"_s, text}};
        }));
    }
    if (action == u"themes") {
        const auto requested = m_ctx.settings
            ? m_ctx.settings->plugins().theme.get().trimmed() : m_activeThemeId;
        const auto selected = m_registry.activeThemePluginId(requested);
        const auto themes = toJsonArray(m_registry.enabledForKind(PluginKind::Theme), [&](const auto* d) {
            const auto name = d->manifest.name.isEmpty() ? d->id : d->manifest.name;
            return QJsonObject{{u"id"_s, d->id}, {u"name"_s, name}, {u"version"_s, d->manifest.version},
                               {u"builtin"_s, d->builtin}, {u"selected"_s, d->id == selected}};
        });
        return compact(QJsonObject{{u"selected"_s, selected}, {u"requested"_s, requested},
                                   {u"fellBack"_s, selected != requested}, {u"themes"_s, themes}});
    }
    if (action == u"theme" || action == u"themeoff") {
        if (action == u"theme" && args.size() < 2) return std::unexpected(u"usage: plugins theme <id>"_s);
        if (!setActiveTheme(action == u"theme" ? id : QString{}, &error)) return std::unexpected(error);
        return ok;
    }
    return std::unexpected(u"unknown plugins action: "_s + action);
}

} // namespace lerp::shell::plugin

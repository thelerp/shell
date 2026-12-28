#include "ShellApp.hpp"

#include <QColor>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaObject>
#include <QMetaType>
#include <QScreen>
#include <QSet>
#include <QVariant>
#include <QVariantMap>

#include <array>
#include <expected>
#include <utility>

#include <lerp/core/Defaults.h>
#include <lerp/core/RecorderBridge.h>
#include <lerp/core/Schema.h>
#include <lerp/core/TypedSettings.h>

#include "overlays/ControlCenterWindow.hpp"
#include "overlays/NotificationWindow.hpp"
#include "overlays/PopoverWindows.hpp"
#include "overlays/SpotlightWindow.hpp"
#include "overlays/SwitcherWindow.hpp"
#include "overlays/SystemDialogs.hpp"
#include "overlays/WallpaperWindow.hpp"
#include "panels/PanelManager.hpp"
#include "platform/IpcServer.hpp"
#include "platform/NotifDaemon.hpp"
#include "platform/PortalBridge.hpp"
#include "platform/PrivacyMonitor.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"
#include "platform/TrayWatcher.hpp"
#include "plugins/PluginHost.hpp"
#include "ui/ShellGlass.hpp"

namespace lerp::shell {

namespace {

std::expected<QJsonObject, QString> parseJsonObjectArgs(const QStringList& slice) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(slice.join(u' ').toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(QStringLiteral("invalid JSON object: %1").arg(err.errorString()));
    }
    return doc.object();
}

bool isKnownConfigSection(const QString& sec) {
    return SettingsCore::Defaults::instance().contains(sec);
}

QString variantTypeName(const QVariant& v) {
    switch (v.typeId()) {
    case QMetaType::Bool:
        return QStringLiteral("bool");
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
        return QStringLiteral("int");
    case QMetaType::Double:
    case QMetaType::Float:
        return QStringLiteral("double");
    case QMetaType::QVariantList:
    case QMetaType::QStringList:
    case QMetaType::QJsonArray:
        return QStringLiteral("array");
    case QMetaType::QVariantMap:
    case QMetaType::QVariantHash:
    case QMetaType::QJsonObject:
        return QStringLiteral("object");
    default:
        return QStringLiteral("string");
    }
}

QString formatConfigValue(const QVariant& v) {
    switch (v.typeId()) {
    case QMetaType::Bool:
        return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    case QMetaType::QVariantList:
    case QMetaType::QStringList:
    case QMetaType::QJsonArray:
        return QString::fromUtf8(
            QJsonDocument(QJsonValue::fromVariant(v).toArray()).toJson(QJsonDocument::Compact));
    case QMetaType::QVariantMap:
    case QMetaType::QVariantHash:
    case QMetaType::QJsonObject:
        return QString::fromUtf8(
            QJsonDocument(QJsonValue::fromVariant(v).toObject()).toJson(QJsonDocument::Compact));
    default:
        return v.toString();
    }
}

QVariant parseConfigValue(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.startsWith(u'[') || trimmed.startsWith(u'{')) {
        QJsonParseError parseErr;
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &parseErr);
        if (parseErr.error == QJsonParseError::NoError) {
            if (doc.isArray()) return doc.array().toVariantList();
            if (doc.isObject()) return doc.object().toVariantMap();
        }
    }
    if (raw == QLatin1String("true")) return true;
    if (raw == QLatin1String("false")) return false;
    bool okInt = false;
    const int iv = raw.toInt(&okInt);
    if (okInt) return iv;
    bool okD = false;
    const double dv = raw.toDouble(&okD);
    if (okD) return dv;
    return raw;
}

QJsonObject buildSectionSchema(SettingsCore::TypedSettings* settings,
                               const SettingsCore::Schema& schema,
                               const QString& sec) {
    const QVariantMap defs = settings->defaults(sec);
    const QVariantMap cur = settings->sectionMap(sec);
    const QStringList globalOnlyList = schema.globalOnlyKeys(sec);
    const QSet<QString> globalOnlySet(globalOnlyList.cbegin(), globalOnlyList.cend());
    QJsonObject secObj;
    for (auto it = defs.cbegin(); it != defs.cend(); ++it) {
        const QVariant& defVal = it.value();
        const QVariant curVal = cur.contains(it.key()) ? cur.value(it.key()) : defVal;
        const SettingsCore::FieldRule* rule = schema.fieldRule(sec, it.key());
        QString typeName;
        if (rule && rule->isInteger) {
            typeName = QStringLiteral("integer");
        } else if (rule && rule->type != SettingsCore::ValueType::Any) {
            typeName = SettingsCore::Schema::typeName(rule->type);
        } else {
            typeName = variantTypeName(defVal);
        }

        QJsonObject entry;
        entry.insert(QStringLiteral("type"), typeName);
        entry.insert(QStringLiteral("default"), QJsonValue::fromVariant(defVal));
        entry.insert(QStringLiteral("value"), QJsonValue::fromVariant(curVal));
        entry.insert(QStringLiteral("modified"), settings->isModified(sec, it.key()));
        if (rule && rule->hasMin) entry.insert(QStringLiteral("min"), rule->min);
        if (rule && rule->hasMax) entry.insert(QStringLiteral("max"), rule->max);
        if (rule && !rule->enumValues.isEmpty()) {
            entry.insert(QStringLiteral("enum"), QJsonArray::fromStringList(rule->enumValues));
        }
        entry.insert(QStringLiteral("globalOnly"),
                     globalOnlySet.contains(it.key()) || schema.isGlobalOnly(sec, it.key()));
        secObj.insert(it.key(), entry);
    }
    return secObj;
}

QJsonObject buildSectionDiff(SettingsCore::TypedSettings* settings, const QString& sec) {
    const QVariantMap defs = settings->defaults(sec);
    const QVariantMap cur = settings->sectionMap(sec);
    QJsonObject diffObj;
    for (auto it = defs.cbegin(); it != defs.cend(); ++it) {
        if (!settings->isModified(sec, it.key())) continue;
        QJsonObject entry;
        entry.insert(QStringLiteral("default"), QJsonValue::fromVariant(it.value()));
        entry.insert(QStringLiteral("value"), QJsonValue::fromVariant(cur.value(it.key())));
        diffObj.insert(it.key(), entry);
    }
    return diffObj;
}

QString toCompactJson(const QJsonObject& obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString toCompactJson(const QJsonArray& arr) {
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

} // namespace

void ShellApp::registerIpcHandlers() {
    registerSystemIpc();
    registerAppearanceIpc();
    registerConfigIpc();
    registerOverlayIpc();
    registerPluginIpc();
    registerLayoutIpc();
}

void ShellApp::registerSystemIpc() {
    m_ipc->registerHandler(
        QStringLiteral("status"),
        [this](const QStringList&) -> std::expected<QString, QString> {
            QJsonObject out;
            out.insert(QStringLiteral("ok"), true);
            out.insert(QStringLiteral("pid"), QCoreApplication::applicationPid());
            out.insert(QStringLiteral("version"), QStringLiteral("1.0.0"));
            out.insert(QStringLiteral("socket"), m_ipc ? m_ipc->socketPath() : QString());
            out.insert(QStringLiteral("uptimeSec"),
                       m_startTimer.isValid() ? (m_startTimer.elapsed() / 1000) : qint64{0});
            out.insert(QStringLiteral("rssKB"), readProcStatusKiB("VmRSS:"));
            out.insert(QStringLiteral("anonKB"), readProcStatusKiB("RssAnon:"));
            out.insert(QStringLiteral("appearance"),
                       policy::isDark(m_ctx) ? QStringLiteral("dark") : QStringLiteral("light"));
            out.insert(QStringLiteral("accent"), policy::accentColor(m_ctx).name(QColor::HexRgb));
            out.insert(QStringLiteral("activeThemePlugin"),
                       m_plugins ? m_plugins->activeThemeId() : QString());

            QJsonArray screensArr;
            for (const QScreen* screen : QGuiApplication::screens()) {
                if (screen) screensArr.push_back(screen->name());
            }
            out.insert(QStringLiteral("screens"), screensArr);

            QJsonObject pluginsObj;
            int total = 0;
            int enabled = 0;
            int unhealthy = 0;
            QJsonArray errored;
            if (m_plugins) {
                const auto& descs = m_plugins->registry().allDescriptors();
                total = static_cast<int>(descs.size());
                for (const auto& d : descs) {
                    if (d.enabled) ++enabled;
                    if (d.unhealthy) ++unhealthy;
                    if (!d.error.isEmpty()) {
                        QJsonObject eo;
                        eo.insert(QStringLiteral("id"), d.id);
                        eo.insert(QStringLiteral("error"), d.error);
                        errored.push_back(eo);
                    }
                }
            }
            pluginsObj.insert(QStringLiteral("total"), total);
            pluginsObj.insert(QStringLiteral("enabled"), enabled);
            pluginsObj.insert(QStringLiteral("unhealthy"), unhealthy);
            pluginsObj.insert(QStringLiteral("errored"), errored);
            out.insert(QStringLiteral("plugins"), pluginsObj);

            return toCompactJson(out);
        },
        QStringLiteral("Shell health, memory, appearance, screens, and plugin summary as JSON"));

    m_ipc->registerHandler(
        QStringLiteral("screenshot"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            const QString mode = args.isEmpty() ? QStringLiteral("region") : args[0].trimmed().toLower();
            QStringList captureArgs;
            if (mode == QLatin1String("screen")) captureArgs = {QStringLiteral("--screen"), QStringLiteral("--immediate")};
            else if (mode == QLatin1String("window")) captureArgs = {QStringLiteral("--window"), QStringLiteral("--immediate")};
            else if (mode == QLatin1String("color")) captureArgs = {QStringLiteral("--color")};
            else if (mode == QLatin1String("ocr")) captureArgs = {QStringLiteral("--ocr")};
            else if (mode == QLatin1String("qr")) captureArgs = {QStringLiteral("--qr")};
            else if (mode == QLatin1String("region") || mode == QLatin1String("open")) captureArgs = {QStringLiteral("--region")};
            else return std::unexpected(QStringLiteral("usage: screenshot region|screen|window|color|ocr|qr"));
            closeAllOverlays();
            launchCapture(captureArgs);
            return QStringLiteral("ok");
        },
        QStringLiteral("Capture screen, region, window, color, OCR, or QR code"));

    m_ipc->registerHandler(
        QStringLiteral("portal-screenshot"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            if (args.size() < 2) return std::unexpected(QStringLiteral("usage: portal-screenshot <reqId> <0|1> [uri]"));
            const bool accepted = (args[1] == QLatin1String("1") || args[1] == QLatin1String("true"));
            const QString uri = args.size() >= 3 ? args.mid(2).join(u' ') : QString();
            if (m_portal) m_portal->sendScreenshotResult(args[0], accepted, uri);
            return QStringLiteral("ok");
        },
        QStringLiteral("Deliver XDG portal screenshot result"));

    m_ipc->registerHandler(
        QStringLiteral("portal-color"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            if (args.size() < 5) return std::unexpected(QStringLiteral("usage: portal-color <reqId> <0|1> <r> <g> <b>"));
            const bool accepted = (args[1] == QLatin1String("1") || args[1] == QLatin1String("true"));
            if (m_portal) {
                m_portal->sendPickColorResult(args[0], accepted, args[2].toDouble(), args[3].toDouble(), args[4].toDouble());
            }
            return QStringLiteral("ok");
        },
        QStringLiteral("Deliver XDG portal color picker result"));

    m_ipc->registerHandler(
        QStringLiteral("record"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            const QString cmd = args.isEmpty() ? QStringLiteral("toggle") : args[0].trimmed().toLower();
            if (cmd == QLatin1String("status") || cmd == QLatin1String("get")) {
                return (m_recorder && m_recorder->running()) ? QStringLiteral("recording") : QStringLiteral("idle");
            }
            if (cmd == QLatin1String("stop")) {
                if (m_recorder && m_recorder->running()) m_recorder->stopRecording();
                return QStringLiteral("stopped");
            }
            if (cmd == QLatin1String("start")) {
                if (m_recorder && m_recorder->running()) return QStringLiteral("already recording");
                return toggleRecording();
            }
            if (cmd == QLatin1String("toggle")) {
                return toggleRecording();
            }
            return std::unexpected(QStringLiteral("usage: record toggle|start|stop|status"));
        },
        QStringLiteral("Toggle, start, stop, or query screen recording"));

    m_ipc->registerHandler(
        QStringLiteral("settings"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            QStringList launchArgs;
            if (args.size() >= 2 && args[0] == QLatin1String("open")) {
                launchArgs << QStringLiteral("--page") << args[1];
            } else if (!args.isEmpty() && args[0] != QLatin1String("open")) {
                launchArgs << QStringLiteral("--page") << args[0];
            }
            m_actions->runDetachedTool(QStringLiteral("lerp-settings"), launchArgs);
            return QStringLiteral("ok");
        },
        QStringLiteral("Open lerp-settings window (optionally to a specific page)"));

    m_ipc->registerHandler(
        QStringLiteral("tray"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            if (!args.isEmpty() && args[0] != QLatin1String("list")) {
                return std::unexpected(QStringLiteral("usage: tray list"));
            }
            QJsonArray arr;
            if (m_tray) {
                for (const TrayItem& it : m_tray->items()) {
                    QJsonObject o;
                    o[QStringLiteral("id")] = it.id;
                    o[QStringLiteral("key")] = it.key;
                    o[QStringLiteral("title")] = it.title;
                    o[QStringLiteral("status")] = it.status;
                    arr.push_back(o);
                }
            }
            return toCompactJson(arr);
        },
        QStringLiteral("List StatusNotifier system tray items as JSON"));

    m_ipc->registerHandler(
        QStringLiteral("privacy"),
        [this](const QStringList&) -> std::expected<QString, QString> {
            QJsonObject o;
            if (m_privacy) {
                o[QStringLiteral("mic")] = QJsonArray::fromStringList(m_privacy->micApps());
                o[QStringLiteral("cam")] = QJsonArray::fromStringList(m_privacy->camApps());
                o[QStringLiteral("share")] = QJsonArray::fromStringList(m_privacy->shareApps());
                o[QStringLiteral("recording")] = m_privacy->recording();
            }
            return toCompactJson(o);
        },
        QStringLiteral("Show active mic, camera, screen-share, and recording status as JSON"));

    m_ipc->registerHandler(
        QStringLiteral("gaming"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            const QString cmd = args.isEmpty() ? QStringLiteral("get") : args[0];
            if (cmd == QLatin1String("get")) return m_gaming ? QStringLiteral("on") : QStringLiteral("off");
            if (cmd == QLatin1String("on")) setGaming(true);
            else if (cmd == QLatin1String("off")) setGaming(false);
            else if (cmd == QLatin1String("toggle")) setGaming(!m_gaming);
            else return std::unexpected(QStringLiteral("usage: gaming get|on|off|toggle"));
            return m_gaming ? QStringLiteral("on") : QStringLiteral("off");
        },
        QStringLiteral("Get, toggle, or set gaming mode (on|off)"));

    m_ipc->registerHandler(
        QStringLiteral("osd"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            if (args.size() < 2) return std::unexpected(QStringLiteral("usage: osd <kind> <value> [muted]"));
            const double value = args[1].toDouble();
            const bool muted = args.size() >= 3 && (args[2] == QLatin1String("1") || args[2] == QLatin1String("true"));
            showOsd(args[0], value, muted);
            return QStringLiteral("ok");
        },
        QStringLiteral("Show on-screen display indicator (osd <kind> <value> [muted])"));

    m_ipc->registerHandler(
        QStringLiteral("power-button"),
        [this](const QStringList&) -> std::expected<QString, QString> {
            if (m_ctx.triggerAction) m_ctx.triggerAction(QStringLiteral("power-button"));
            else handleAction(QStringLiteral("power-button"));
            return QStringLiteral("ok");
        },
        QStringLiteral("Trigger the configured power button action (system.powerButtonAction)"));

    m_ipc->registerHandler(
        QStringLiteral("visual-alert"),
        [this](const QStringList&) -> std::expected<QString, QString> {
            if (m_ctx.triggerAction) m_ctx.triggerAction(QStringLiteral("visual-alert"));
            else handleAction(QStringLiteral("visual-alert"));
            return QStringLiteral("ok");
        },
        QStringLiteral("Trigger an accessibility visual alert flash"));

    m_ipc->registerHandler(
        QStringLiteral("metrics"),
        [this](const QStringList&) -> std::expected<QString, QString> {
            return formatMetrics();
        },
        QStringLiteral("Report render-loop window/item counts and process memory"));

    m_ipc->registerHandler(
        QStringLiteral("quit"),
        [](const QStringList&) -> std::expected<QString, QString> {
            QMetaObject::invokeMethod(qApp, &QCoreApplication::quit, Qt::QueuedConnection);
            return QStringLiteral("bye");
        },
        QStringLiteral("Gracefully terminate lerp-shell"));
}

void ShellApp::registerAppearanceIpc() {
    m_ipc->registerHandler(
        QStringLiteral("appearance"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            if (args.isEmpty() || args[0] == QLatin1String("get"))
                return m_settings->bar().darkMode.get() ? QStringLiteral("dark") : QStringLiteral("light");
            if (args[0] == QLatin1String("set") && args.size() >= 2) {
                const QString mode = args[1].trimmed().toLower();
                if (mode != QLatin1String("dark") && mode != QLatin1String("light")
                    && mode != QLatin1String("auto")) {
                    return std::unexpected(QStringLiteral("usage: appearance get | set <dark|light|auto>"));
                }
                QVariantMap patch{{QStringLiteral("appearanceMode"), mode}};
                if (mode == QLatin1String("dark")) patch.insert(QStringLiteral("darkMode"), true);
                else if (mode == QLatin1String("light")) patch.insert(QStringLiteral("darkMode"), false);
                QString err;
                if (!m_settings->patch(QStringLiteral("appearance"), patch, &err)) {
                    return std::unexpected(err.isEmpty() ? QStringLiteral("appearance update failed") : err);
                }
                return mode;
            }
            return std::unexpected(QStringLiteral("usage: appearance get | set <dark|light|auto>"));
        },
        QStringLiteral("Get or set dark/light/auto color scheme"));

    m_ipc->registerHandler(
        QStringLiteral("wallpaper"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            if (!args.isEmpty()) {
                const QString sub = args[0].trimmed().toLower();
                if (sub == QLatin1String("set") && args.size() >= 2) {
                    const QString path = sys::expandHomePath(args.mid(1).join(u' '));
                    m_settings->set(QStringLiteral("bar.wallpaperPath"), path);
                    if (m_actions) m_actions->applyWallpaper(path, {}, m_settings->bar().wallpaperCmd.get());
                    return QStringLiteral("ok");
                }
                if (sub == QLatin1String("setpair") && args.size() >= 3) {
                    const QString lightPath = sys::expandHomePath(args[1]);
                    const QString darkPath = sys::expandHomePath(args[2]);
                    m_settings->set(QStringLiteral("bar.wpPairLight"), lightPath);
                    m_settings->set(QStringLiteral("bar.wpPairDark"), darkPath);
                    const QString active = policy::isDark(m_ctx) ? darkPath : lightPath;
                    m_settings->set(QStringLiteral("bar.wallpaperPath"), active);
                    if (m_actions) m_actions->applyWallpaper(active, {}, m_settings->bar().wallpaperCmd.get());
                    return QStringLiteral("ok");
                }
                if (sub == QLatin1String("appearance") && args.size() >= 2) {
                    m_settings->set(QStringLiteral("bar.wallpaperAppearance"), args[1]);
                    return QStringLiteral("ok");
                }
                if (sub == QLatin1String("refresh")) {
                    const QString path = sys::expandHomePath(m_settings->bar().wallpaperPath.get());
                    if (!path.isEmpty() && m_actions) {
                        m_actions->applyWallpaper(path, {}, m_settings->bar().wallpaperCmd.get());
                    }
                    return QStringLiteral("ok");
                }
            }
            const QString sub = args.isEmpty() ? QStringLiteral("toggle") : args[0];
            if (sub == QLatin1String("close")) {
                if (m_wallpaper) m_wallpaper->closeOverlay();
                return QStringLiteral("closed");
            }
            if (sub == QLatin1String("open")) {
                if (!m_wallpaper || !m_wallpaper->isOpen()) handleAction(QStringLiteral("wallpaper"));
                return QStringLiteral("open");
            }
            handleAction(QStringLiteral("wallpaper"));
            return (m_wallpaper && m_wallpaper->isOpen()) ? QStringLiteral("open") : QStringLiteral("closed");
        },
        QStringLiteral("Open wallpaper picker or set/refresh desktop wallpaper"));
}

void ShellApp::registerConfigIpc() {
    m_ipc->registerHandler(
        QStringLiteral("config"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            static const QString kUsage = QStringLiteral(
                "usage: config sections | schema [sec] | defaults <sec> | diff [sec] | section <sec> | getSection <sec> | get <sec.key | sec key> | set <sec.key val | sec key val> | patch <sec> <json> | reset <sec [key] | sec.key> | flush");
            if (args.isEmpty()) return std::unexpected(kUsage);
            const QString cmd = args[0].trimmed().toLower();
            const auto& defaults = SettingsCore::Defaults::instance();
            const auto& schema = SettingsCore::Schema::instance();

            if (cmd == QLatin1String("flush")) {
                if (!m_settings->reload()) {
                    return std::unexpected(QStringLiteral("config reload failed"));
                }
                return QStringLiteral("ok");
            }

            if (cmd == QLatin1String("sections")) {
                return toCompactJson(QJsonArray::fromStringList(defaults.sections()));
            }

            if (cmd == QLatin1String("schema")) {
                if (args.size() >= 2) {
                    const QString sec = args[1].trimmed();
                    if (!isKnownConfigSection(sec)) {
                        return std::unexpected(QStringLiteral("unknown section: ") + sec);
                    }
                    return toCompactJson(buildSectionSchema(m_settings.get(), schema, sec));
                }
                QJsonObject all;
                for (const QString& sec : defaults.sections()) {
                    all.insert(sec, buildSectionSchema(m_settings.get(), schema, sec));
                }
                return toCompactJson(all);
            }

            if (cmd == QLatin1String("defaults") && args.size() >= 2) {
                const QString sec = args[1].trimmed();
                if (!isKnownConfigSection(sec)) {
                    return std::unexpected(QStringLiteral("unknown section: ") + sec);
                }
                const QVariantMap defs = m_settings->defaults(sec);
                return toCompactJson(QJsonObject::fromVariantMap(defs));
            }

            if (cmd == QLatin1String("diff")) {
                if (args.size() >= 2) {
                    const QString sec = args[1].trimmed();
                    if (!isKnownConfigSection(sec)) {
                        return std::unexpected(QStringLiteral("unknown section: ") + sec);
                    }
                    return toCompactJson(buildSectionDiff(m_settings.get(), sec));
                }
                QJsonObject all;
                for (const QString& sec : defaults.sections()) {
                    const QJsonObject secDiff = buildSectionDiff(m_settings.get(), sec);
                    if (!secDiff.isEmpty()) {
                        all.insert(sec, secDiff);
                    }
                }
                return toCompactJson(all);
            }

            if ((cmd == QLatin1String("getsection") || cmd == QLatin1String("section")) && args.size() >= 2) {
                const QString sec = args[1].trimmed();
                if (!isKnownConfigSection(sec)) {
                    return std::unexpected(QStringLiteral("unknown section: ") + sec);
                }
                const QVariantMap map = m_settings->sectionMap(sec);
                return toCompactJson(QJsonObject::fromVariantMap(map));
            }

            if (cmd == QLatin1String("get")) {
                QString sec;
                QString key;
                if (args.size() >= 3) {
                    sec = args[1].trimmed();
                    key = args[2].trimmed();
                } else if (args.size() == 2) {
                    const QString dotted = args[1].trimmed();
                    const qsizetype dot = dotted.indexOf(u'.');
                    if (dot <= 0 || dot + 1 >= dotted.size()) return std::unexpected(kUsage);
                    sec = dotted.left(dot);
                    key = dotted.mid(dot + 1);
                } else {
                    return std::unexpected(kUsage);
                }
                const QVariant v = m_settings->get(sec, key);
                if (!v.isValid()) return std::unexpected(QStringLiteral("unknown key: ") + sec + u'.' + key);
                return formatConfigValue(v);
            }

            if (cmd == QLatin1String("patch") && args.size() >= 3) {
                const auto obj = parseJsonObjectArgs(args.mid(2));
                if (!obj.has_value()) return std::unexpected(obj.error());
                QString err;
                if (!m_settings->patch(args[1], obj->toVariantMap(), &err)) {
                    return std::unexpected(err.isEmpty() ? QStringLiteral("patch failed") : err);
                }
                return QStringLiteral("ok");
            }

            if (cmd == QLatin1String("set") && args.size() >= 3) {
                QString sec;
                QString key;
                QString raw;
                const QString firstArg = args[1].trimmed();
                const qsizetype dot = firstArg.indexOf(u'.');
                if (dot > 0 && dot + 1 < firstArg.size()) {
                    sec = firstArg.left(dot);
                    key = firstArg.mid(dot + 1);
                    raw = args.mid(2).join(u' ');
                } else if (args.size() >= 4) {
                    sec = firstArg;
                    key = args[2].trimmed();
                    raw = args.mid(3).join(u' ');
                } else {
                    return std::unexpected(kUsage);
                }
                QString err;
                if (!m_settings->set(sec, key, parseConfigValue(raw), &err)) {
                    return std::unexpected(err.isEmpty() ? QStringLiteral("set failed") : err);
                }
                return QStringLiteral("ok");
            }

            if (cmd == QLatin1String("reset") && args.size() >= 2) {
                QString sec;
                QString key;
                const QString firstArg = args[1].trimmed();
                const qsizetype dot = firstArg.indexOf(u'.');
                if (dot > 0 && dot + 1 < firstArg.size()) {
                    sec = firstArg.left(dot);
                    key = firstArg.mid(dot + 1);
                } else {
                    sec = firstArg;
                    if (args.size() >= 3) key = args[2].trimmed();
                }
                if (!isKnownConfigSection(sec)) {
                    return std::unexpected(QStringLiteral("unknown section: ") + sec);
                }
                QString err;
                if (!m_settings->reset(sec, key, &err)) {
                    return std::unexpected(err.isEmpty() ? QStringLiteral("reset failed") : err);
                }
                return QStringLiteral("ok");
            }

            return std::unexpected(kUsage);
        },
        QStringLiteral("Inspect, query, modify, diff, or reset desktop configuration"));
}

void ShellApp::registerOverlayIpc() {
    auto openOrToggle = [this](const QString& action, const QStringList& args, const auto& isOpenFn, const auto& closeFn) -> QString {
        const QString sub = args.isEmpty() ? QStringLiteral("toggle") : args[0];
        if (sub == QLatin1String("close")) { closeFn(); return QStringLiteral("closed"); }
        if (sub == QLatin1String("open")) {
            if (!isOpenFn()) handleAction(action);
            return QStringLiteral("open");
        }
        handleAction(action);
        return isOpenFn() ? QStringLiteral("open") : QStringLiteral("closed");
    };

    auto ccHandler = [this, openOrToggle](const QStringList& args) -> std::expected<QString, QString> {
        if (!args.isEmpty() && args[0] == QLatin1String("edit")) {
            auto* cc = ensureControlCenter();
            const QString sub = args.size() >= 2 ? args[1].trimmed().toLower() : QStringLiteral("on");
            if (sub == QLatin1String("off") || sub == QLatin1String("close")) {
                cc->setEditMode(false);
                return QStringLiteral("edit-off");
            }
            if (sub == QLatin1String("toggle")) {
                if (cc->isOpen() && cc->isEditMode()) {
                    cc->setEditMode(false);
                    return QStringLiteral("edit-off");
                }
            }
            closeAllOverlays(cc);
            cc->openEditModeOn(activeScreen());
            return QStringLiteral("edit-on");
        }
        return openOrToggle(QStringLiteral("cc"), args,
            [this]() { return m_controlCenter && m_controlCenter->isOpen(); },
            [this]() { if (m_controlCenter) m_controlCenter->closeOverlay(); });
    };
    m_ipc->registerHandler(QStringLiteral("controlcenter"), ccHandler,
                           QStringLiteral("Open, close, toggle, or edit Control Center"));
    m_ipc->registerHandler(QStringLiteral("cc"), ccHandler,
                           QStringLiteral("Alias for controlcenter"));

    auto notifHandler = [this, openOrToggle](const QStringList& args) -> std::expected<QString, QString> {
        if (!args.isEmpty() && args[0] == QLatin1String("clear")) { m_notif->clearHistory(); return QStringLiteral("cleared"); }
        if (!args.isEmpty() && args[0] == QLatin1String("dnd")) {
            const QString mode = args.size() >= 2 ? args[1] : QStringLiteral("toggle");
            const bool next = (mode == QLatin1String("on")) ? true : (mode == QLatin1String("off") ? false : !m_notif->dnd());
            m_notif->setDnd(next);
            m_settings->set(QStringLiteral("notifications.notifDnd"), next);
            return next ? QStringLiteral("on") : QStringLiteral("off");
        }
        return openOrToggle(QStringLiteral("notif"), args,
            [this]() { return m_notifCenter && m_notifCenter->isOpen(); },
            [this]() { if (m_notifCenter) m_notifCenter->closeOverlay(); });
    };
    m_ipc->registerHandler(QStringLiteral("notifications"), notifHandler,
                           QStringLiteral("Open, close, toggle Notification Center, clear history, or set DND"));
    m_ipc->registerHandler(QStringLiteral("notif"), notifHandler,
                           QStringLiteral("Alias for notifications"));

    m_ipc->registerHandler(
        QStringLiteral("spotlight"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            const QString sub = args.isEmpty() ? QStringLiteral("toggle") : args[0];
            if (sub == QLatin1String("close")) {
                if (m_spotlight) m_spotlight->closeOverlay();
                return QStringLiteral("closed");
            }
            if (m_settings && !m_settings->spotlight().spotlightEnabled.get()) {
                return std::unexpected(QStringLiteral("spotlight is disabled"));
            }
            if (sub == QLatin1String("apps") || sub == QLatin1String("clipboard") || sub == QLatin1String("emoji")) {
                handleAction(QStringLiteral("spotlight:") + sub);
                return QStringLiteral("open");
            }
            if (sub == QLatin1String("open")) {
                auto* sp = ensureSpotlight();
                closeAllOverlays(sp);
                sp->openOn(activeScreen());
                return QStringLiteral("open");
            }
            handleAction(QStringLiteral("spotlight"));
            return (m_spotlight && m_spotlight->isOpen()) ? QStringLiteral("open") : QStringLiteral("closed");
        },
        QStringLiteral("Open, close, or toggle Spotlight launcher (apps|clipboard|emoji)"));

    m_ipc->registerHandler(
        QStringLiteral("popover"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            if (args.isEmpty() || args[0] == QLatin1String("close")) {
                if (m_popover) m_popover->closeOverlay();
                return QStringLiteral("closed");
            }
            const PopoverKind k = popoverKindFromString(args[0]);
            if (k == PopoverKind::None) return std::unexpected(QStringLiteral("unknown popover kind"));
            handleAction(QStringLiteral("popover:") + args[0]);
            return (m_popover && m_popover->isOpen()) ? QStringLiteral("open") : QStringLiteral("closed");
        },
        QStringLiteral("Toggle or close a bar popover (menu|calendar|volume|wifi|bluetooth|accessibility)"));

    for (const auto& [kind, desc] : std::array<std::pair<const char*, const char*>, 5>{{
             {"menu", "Toggle or close the system menu popover"},
             {"calendar", "Toggle or close the calendar popover"},
             {"volume", "Toggle or close the volume popover"},
             {"wifi", "Toggle or close the Wi-Fi popover"},
             {"bluetooth", "Toggle or close the Bluetooth popover"},
         }}) {
        const QString k = QString::fromLatin1(kind);
        m_ipc->registerHandler(
            k,
            [this, k](const QStringList& args) -> std::expected<QString, QString> {
                if (!args.isEmpty() && args[0] == QLatin1String("close")) {
                    if (m_popover) m_popover->closeOverlay();
                    return QStringLiteral("closed");
                }
                handleAction(QStringLiteral("popover:") + k);
                return (m_popover && m_popover->isOpen()) ? QStringLiteral("open") : QStringLiteral("closed");
            },
            QString::fromLatin1(desc));
    }

    m_ipc->registerHandler(
        QStringLiteral("switcher"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            const QString sub = args.isEmpty() ? QStringLiteral("next") : args[0];
            if (sub == QLatin1String("close")) { if (m_switcher) m_switcher->closeOverlay(); return QStringLiteral("closed"); }
            if (sub == QLatin1String("commit")) { if (m_switcher) m_switcher->commitSelection(); return QStringLiteral("ok"); }
            auto* sw = ensureSwitcher();
            closeAllOverlays(sw);
            sw->openOrStep(activeScreen(), sub == QLatin1String("prev") ? -1 : 1);
            return sw->isOpen() ? QStringLiteral("open") : QStringLiteral("empty");
        },
        QStringLiteral("Open, step (next|prev), commit, or close window switcher"));

    m_ipc->registerHandler(
        QStringLiteral("overview"),
        [this, openOrToggle](const QStringList& args) -> std::expected<QString, QString> {
            return openOrToggle(QStringLiteral("overview"), args,
                [this]() { return m_overview && m_overview->isOpen(); },
                [this]() { if (m_overview) m_overview->closeOverlay(); });
        },
        QStringLiteral("Open, close, or toggle workspace overview"));

    m_ipc->registerHandler(
        QStringLiteral("forcequit"),
        [this](const QStringList&) -> std::expected<QString, QString> {
            handleAction(QStringLiteral("forcequit"));
            return QStringLiteral("open");
        },
        QStringLiteral("Open Force Quit dialog"));

    m_ipc->registerHandler(
        QStringLiteral("appchooser"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            if (args.isEmpty()) return std::unexpected(QStringLiteral("usage: appchooser <filePath> [mimeType]"));
            auto* dlg = ensureDialogs();
            closeAllOverlays(dlg);
            dlg->openAppChooser(activeScreen(), args[0], args.size() >= 2 ? args[1] : QString());
            return QStringLiteral("open");
        },
        QStringLiteral("Open XDG app chooser dialog for a file path"));

    m_ipc->registerHandler(
        QStringLiteral("screenshare"),
        [this](const QStringList&) -> std::expected<QString, QString> {
            auto* dlg = ensureDialogs();
            closeAllOverlays(dlg);
            dlg->openScreenShare(activeScreen());
            return QStringLiteral("open");
        },
        QStringLiteral("Open screen share picker dialog"));

    m_ipc->registerHandler(
        QStringLiteral("confirm"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            if (args.isEmpty()) return std::unexpected(QStringLiteral("usage: confirm <restart|shutdown|logout>"));
            const QString mode = args[0].trimmed().toLower();
            if (mode != QLatin1String("restart") && mode != QLatin1String("shutdown") && mode != QLatin1String("logout")) {
                return std::unexpected(QStringLiteral("unknown confirm action: %1 (expected restart|shutdown|logout)").arg(args[0]));
            }
            handleAction(QStringLiteral("confirm:") + mode);
            return QStringLiteral("open");
        },
        QStringLiteral("Open session confirmation dialog (restart|shutdown|logout)"));

    m_ipc->registerHandler(
        QStringLiteral("action"),
        [this](const QStringList& args) -> std::expected<QString, QString> {
            if (args.isEmpty()) return std::unexpected(QStringLiteral("usage: action <name>"));
            const QString name = args[0].trimmed();
            if (!handleAction(name)) {
                return std::unexpected(QStringLiteral("unknown shell action: %1").arg(name));
            }
            return QStringLiteral("ok");
        },
        QStringLiteral("Trigger a registered shell action by name"));

    m_ipc->registerHandler(
        QStringLiteral("close"),
        [this](const QStringList&) -> std::expected<QString, QString> {
            closeAllOverlays();
            return QStringLiteral("ok");
        },
        QStringLiteral("Close all open shell overlays and plugin surfaces"));
}

void ShellApp::registerPluginIpc() {
    auto pluginHandler = [this](const QStringList& args) -> std::expected<QString, QString> {
        if (!m_plugins) return std::unexpected(QStringLiteral("plugin host unavailable"));
        return m_plugins->handleControlIpc(args);
    };
    m_ipc->registerHandler(QStringLiteral("plugins"), pluginHandler,
                           QStringLiteral("Inspect, enable, disable, reload, configure, and invoke plugins"));
    m_ipc->registerHandler(QStringLiteral("plugin"), pluginHandler,
                           QStringLiteral("Alias for plugins"));
}

void ShellApp::registerLayoutIpc() {
    auto layoutJson = [this]() -> QString {
        return toCompactJson(toJson(m_panelManager->store().layout()));
    };

    m_ipc->registerHandler(
        QStringLiteral("layout"),
        [this, layoutJson](const QStringList& args) -> std::expected<QString, QString> {
            if (!m_panelManager) return std::unexpected(QStringLiteral("panel manager unavailable"));
            auto& store = m_panelManager->store();
            const QString sub = args.isEmpty() ? QStringLiteral("get") : args[0].trimmed().toLower();
            if (sub == QLatin1String("get")) return layoutJson();
            if (sub == QLatin1String("reset")) {
                if (!store.resetToDefault()) return std::unexpected(QStringLiteral("failed to reset layout"));
                return layoutJson();
            }
            if (sub == QLatin1String("set")) {
                if (args.size() < 2) return std::unexpected(QStringLiteral("usage: layout set <json>"));
                const auto obj = parseJsonObjectArgs(args.mid(1));
                if (!obj.has_value()) return std::unexpected(obj.error());
                const auto parsed = parseShellLayoutConfigStrict(*obj);
                if (!parsed.has_value()) return std::unexpected(parsed.error());
                if (!store.setLayout(*parsed)) {
                    return std::unexpected(QStringLiteral("failed to save layout"));
                }
                return layoutJson();
            }
            return std::unexpected(QStringLiteral("usage: layout get|set <json>|reset"));
        },
        QStringLiteral("Inspect, replace, or reset the active shell panel layout"));

    m_ipc->registerHandler(
        QStringLiteral("preset"),
        [this, layoutJson](const QStringList& args) -> std::expected<QString, QString> {
            if (!m_panelManager) return std::unexpected(QStringLiteral("panel manager unavailable"));
            auto& store = m_panelManager->store();
            const QString sub = args.isEmpty() ? QStringLiteral("list") : args[0].trimmed().toLower();
            if (sub == QLatin1String("list")) {
                QJsonArray arr;
                const QString activeId = store.layout().presetId;
                for (const ShellPreset& p : store.availablePresets()) {
                    arr.push_back(QJsonObject{
                        {QStringLiteral("id"), p.id},
                        {QStringLiteral("name"), p.name},
                        {QStringLiteral("description"), p.description},
                        {QStringLiteral("userDefined"), p.userDefined},
                        {QStringLiteral("active"), p.id == activeId},
                        {QStringLiteral("panelCount"), static_cast<int>(p.layout.panels.size())},
                    });
                }
                return toCompactJson(arr);
            }
            if (sub == QLatin1String("apply")) {
                if (args.size() < 2) return std::unexpected(QStringLiteral("usage: preset apply <id>"));
                const auto res = store.applyPreset(args[1].trimmed());
                if (!res.has_value()) return std::unexpected(res.error());
                return layoutJson();
            }
            if (sub == QLatin1String("export")) {
                if (args.size() < 2) return std::unexpected(QStringLiteral("usage: preset export <id> [name]"));
                const QString id = args[1].trimmed();
                const QString name = args.size() >= 3 ? args.mid(2).join(u' ') : id;
                const auto res = store.exportCurrentAsPreset(id, name);
                if (!res.has_value()) return std::unexpected(res.error());
                return toCompactJson(QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("path"), *res}});
            }
            return std::unexpected(QStringLiteral("usage: preset list|apply <id>|export <id> [name]"));
        },
        QStringLiteral("List, apply, or export desktop layout presets"));

    m_ipc->registerHandler(
        QStringLiteral("panel"),
        [this, layoutJson](const QStringList& args) -> std::expected<QString, QString> {
            if (!m_panelManager) return std::unexpected(QStringLiteral("panel manager unavailable"));
            auto& store = m_panelManager->store();
            const QString sub = args.isEmpty() ? QStringLiteral("list") : args[0].trimmed().toLower();
            if (sub == QLatin1String("list")) {
                QJsonArray arr;
                for (const auto& p : store.layout().panels) {
                    QJsonObject item = toJson(p);
                    item.insert(QStringLiteral("usesDock"), p.usesMagnifiedDock());
                    arr.push_back(item);
                }
                return toCompactJson(arr);
            }
            if (sub == QLatin1String("add")) {
                if (args.size() < 2) return std::unexpected(QStringLiteral("usage: panel add <json>"));
                const auto obj = parseJsonObjectArgs(args.mid(1));
                if (!obj.has_value()) return std::unexpected(obj.error());
                const auto parsedPanel = parsePanelConfigStrict(*obj);
                if (!parsedPanel.has_value()) return std::unexpected(parsedPanel.error());
                if (store.layout().findPanel(parsedPanel->id)) {
                    return std::unexpected(QStringLiteral("panel already exists: %1 (use panel set to modify)").arg(parsedPanel->id));
                }
                if (!store.upsertPanel(*parsedPanel)) {
                    return std::unexpected(QStringLiteral("failed to save panel"));
                }
                return layoutJson();
            }
            if (sub == QLatin1String("remove")) {
                if (args.size() < 2) return std::unexpected(QStringLiteral("usage: panel remove <id>"));
                if (!store.removePanel(args[1].trimmed())) {
                    return std::unexpected(QStringLiteral("panel not found: %1").arg(args[1]));
                }
                return layoutJson();
            }
            if (sub == QLatin1String("set")) {
                if (args.size() < 3) {
                    return std::unexpected(QStringLiteral("usage: panel set <id> <key> <value> | <json>"));
                }
                const QString panelId = args[1].trimmed();
                const auto* existing = store.layout().findPanel(panelId);
                if (!existing) return std::unexpected(QStringLiteral("panel not found: %1").arg(panelId));
                static const QSet<QString> kEditableKeys{
                    QStringLiteral("enabled"), QStringLiteral("edge"), QStringLiteral("lengthMode"),
                    QStringLiteral("alignment"), QStringLiteral("thicknessPx"), QStringLiteral("floating"),
                    QStringLiteral("edgeMarginPx"), QStringLiteral("cornerRadiusPx"), QStringLiteral("paddingPx"),
                    QStringLiteral("spacingPx"), QStringLiteral("visibility"), QStringLiteral("opacityMode"),
                    QStringLiteral("keepStyleOnMaximize"), QStringLiteral("exclusiveZone"), QStringLiteral("autoHide"),
                    QStringLiteral("output"), QStringLiteral("start"), QStringLiteral("center"), QStringLiteral("end"),
                };
                static const QSet<QString> kBoolKeys{
                    QStringLiteral("enabled"), QStringLiteral("floating"),
                    QStringLiteral("keepStyleOnMaximize"), QStringLiteral("exclusiveZone"),
                };
                QJsonObject patch;
                const QString arg2 = args[2].trimmed();
                if (arg2.startsWith(u'{')) {
                    const auto parsed = parseJsonObjectArgs(args.mid(2));
                    if (!parsed.has_value()) return std::unexpected(parsed.error());
                    patch = *parsed;
                } else {
                    if (args.size() < 4) {
                        return std::unexpected(QStringLiteral("usage: panel set <id> <key> <value>"));
                    }
                    const QString rawVal = args.mid(3).join(u' ').trimmed();
                    if (kBoolKeys.contains(arg2)) {
                        const QString low = rawVal.toLower();
                        if (low == QLatin1String("true") || low == QLatin1String("1") || low == QLatin1String("on") || low == QLatin1String("yes")) {
                            patch.insert(arg2, true);
                        } else if (low == QLatin1String("false") || low == QLatin1String("0") || low == QLatin1String("off") || low == QLatin1String("no")) {
                            patch.insert(arg2, false);
                        } else {
                            return std::unexpected(QStringLiteral("property '%1' requires a boolean value").arg(arg2));
                        }
                    } else {
                        patch.insert(arg2, QJsonValue::fromVariant(parseConfigValue(rawVal)));
                    }
                }

                QJsonObject obj = toJson(*existing);
                const bool wasFloating = existing->floating;
                for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
                    if (!kEditableKeys.contains(it.key())) {
                        return std::unexpected(QStringLiteral("unknown panel property: %1").arg(it.key()));
                    }
                    obj.insert(it.key(), it.value());
                }
                if (!wasFloating && obj.value(QStringLiteral("floating")).toBool(false)) {
                    if (!patch.contains(QStringLiteral("edgeMarginPx"))
                        && obj.value(QStringLiteral("edgeMarginPx")).toInt(0) == 0) {
                        obj.insert(QStringLiteral("edgeMarginPx"), 6);
                    }
                    if (!patch.contains(QStringLiteral("cornerRadiusPx"))
                        && obj.value(QStringLiteral("cornerRadiusPx")).toInt(0) == 0) {
                        obj.insert(QStringLiteral("cornerRadiusPx"), 12);
                    }
                }
                const auto parsedPanel = parsePanelConfigStrict(obj);
                if (!parsedPanel.has_value()) return std::unexpected(parsedPanel.error());
                if (!store.upsertPanel(*parsedPanel)) {
                    return std::unexpected(QStringLiteral("failed to save panel"));
                }
                return toCompactJson(toJson(*store.layout().findPanel(panelId)));
            }
            return std::unexpected(QStringLiteral("usage: panel list|add <json>|remove <id>|set <id> <key> <value>"));
        },
        QStringLiteral("List, add, remove, or configure individual shell panels"));
}

} // namespace lerp::shell

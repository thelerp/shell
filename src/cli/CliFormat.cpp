#include "cli/CliCommon.hpp"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <unistd.h>
#include <utility>
#include <vector>

namespace lerp::shell::cli {

using namespace Qt::StringLiterals;

void writeOut(FILE* stream, const QString& text) {
    const QByteArray utf8 = text.toUtf8();
    if (!utf8.isEmpty()) {
        (void)std::fwrite(utf8.constData(), 1, static_cast<std::size_t>(utf8.size()), stream);
    }
}

void writeLine(FILE* stream, const QString& text) {
    writeOut(stream, text);
    std::fputc('\n', stream);
}

bool stdoutIsTty() noexcept {
    return ::isatty(STDOUT_FILENO) != 0;
}

bool useAnsiColor() {
    if (!stdoutIsTty()) return false;
    if (!qEnvironmentVariable("NO_COLOR").isEmpty()) return false;
    const QString term = qEnvironmentVariable("TERM");
    return term != u"dumb";
}

QString styled(const QString& text, const char* ansi, bool color) {
    if (!color || !ansi || text.isEmpty()) return text;
    return QString::fromLatin1(ansi) + text + QString::fromLatin1(kAnsiReset);
}

QString encodeJsonString(const QString& s) {
    const QByteArray arr = QJsonDocument(QJsonArray{s}).toJson(QJsonDocument::Compact);
    if (arr.size() < 2) return u"\"\""_s;
    return QString::fromUtf8(arr.sliced(1, arr.size() - 2));
}

namespace {

void appendJsonPretty(QString& out, const QJsonValue& val, int indent, int depth) {
    if (depth > 64) {
        out.append(u"null"_s);
        return;
    }
    switch (val.type()) {
    case QJsonValue::Null:
    case QJsonValue::Undefined:
        out.append(u"null"_s);
        return;
    case QJsonValue::Bool:
        out.append(val.toBool() ? u"true"_s : u"false"_s);
        return;
    case QJsonValue::Double: {
        const double d = val.toDouble();
        if (!std::isfinite(d)) {
            out.append(u"null"_s);
            return;
        }
        if (std::trunc(d) == d && std::abs(d) <= 9007199254740992.0) {
            out.append(QString::number(static_cast<qint64>(d)));
        } else {
            out.append(QString::number(d, 'g', 15));
        }
        return;
    }
    case QJsonValue::String:
        out.append(encodeJsonString(val.toString()));
        return;
    case QJsonValue::Array: {
        const QJsonArray arr = val.toArray();
        if (arr.isEmpty()) {
            out.append(u"[]"_s);
            return;
        }
        out.append(u"[\n"_s);
        const QString childPad(indent + 2, u' ');
        for (qsizetype idx = 0; idx < arr.size(); ++idx) {
            out.append(childPad);
            appendJsonPretty(out, arr[idx], indent + 2, depth + 1);
            if (idx + 1 < arr.size()) out.append(u',');
            out.append(u'\n');
        }
        out.append(QString(indent, u' '));
        out.append(u']');
        return;
    }
    case QJsonValue::Object: {
        const QJsonObject obj = val.toObject();
        if (obj.isEmpty()) {
            out.append(u"{}"_s);
            return;
        }
        const QStringList keys = obj.keys();
        out.append(u"{\n"_s);
        const QString childPad(indent + 2, u' ');
        for (qsizetype idx = 0; idx < keys.size(); ++idx) {
            out.append(childPad);
            out.append(encodeJsonString(keys[idx]));
            out.append(u": "_s);
            appendJsonPretty(out, obj.value(keys[idx]), indent + 2, depth + 1);
            if (idx + 1 < keys.size()) out.append(u',');
            out.append(u'\n');
        }
        out.append(QString(indent, u' '));
        out.append(u'}');
        return;
    }
    }
}

} // namespace

QString formatJsonPretty(const QJsonValue& value) {
    QString out;
    appendJsonPretty(out, value, 0, 0);
    return out;
}

QString formatJsonPretty(const QJsonDocument& doc) {
    if (doc.isObject()) return formatJsonPretty(QJsonValue(doc.object()));
    if (doc.isArray()) return formatJsonPretty(QJsonValue(doc.array()));
    return {};
}

QString formatJsonCompact(const QJsonDocument& doc) {
    return QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
}

QString formatJsonCompact(const QJsonObject& obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

std::optional<QJsonDocument> tryParseJsonDocument(const QString& text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || (trimmed.front() != u'{' && trimmed.front() != u'[')) {
        return std::nullopt;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray())) {
        return std::nullopt;
    }
    return doc;
}

void emitError(OutputMode mode, const QString& message, bool prefixCli) {
    if (mode == OutputMode::Json) {
        const QJsonObject obj{{u"ok"_s, false}, {u"error"_s, message}};
        writeLine(stdout, formatJsonCompact(obj));
        return;
    }
    if (mode == OutputMode::Pretty) {
        const QJsonObject obj{{u"ok"_s, false}, {u"error"_s, message}};
        writeLine(stdout, formatJsonPretty(QJsonValue(obj)));
        return;
    }
    if (prefixCli) {
        writeLine(stderr, QString(u"lerp-shell-ctl: "_s + message));
    } else {
        writeLine(stderr, message);
    }
}

// Table & value formatting helpers (TTY)

void renderTable(const QStringList& headers,
                 const std::vector<std::vector<Cell>>& rows,
                 bool color) {
    const std::size_t colCount = static_cast<std::size_t>(headers.size());
    std::vector<qsizetype> widths(colCount, 0);
    for (std::size_t c = 0; c < colCount; ++c) {
        widths[c] = headers[static_cast<qsizetype>(c)].size();
    }
    for (const auto& row : rows) {
        for (std::size_t c = 0; c < colCount && c < row.size(); ++c) {
            widths[c] = std::max(widths[c], row[c].text.size());
        }
    }

    QString headerLine;
    for (std::size_t c = 0; c < colCount; ++c) {
        const QString h = headers[static_cast<qsizetype>(c)];
        headerLine.append(styled(h, kAnsiBold, color));
        if (c + 1 < colCount) {
            headerLine.append(QString(widths[c] - h.size() + 2, u' '));
        }
    }
    writeLine(stdout, headerLine);

    for (const auto& row : rows) {
        QString line;
        for (std::size_t c = 0; c < colCount; ++c) {
            const Cell cell = c < row.size() ? row[c] : Cell{};
            line.append(styled(cell.text, cell.ansi, color));
            if (c + 1 < colCount) {
                line.append(QString(widths[c] - cell.text.size() + 2, u' '));
            }
        }
        writeLine(stdout, line);
    }
}

QString formatJsonValueCompact(const QJsonValue& val, qsizetype maxLen) {
    QString s;
    switch (val.type()) {
    case QJsonValue::Null:
    case QJsonValue::Undefined:
        s = u"null"_s;
        break;
    case QJsonValue::Bool:
        s = val.toBool() ? u"true"_s : u"false"_s;
        break;
    case QJsonValue::Double: {
        const double d = val.toDouble();
        if (std::isfinite(d) && std::trunc(d) == d && std::abs(d) <= 9007199254740992.0) {
            s = QString::number(static_cast<qint64>(d));
        } else {
            s = QString::number(d, 'g', 12);
        }
        break;
    }
    case QJsonValue::String:
        s = val.toString();
        if (s.isEmpty()) s = u"\"\""_s;
        break;
    case QJsonValue::Array:
        s = QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
        break;
    case QJsonValue::Object:
        s = QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
        break;
    }
    if (maxLen > 3 && s.size() > maxLen) {
        s = s.left(maxLen - 3) + u"..."_s;
    }
    return s;
}

QString formatDurationSeconds(qint64 totalSec) {
    if (totalSec < 0) return u"-"_s;
    const qint64 days = totalSec / 86400;
    const qint64 hours = (totalSec % 86400) / 3600;
    const qint64 mins = (totalSec % 3600) / 60;
    const qint64 secs = totalSec % 60;
    QStringList parts;
    if (days > 0) parts << u"%1d"_s.arg(days);
    if (hours > 0 || !parts.isEmpty()) parts << u"%1h"_s.arg(hours);
    if (mins > 0 || !parts.isEmpty()) parts << u"%1m"_s.arg(mins);
    parts << u"%1s"_s.arg(secs);
    return parts.join(u' ');
}

QString formatKiB(double kib) {
    if (kib < 0.0) return u"-"_s;
    if (kib >= 1024.0 * 1024.0) {
        return u"%1 GiB"_s.arg(kib / (1024.0 * 1024.0), 0, 'f', 2);
    }
    if (kib >= 1024.0) {
        return u"%1 MiB"_s.arg(kib / 1024.0, 0, 'f', 1);
    }
    return u"%1 KiB"_s.arg(static_cast<qint64>(std::llround(kib)));
}

void renderKeyValueSummary(const std::vector<std::pair<QString, Cell>>& rows, bool color) {
    qsizetype labelWidth = 0;
    for (const auto& [label, val] : rows) {
        Q_UNUSED(val);
        labelWidth = std::max(labelWidth, label.size());
    }
    for (const auto& [label, val] : rows) {
        const QString pad(labelWidth - label.size() + 2, u' ');
        writeLine(stdout, styled(label, kAnsiDim, color) + pad + styled(val.text, val.ansi, color));
    }
}

bool renderStatusTty(const QJsonDocument& doc, bool color) {
    if (!doc.isObject()) return false;
    const QJsonObject obj = doc.object();
    std::vector<std::pair<QString, Cell>> rows;

    if (obj.contains(u"pid"_s)) {
        rows.push_back({u"PID"_s, {QString::number(obj.value(u"pid"_s).toInteger()), nullptr}});
    }

    if (obj.contains(u"uptimeSec"_s)) {
        rows.push_back({u"Uptime"_s, {formatDurationSeconds(obj.value(u"uptimeSec"_s).toInteger()), nullptr}});
    } else if (obj.contains(u"uptimeSeconds"_s)) {
        rows.push_back({u"Uptime"_s, {formatDurationSeconds(obj.value(u"uptimeSeconds"_s).toInteger()), nullptr}});
    } else if (obj.contains(u"uptimeMs"_s)) {
        rows.push_back({u"Uptime"_s, {formatDurationSeconds(obj.value(u"uptimeMs"_s).toInteger() / 1000), nullptr}});
    } else if (obj.contains(u"uptime"_s)) {
        const QJsonValue u = obj.value(u"uptime"_s);
        rows.push_back({u"Uptime"_s,
                        {u.isDouble() ? formatDurationSeconds(u.toInteger()) : formatJsonValueCompact(u), nullptr}});
    }

    // Memory RSS / Anon
    const QJsonObject mem = obj.value(u"memory"_s).toObject();
    double rssKiB = -1.0;
    double anonKiB = -1.0;
    if (mem.contains(u"rssKB"_s)) rssKiB = mem.value(u"rssKB"_s).toDouble(-1.0);
    else if (mem.contains(u"rssKiB"_s)) rssKiB = mem.value(u"rssKiB"_s).toDouble(-1.0);
    else if (mem.contains(u"rssMB"_s)) rssKiB = mem.value(u"rssMB"_s).toDouble(-1.0) * 1024.0;
    else if (obj.contains(u"rssKB"_s)) rssKiB = obj.value(u"rssKB"_s).toDouble(-1.0);

    if (mem.contains(u"anonKB"_s)) anonKiB = mem.value(u"anonKB"_s).toDouble(-1.0);
    else if (mem.contains(u"anonKiB"_s)) anonKiB = mem.value(u"anonKiB"_s).toDouble(-1.0);
    else if (mem.contains(u"anonMB"_s)) anonKiB = mem.value(u"anonMB"_s).toDouble(-1.0) * 1024.0;
    else if (obj.contains(u"anonKB"_s)) anonKiB = obj.value(u"anonKB"_s).toDouble(-1.0);

    if (rssKiB >= 0.0) {
        QString memStr = formatKiB(rssKiB) + u" RSS"_s;
        if (anonKiB >= 0.0) {
            memStr += u" ("_s + formatKiB(anonKiB) + u" anon)"_s;
        }
        rows.push_back({u"Memory"_s, {memStr, nullptr}});
    }

    // Appearance & Accent
    const QJsonObject theme = obj.value(u"theme"_s).toObject();
    QString appearance;
    if (obj.value(u"appearance"_s).isString()) appearance = obj.value(u"appearance"_s).toString();
    else if (theme.value(u"appearance"_s).isString()) appearance = theme.value(u"appearance"_s).toString();
    else if (obj.value(u"colorScheme"_s).isString()) appearance = obj.value(u"colorScheme"_s).toString();
    else if (obj.contains(u"dark"_s)) appearance = obj.value(u"dark"_s).toBool() ? u"dark"_s : u"light"_s;
    else if (theme.contains(u"dark"_s)) appearance = theme.value(u"dark"_s).toBool() ? u"dark"_s : u"light"_s;
    if (!appearance.isEmpty()) {
        rows.push_back({u"Appearance"_s, {appearance, nullptr}});
    }

    QString accent;
    if (obj.value(u"accent"_s).isString()) accent = obj.value(u"accent"_s).toString();
    else if (theme.value(u"accent"_s).isString()) accent = theme.value(u"accent"_s).toString();
    if (!accent.isEmpty()) {
        rows.push_back({u"Accent"_s, {accent, kAnsiCyan}});
    }

    // Screens
    if (obj.contains(u"screens"_s)) {
        const QJsonValue sv = obj.value(u"screens"_s);
        if (sv.isArray()) {
            const QJsonArray arr = sv.toArray();
            QStringList names;
            for (const QJsonValue& item : arr) {
                if (item.isString()) {
                    names << item.toString();
                } else if (item.isObject()) {
                    const QJsonObject so = item.toObject();
                    QString desc = so.value(u"name"_s).toString();
                    if (so.contains(u"width"_s) && so.contains(u"height"_s)) {
                        desc += u" %1x%2"_s.arg(so.value(u"width"_s).toInt()).arg(so.value(u"height"_s).toInt());
                    }
                    if (!desc.isEmpty()) names << desc;
                }
            }
            const QString summary = names.isEmpty()
                ? QString::number(arr.size())
                : u"%1 (%2)"_s.arg(arr.size()).arg(names.join(u", "_s));
            rows.push_back({u"Screens"_s, {summary, nullptr}});
        } else {
            rows.push_back({u"Screens"_s, {formatJsonValueCompact(sv), nullptr}});
        }
    }

    // Plugins
    QStringList erroredList;
    if (obj.value(u"plugins"_s).isObject()) {
        const QJsonObject po = obj.value(u"plugins"_s).toObject();
        const int loaded = po.value(u"loaded"_s).toInt(-1);
        const int enabled = po.value(u"enabled"_s).toInt(-1);
        const int total = po.value(u"total"_s).toInt(-1);
        const int unhealthy = po.value(u"unhealthy"_s).toInt(0);
        QStringList parts;
        if (loaded >= 0) parts << u"%1 loaded"_s.arg(loaded);
        if (enabled >= 0) parts << u"%1 enabled"_s.arg(enabled);
        if (total >= 0 && total != enabled) parts << u"%1 total"_s.arg(total);
        parts << u"%1 unhealthy"_s.arg(unhealthy);
        rows.push_back({u"Plugins"_s, {parts.join(u", "_s), unhealthy > 0 ? kAnsiRed : kAnsiGreen}});

        const QJsonArray errs = po.contains(u"errored"_s) ? po.value(u"errored"_s).toArray()
                                                          : po.value(u"errors"_s).toArray();
        for (const QJsonValue& ev : errs) {
            if (ev.isString()) {
                erroredList << ev.toString();
            } else if (ev.isObject()) {
                const QJsonObject eo = ev.toObject();
                const QString eid = eo.value(u"id"_s).toString();
                const QString emsg = eo.value(u"error"_s).toString();
                erroredList << (emsg.isEmpty() ? eid : QString(eid + u": "_s + emsg));
            }
        }
    }

    if (rows.empty()) return false;

    renderKeyValueSummary(rows, color);
    if (!erroredList.isEmpty()) {
        writeLine(stdout, styled(u"Errored plugins:"_s, kAnsiRed, color));
        for (const QString& e : erroredList) {
            writeLine(stdout, u"  • "_s + styled(e, kAnsiRed, color));
        }
    }
    return true;
}

bool renderTargetsTty(const QJsonDocument& doc, bool color) {
    std::vector<std::vector<Cell>> rows;
    auto ingestArray = [&](const QJsonArray& arr) {
        for (const QJsonValue& v : arr) {
            if (v.isString()) {
                rows.push_back({{v.toString(), kAnsiCyan}, {u""_s, nullptr}});
            } else if (v.isObject()) {
                const QJsonObject o = v.toObject();
                QString name = o.value(u"target"_s).toString();
                if (name.isEmpty()) name = o.value(u"name"_s).toString();
                if (name.isEmpty()) name = o.value(u"id"_s).toString();
                QString desc = o.value(u"description"_s).toString();
                if (desc.isEmpty()) desc = o.value(u"desc"_s).toString();
                if (desc.isEmpty()) desc = o.value(u"summary"_s).toString();
                if (desc.isEmpty()) desc = o.value(u"usage"_s).toString();
                rows.push_back({{name, kAnsiCyan}, {desc, nullptr}});
            }
        }
    };

    if (doc.isArray()) {
        ingestArray(doc.array());
    } else if (doc.isObject()) {
        const QJsonObject o = doc.object();
        if (o.value(u"targets"_s).isArray()) {
            ingestArray(o.value(u"targets"_s).toArray());
        } else {
            const QStringList keys = o.keys();
            for (const QString& k : keys) {
                const QJsonValue v = o.value(k);
                const QString desc = v.isString() ? v.toString() : formatJsonValueCompact(v, 80);
                rows.push_back({{k, kAnsiCyan}, {desc, nullptr}});
            }
        }
    }

    if (rows.empty()) return false;
    renderTable({u"TARGET"_s, u"DESCRIPTION"_s}, rows, color);
    return true;
}

bool renderPluginsListTty(const QJsonDocument& doc, bool color) {
    if (!doc.isArray()) return false;
    const QJsonArray arr = doc.array();
    if (arr.isEmpty()) {
        writeLine(stdout, styled(u"No plugins discovered."_s, kAnsiDim, color));
        return true;
    }

    std::vector<std::vector<Cell>> rows;
    rows.reserve(static_cast<std::size_t>(arr.size()));
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) return false;
        const QJsonObject o = v.toObject();
        const QString id = o.value(u"id"_s).toString();
        const QString name = o.value(u"name"_s).toString();
        const bool enabled = o.value(u"enabled"_s).toBool();
        const bool unhealthy = o.value(u"unhealthy"_s).toBool();
        const QString err = o.value(u"error"_s).toString();

        QString stateText;
        const char* stateAnsi = nullptr;
        if (unhealthy) {
            stateText = u"unhealthy"_s;
            stateAnsi = kAnsiRed;
        } else if (!err.isEmpty()) {
            stateText = u"error"_s;
            stateAnsi = kAnsiRed;
        } else if (enabled) {
            stateText = u"enabled"_s;
            stateAnsi = kAnsiGreen;
        } else {
            stateText = u"disabled"_s;
            stateAnsi = kAnsiDim;
        }

        QStringList kinds;
        for (const QJsonValue& kv : o.value(u"kinds"_s).toArray()) {
            kinds << kv.toString();
        }
        const QString kindsText = kinds.isEmpty() ? u"-"_s : kinds.join(u',');

        rows.push_back({
            {id, kAnsiCyan},
            {stateText, stateAnsi},
            {kindsText, nullptr},
            {name, nullptr},
            {err.isEmpty() ? u"-"_s : err, err.isEmpty() ? kAnsiDim : kAnsiRed},
        });
    }

    renderTable({u"ID"_s, u"STATE"_s, u"KINDS"_s, u"NAME"_s, u"ERROR"_s}, rows, color);
    return true;
}

bool renderConfigSectionsTty(const QJsonDocument& doc, bool color) {
    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject o = doc.object();
        if (o.value(u"sections"_s).isArray()) {
            arr = o.value(u"sections"_s).toArray();
        } else {
            const QStringList keys = o.keys();
            if (keys.isEmpty()) return false;
            for (const QString& k : keys) {
                writeLine(stdout, u"  • "_s + styled(k, kAnsiCyan, color));
            }
            return true;
        }
    } else {
        return false;
    }

    if (arr.isEmpty()) return false;
    if (arr.first().isString()) {
        for (const QJsonValue& v : arr) {
            writeLine(stdout, u"  • "_s + styled(v.toString(), kAnsiCyan, color));
        }
        return true;
    }
    if (arr.first().isObject()) {
        std::vector<std::vector<Cell>> rows;
        for (const QJsonValue& v : arr) {
            const QJsonObject o = v.toObject();
            QString name = o.value(u"name"_s).toString();
            if (name.isEmpty()) name = o.value(u"section"_s).toString();
            const qint64 keyCount = o.contains(u"keys"_s) ? o.value(u"keys"_s).toInteger(-1)
                                                          : o.value(u"keyCount"_s).toInteger(-1);
            const qint64 modCount = o.contains(u"modified"_s) ? o.value(u"modified"_s).toInteger(-1)
                                                              : o.value(u"modifiedCount"_s).toInteger(-1);
            rows.push_back({
                {name, kAnsiCyan},
                {keyCount >= 0 ? QString::number(keyCount) : u"-"_s, nullptr},
                {modCount >= 0 ? QString::number(modCount) : u"-"_s, modCount > 0 ? kAnsiYellow : kAnsiDim},
            });
        }
        renderTable({u"SECTION"_s, u"KEYS"_s, u"MODIFIED"_s}, rows, color);
        return true;
    }
    return false;
}

namespace {

bool appendSchemaFieldRow(const QString& fallbackKey,
                          const QJsonObject& field,
                          std::vector<std::vector<Cell>>& rows) {
    if (!field.contains(u"type"_s) && !field.contains(u"default"_s) && !field.contains(u"value"_s)) {
        return false;
    }
    QString key = field.value(u"key"_s).toString();
    if (key.isEmpty()) key = field.value(u"name"_s).toString();
    if (key.isEmpty()) key = fallbackKey;
    const QString type = field.value(u"type"_s).toString(u"-"_s);
    const QString val = field.contains(u"value"_s) ? formatJsonValueCompact(field.value(u"value"_s), 36) : u"-"_s;
    const QString def = field.contains(u"default"_s) ? formatJsonValueCompact(field.value(u"default"_s), 36) : u"-"_s;
    const bool mod = field.value(u"modified"_s).toBool(
        field.contains(u"value"_s) && field.contains(u"default"_s)
        && field.value(u"value"_s) != field.value(u"default"_s));

    rows.push_back({
        {key, kAnsiCyan},
        {type, kAnsiDim},
        {val, mod ? kAnsiYellow : nullptr},
        {def, kAnsiDim},
        {mod ? u"*"_s : u"-"_s, mod ? kAnsiYellow : kAnsiDim},
    });
    return true;
}

bool extractSchemaRows(const QJsonValue& node, std::vector<std::vector<Cell>>& rows) {
    if (node.isArray()) {
        for (const QJsonValue& item : node.toArray()) {
            if (!item.isObject()) return false;
            if (!appendSchemaFieldRow({}, item.toObject(), rows)) return false;
        }
        return !rows.empty();
    }
    if (node.isObject()) {
        const QJsonObject obj = node.toObject();
        if (obj.value(u"keys"_s).isArray()) return extractSchemaRows(obj.value(u"keys"_s), rows);
        if (obj.value(u"fields"_s).isArray()) return extractSchemaRows(obj.value(u"fields"_s), rows);
        if (obj.value(u"keys"_s).isObject()) return extractSchemaRows(obj.value(u"keys"_s), rows);
        if (obj.value(u"fields"_s).isObject()) return extractSchemaRows(obj.value(u"fields"_s), rows);
        const QStringList keys = obj.keys();
        for (const QString& k : keys) {
            const QJsonValue v = obj.value(k);
            if (!v.isObject()) return false;
            if (!appendSchemaFieldRow(k, v.toObject(), rows)) return false;
        }
        return !rows.empty();
    }
    return false;
}

} // namespace

bool renderConfigSchemaTty(const QJsonDocument& doc, bool color) {
    const QJsonValue root = doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(doc.array());
    std::vector<std::vector<Cell>> singleRows;
    if (extractSchemaRows(root, singleRows)) {
        renderTable({u"KEY"_s, u"TYPE"_s, u"VALUE"_s, u"DEFAULT"_s, u"MODIFIED"_s}, singleRows, color);
        return true;
    }

    // Multi-section schema object: { "<section>": ... } or { "sections": { "<section>": ... } }
    if (doc.isObject()) {
        QJsonObject map = doc.object();
        if (map.value(u"sections"_s).isObject()) {
            map = map.value(u"sections"_s).toObject();
        }
        const QStringList sections = map.keys();
        bool renderedAny = false;
        for (const QString& sec : sections) {
            std::vector<std::vector<Cell>> secRows;
            if (!extractSchemaRows(map.value(sec), secRows)) continue;
            if (renderedAny) writeLine(stdout, {});
            writeLine(stdout, styled(QString(u'[' + sec + u']'), kAnsiBold, color));
            renderTable({u"KEY"_s, u"TYPE"_s, u"VALUE"_s, u"DEFAULT"_s, u"MODIFIED"_s}, secRows, color);
            renderedAny = true;
        }
        return renderedAny;
    }
    return false;
}

bool renderConfigDiffTty(const QJsonDocument& doc, bool color) {
    std::vector<std::vector<Cell>> rows;

    auto addEntry = [&](const QString& path, const QJsonValue& defVal, const QJsonValue& curVal) {
        const QString defStr = formatJsonValueCompact(defVal, 36);
        const QString curStr = formatJsonValueCompact(curVal, 36);
        rows.push_back({
            {path, kAnsiCyan},
            {QString(defStr + u" -> "_s + curStr), kAnsiYellow},
        });
    };

    auto ingestArray = [&](const QJsonArray& arr) -> bool {
        for (const QJsonValue& v : arr) {
            if (!v.isObject()) return false;
            const QJsonObject o = v.toObject();
            QString path = o.value(u"path"_s).toString();
            if (path.isEmpty()) {
                const QString sec = o.value(u"section"_s).toString();
                const QString key = o.value(u"key"_s).toString();
                path = sec.isEmpty() ? key : QString(sec + u'.' + key);
            }
            if (path.isEmpty()) return false;
            addEntry(path, o.value(u"default"_s), o.value(u"value"_s));
        }
        return true;
    };

    if (doc.isArray()) {
        if (!ingestArray(doc.array())) return false;
    } else if (doc.isObject()) {
        QJsonObject obj = doc.object();
        if (obj.value(u"diff"_s).isArray()) {
            if (!ingestArray(obj.value(u"diff"_s).toArray())) return false;
        } else if (obj.value(u"changes"_s).isArray()) {
            if (!ingestArray(obj.value(u"changes"_s).toArray())) return false;
        } else {
            if (obj.value(u"diff"_s).isObject()) obj = obj.value(u"diff"_s).toObject();
            const QStringList outerKeys = obj.keys();
            for (const QString& okKey : outerKeys) {
                const QJsonValue ov = obj.value(okKey);
                if (!ov.isObject()) return false;
                const QJsonObject inner = ov.toObject();
                if (inner.contains(u"value"_s) && inner.contains(u"default"_s)) {
                    addEntry(okKey, inner.value(u"default"_s), inner.value(u"value"_s));
                } else {
                    const QStringList innerKeys = inner.keys();
                    for (const QString& ik : innerKeys) {
                        const QJsonValue iv = inner.value(ik);
                        if (!iv.isObject()) return false;
                        const QJsonObject leaf = iv.toObject();
                        if (!leaf.contains(u"value"_s) && !leaf.contains(u"default"_s)) return false;
                        addEntry(QString(okKey + u'.' + ik), leaf.value(u"default"_s), leaf.value(u"value"_s));
                    }
                }
            }
        }
    } else {
        return false;
    }

    if (rows.empty()) {
        writeLine(stdout, styled(u"No modified settings (all values match defaults)."_s, kAnsiDim, color));
        return true;
    }

    renderTable({u"SECTION.KEY"_s, u"DEFAULT -> VALUE"_s}, rows, color);
    return true;
}

void emitIpcSuccess(OutputMode mode, const QStringList& cmdArgs, const QString& payload) {
    if (mode == OutputMode::Raw) {
        if (!payload.isEmpty()) writeLine(stdout, payload);
        return;
    }

    if (mode == OutputMode::Json) {
        if (const auto doc = tryParseJsonDocument(payload)) {
            writeLine(stdout, formatJsonCompact(*doc));
        } else if (payload.isEmpty()) {
            writeLine(stdout, formatJsonCompact(QJsonObject{{u"ok"_s, true}}));
        } else {
            writeLine(stdout, formatJsonCompact(QJsonObject{{u"ok"_s, true}, {u"result"_s, payload}}));
        }
        return;
    }

    if (mode == OutputMode::Pretty) {
        if (const auto doc = tryParseJsonDocument(payload)) {
            writeLine(stdout, formatJsonPretty(*doc));
        } else if (!payload.isEmpty()) {
            writeLine(stdout, payload);
        }
        return;
    }

    // OutputMode::Auto: exact raw payload when not a TTY (100% legacy script compatibility).
    if (!stdoutIsTty()) {
        if (!payload.isEmpty()) writeLine(stdout, payload);
        return;
    }

    if (payload.isEmpty()) return;

    const auto doc = tryParseJsonDocument(payload);
    if (!doc) {
        writeLine(stdout, payload);
        return;
    }

    const bool color = useAnsiColor();
    const QString cmd0 = cmdArgs.value(0).toLower();
    const QString cmd1 = cmdArgs.value(1).toLower();

    bool rendered = false;
    if (cmd0 == u"status") {
        rendered = renderStatusTty(*doc, color);
    } else if (cmd0 == u"targets") {
        rendered = renderTargetsTty(*doc, color);
    } else if ((cmd0 == u"plugins" || cmd0 == u"plugin") && cmd1 == u"list") {
        rendered = renderPluginsListTty(*doc, color);
    } else if (cmd0 == u"config" && cmd1 == u"sections") {
        rendered = renderConfigSectionsTty(*doc, color);
    } else if (cmd0 == u"config" && cmd1 == u"schema") {
        rendered = renderConfigSchemaTty(*doc, color);
    } else if (cmd0 == u"config" && cmd1 == u"diff") {
        rendered = renderConfigDiffTty(*doc, color);
    }

    if (!rendered) {
        writeLine(stdout, formatJsonPretty(*doc));
    }
}

} // namespace lerp::shell::cli

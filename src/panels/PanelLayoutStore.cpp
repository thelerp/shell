#include "panels/PanelLayoutStore.hpp"

#include "platform/ShellSystemUtils.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>

namespace lerp::shell {

using namespace Qt::StringLiterals;

namespace {

bool isValidPresetSlug(const QString& id) {
    static const QRegularExpression re(uR"(^[a-z0-9][a-z0-9._-]{0,63}$)"_s);
    return re.match(id).hasMatch();
}

} // namespace

PanelLayoutStore::PanelLayoutStore(QObject* parent)
    : QObject(parent), m_layoutFile(this) {
    initDefaultPaths();
    m_layout = makeDefaultLerpPreset().layout;
    connect(&m_layoutFile, &WatchedJsonFile::externalChanged, this, &PanelLayoutStore::reloadFromDisk);
}

void PanelLayoutStore::initDefaultPaths() {
    const QString cfgRoot = sys::xdgConfigHome();
    m_layoutFile.setPath(cfgRoot + u"/lerp/shell-layout.json"_s, 400);
    m_userPresetDir = cfgRoot + u"/lerp/presets"_s;

    m_systemPresetDirs.clear();
    m_systemPresetDirs.push_back(u"/usr/share/lerp/presets"_s);
    m_systemPresetDirs.push_back(u"/opt/lerp/current/share/lerp/presets"_s);
    if (const QString appDir = QCoreApplication::applicationDirPath(); !appDir.isEmpty()) {
        m_systemPresetDirs.push_back(QDir::cleanPath(appDir + u"/../share/lerp/presets"_s));
    }
}

void PanelLayoutStore::setPaths(const QString& layoutFilePath,
                                const QStringList& systemPresetDirs,
                                const QString& userPresetDir) {
    m_layoutFile.setPath(layoutFilePath, 400);
    m_systemPresetDirs = systemPresetDirs;
    m_userPresetDir = userPresetDir;
}

void PanelLayoutStore::reloadFromDisk() {
    if (!m_layoutFile.exists()) return;
    const ShellLayoutConfig prev = m_layout;
    if (load() && m_layout != prev) emit layoutChanged();
}

bool PanelLayoutStore::load() {
    if (!m_layoutFile.exists()) {
        m_layout = makeDefaultLerpPreset().layout;
        return true;
    }
    bool ok = false;
    const QJsonObject obj = m_layoutFile.readObject(&ok);
    if (!ok) return false;
    const auto parsed = parseShellLayoutConfigStrict(obj);
    if (!parsed.has_value()) {
        qWarning() << "[panels] ignoring invalid layout file:" << parsed.error();
        return false;
    }
    m_layout = *parsed;
    return true;
}

bool PanelLayoutStore::save() {
    return m_layoutFile.write(QJsonDocument(toJson(m_layout)));
}

void PanelLayoutStore::loadPresetsFromDir(const QString& dirPath,
                                          bool userDefined,
                                          QVector<ShellPreset>& out) const {
    const QDir dir(dirPath);
    if (!dir.exists()) return;
    for (const QFileInfo& fi : dir.entryInfoList({u"*.json"_s}, QDir::Files | QDir::Readable, QDir::Name)) {
        bool ok = false;
        const QJsonObject obj = readJsonObjectFile(fi.absoluteFilePath(), &ok);
        if (!ok) continue;
        auto parsed = shellPresetFromJson(obj, userDefined, fi.absoluteFilePath());
        if (!parsed.has_value()) continue;

        auto it = std::find_if(out.begin(), out.end(), [&](const ShellPreset& p) { return p.id == parsed->id; });
        if (it != out.end()) *it = std::move(*parsed);
        else out.push_back(std::move(*parsed));
    }
}

QVector<ShellPreset> PanelLayoutStore::availablePresets() const {
    QVector<ShellPreset> out = {makeDefaultLerpPreset()};
    for (const QString& sysDir : m_systemPresetDirs) loadPresetsFromDir(sysDir, false, out);
    loadPresetsFromDir(m_userPresetDir, true, out);
    return out;
}

std::optional<ShellPreset> PanelLayoutStore::findPreset(QStringView presetId) const {
    for (const auto& p : availablePresets()) {
        if (p.id == presetId) return p;
    }
    return std::nullopt;
}

bool PanelLayoutStore::setLayout(ShellLayoutConfig next) {
    next.normalize();
    if (next == m_layout) return true;
    ShellLayoutConfig prev = std::move(m_layout);
    m_layout = std::move(next);
    if (!save()) {
        m_layout = std::move(prev);
        return false;
    }
    emit layoutChanged();
    return true;
}

bool PanelLayoutStore::resetToDefault() {
    ShellLayoutConfig def = makeDefaultLerpPreset().layout;
    def.normalize();
    const bool changed = (def != m_layout);
    ShellLayoutConfig prev = std::move(m_layout);
    m_layout = std::move(def);
    // Always write on explicit reset so corrupt persisted layouts get repaired on disk.
    if (!save()) {
        m_layout = std::move(prev);
        return false;
    }
    if (changed) emit layoutChanged();
    return true;
}

bool PanelLayoutStore::upsertPanel(PanelConfig panel) {
    panel.normalize();
    ShellLayoutConfig next = m_layout;
    if (auto* existing = next.findPanel(panel.id)) *existing = std::move(panel);
    else next.panels.push_back(std::move(panel));
    next.presetId = u"custom"_s;
    return setLayout(std::move(next));
}

bool PanelLayoutStore::removePanel(QStringView panelId) {
    ShellLayoutConfig next = m_layout;
    const auto removed = next.panels.removeIf([&](const PanelConfig& p) { return p.id == panelId; });
    if (removed == 0) return false;
    next.presetId = u"custom"_s;
    return setLayout(std::move(next));
}

std::expected<void, QString> PanelLayoutStore::applyPreset(QStringView presetId) {
    const auto preset = findPreset(presetId);
    if (!preset.has_value()) {
        return std::unexpected(u"unknown preset: %1"_s.arg(presetId.toString()));
    }
    if (!setLayout(preset->layout)) {
        return std::unexpected(u"failed to save layout for preset %1"_s.arg(preset->id));
    }
    return {};
}

std::expected<QString, QString> PanelLayoutStore::exportCurrentAsPreset(const QString& id,
                                                                        const QString& name,
                                                                        const QString& description) {
    const QString slug = id.trimmed().toLower();
    if (!isValidPresetSlug(slug)) {
        return std::unexpected(u"invalid preset id '%1' (use [a-z0-9._-])"_s.arg(id));
    }

    ShellPreset preset;
    preset.id = slug;
    preset.name = name.trimmed().isEmpty() ? slug : name.trimmed();
    preset.description = description.trimmed();
    preset.userDefined = true;
    preset.layout = m_layout;
    preset.layout.presetId = slug;

    const QString target = m_userPresetDir + u'/' + slug + u".json"_s;
    if (!writeJsonAtomic(target, QJsonDocument(toJson(preset)))) {
        return std::unexpected(u"failed to write preset %1"_s.arg(target));
    }
    return target;
}

} // namespace lerp::shell

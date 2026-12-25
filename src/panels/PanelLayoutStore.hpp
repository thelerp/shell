#pragma once

#include "panels/PanelConfig.hpp"
#include "platform/WatchedJsonFile.hpp"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <expected>

namespace lerp::shell {

class PanelLayoutStore final : public QObject {
    Q_OBJECT

public:
    explicit PanelLayoutStore(QObject* parent = nullptr);

    void setPaths(const QString& layoutFilePath,
                  const QStringList& systemPresetDirs,
                  const QString& userPresetDir);

    bool load();
    bool save();

    [[nodiscard]] const ShellLayoutConfig& layout() const noexcept { return m_layout; }
    [[nodiscard]] QVector<ShellPreset> availablePresets() const;
    [[nodiscard]] std::optional<ShellPreset> findPreset(QStringView presetId) const;

    bool setLayout(ShellLayoutConfig next);
    bool resetToDefault();
    bool upsertPanel(PanelConfig panel);
    bool removePanel(QStringView panelId);

    std::expected<void, QString> applyPreset(QStringView presetId);
    std::expected<QString, QString> exportCurrentAsPreset(const QString& id,
                                                          const QString& name,
                                                          const QString& description = {});

signals:
    void layoutChanged();

private:
    void initDefaultPaths();
    void reloadFromDisk();
    void loadPresetsFromDir(const QString& dirPath, bool userDefined, QVector<ShellPreset>& out) const;

    QStringList m_systemPresetDirs;
    QString m_userPresetDir;
    ShellLayoutConfig m_layout;
    WatchedJsonFile m_layoutFile;
};

} // namespace lerp::shell

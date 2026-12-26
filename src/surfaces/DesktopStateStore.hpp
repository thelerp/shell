#pragma once

#include "platform/WatchedJsonFile.hpp"

#include <QHash>
#include <QObject>
#include <QPointF>
#include <QString>
#include <QStringList>

namespace lerp::shell {

// Single shared owner of desktop icon positions, folder tag colors, and folder glyphs
// across all outputs. Prevents per-monitor DesktopWindow instances from racing on the
// shared ~/.config/lerp/desktop*.json files.
class DesktopStateStore final : public QObject {
    Q_OBJECT

public:
    explicit DesktopStateStore(QObject* parent = nullptr);

    void loadAll();

    [[nodiscard]] const QHash<QString, QPointF>& places() const noexcept { return m_places; }
    [[nodiscard]] const QHash<QString, QString>& folderColors() const noexcept { return m_folderColors; }
    [[nodiscard]] const QHash<QString, QString>& folderGlyphs() const noexcept { return m_folderGlyphs; }

    void updatePlaces(const QHash<QString, QPointF>& updates);
    void renameEntry(const QString& oldPath, const QString& newPath,
                     const QString& oldFileName, const QString& newFileName);
    void setFolderColors(const QStringList& dirs, const QString& colorName);
    void setFolderGlyphs(const QStringList& dirs, const QString& glyphValue);

signals:
    void placesChanged();
    void colorsChanged();
    void glyphsChanged();

private:
    void loadPlaces();
    void savePlaces();
    void loadFolderColors();
    void saveFolderColors();
    void loadFolderGlyphs();
    void saveFolderGlyphs();

    WatchedJsonFile m_placesFile;
    WatchedJsonFile m_colorsFile;
    WatchedJsonFile m_glyphsFile;

    QHash<QString, QPointF> m_places;
    QHash<QString, QString> m_folderColors;
    QHash<QString, QString> m_folderGlyphs;
};

} // namespace lerp::shell

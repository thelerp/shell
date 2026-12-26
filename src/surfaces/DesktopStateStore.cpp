#include "surfaces/DesktopStateStore.hpp"

#include "platform/ShellSystemUtils.hpp"

#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPair>
#include <QVector>

#include <cmath>
#include <limits>

namespace lerp::shell {

namespace {
constexpr int kWriteGuardMs = 450;
} // namespace

DesktopStateStore::DesktopStateStore(QObject* parent)
    : QObject(parent), m_placesFile(this), m_colorsFile(this), m_glyphsFile(this) {
    const QString lerpCfg = sys::xdgConfigHome() + QStringLiteral("/lerp");
    m_placesFile.setPath(lerpCfg + QStringLiteral("/desktop.json"), kWriteGuardMs);
    m_colorsFile.setPath(lerpCfg + QStringLiteral("/desktop-colors.json"), kWriteGuardMs);
    m_glyphsFile.setPath(lerpCfg + QStringLiteral("/desktop-glyphs.json"), kWriteGuardMs);

    connect(&m_placesFile, &WatchedJsonFile::externalChanged, this, [this]() {
        loadPlaces();
        emit placesChanged();
    });
    connect(&m_colorsFile, &WatchedJsonFile::externalChanged, this, [this]() {
        loadFolderColors();
        emit colorsChanged();
    });
    connect(&m_glyphsFile, &WatchedJsonFile::externalChanged, this, [this]() {
        loadFolderGlyphs();
        emit glyphsChanged();
    });

    loadAll();
}

void DesktopStateStore::loadAll() {
    loadPlaces();
    loadFolderColors();
    loadFolderGlyphs();
}

void DesktopStateStore::loadPlaces() {
    if (!m_placesFile.exists()) {
        m_places.clear();
        return;
    }
    bool ok = false;
    const QJsonObject obj = m_placesFile.readObject(&ok);
    if (!ok) return;
    QHash<QString, QPointF> next;
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (!it.value().isObject()) continue;
        const QJsonObject pt = it.value().toObject();
        const double x = pt.value(QStringLiteral("x")).toDouble(std::numeric_limits<double>::quiet_NaN());
        const double y = pt.value(QStringLiteral("y")).toDouble(std::numeric_limits<double>::quiet_NaN());
        if (std::isfinite(x) && std::isfinite(y)) {
            next.insert(it.key(), QPointF(x, y));
        }
    }
    m_places = std::move(next);
}

void DesktopStateStore::savePlaces() {
    QJsonObject obj;
    for (auto it = m_places.constBegin(); it != m_places.constEnd(); ++it) {
        obj.insert(it.key(), QJsonObject{
            {QStringLiteral("x"), it->x()},
            {QStringLiteral("y"), it->y()},
        });
    }
    if (!m_placesFile.write(QJsonDocument(obj), QJsonDocument::Indented)) {
        qWarning() << "[desktop] failed to save desktop.json";
    }
}

void DesktopStateStore::loadFolderColors() {
    if (!m_colorsFile.exists()) {
        m_folderColors.clear();
        return;
    }
    bool ok = false;
    const QJsonObject obj = m_colorsFile.readObject(&ok);
    if (!ok) return;
    QHash<QString, QString> next;
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString val = it.value().toString().trimmed();
        if (!val.isEmpty() && val != QLatin1StringView("none")) {
            next.insert(it.key(), val);
        }
    }
    m_folderColors = std::move(next);
}

void DesktopStateStore::saveFolderColors() {
    QJsonObject obj;
    for (auto it = m_folderColors.constBegin(); it != m_folderColors.constEnd(); ++it) {
        obj.insert(it.key(), it.value());
    }
    if (!m_colorsFile.write(QJsonDocument(obj), QJsonDocument::Compact)) {
        qWarning() << "[desktop] failed to save desktop-colors.json";
    }
}

void DesktopStateStore::loadFolderGlyphs() {
    if (!m_glyphsFile.exists()) {
        m_folderGlyphs.clear();
        return;
    }
    bool ok = false;
    const QJsonObject obj = m_glyphsFile.readObject(&ok);
    if (!ok) return;
    QHash<QString, QString> next;
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString val = it.value().toString().trimmed();
        if (!val.isEmpty()) {
            next.insert(it.key(), val);
        }
    }
    m_folderGlyphs = std::move(next);
}

void DesktopStateStore::saveFolderGlyphs() {
    QJsonObject obj;
    for (auto it = m_folderGlyphs.constBegin(); it != m_folderGlyphs.constEnd(); ++it) {
        obj.insert(it.key(), it.value());
    }
    if (!m_glyphsFile.write(QJsonDocument(obj), QJsonDocument::Compact)) {
        qWarning() << "[desktop] failed to save desktop-glyphs.json";
    }
}

void DesktopStateStore::updatePlaces(const QHash<QString, QPointF>& updates) {
    if (updates.isEmpty()) return;
    for (auto it = updates.constBegin(); it != updates.constEnd(); ++it) {
        m_places.insert(it.key(), it.value());
    }
    savePlaces();
    emit placesChanged();
}

void DesktopStateStore::renameEntry(const QString& oldPath, const QString& newPath,
                                    const QString& oldFileName, const QString& newFileName) {
    bool placesMoved = false;
    const QString oldSuffix = QStringLiteral("::") + oldFileName;
    QVector<QPair<QString, QPointF>> movedPlaces;
    for (auto it = m_places.begin(); it != m_places.end();) {
        if (it.key().endsWith(oldSuffix)) {
            const QString prefix = it.key().left(it.key().size() - oldSuffix.size());
            movedPlaces.push_back({prefix + QStringLiteral("::") + newFileName, it.value()});
            it = m_places.erase(it);
            placesMoved = true;
        } else {
            ++it;
        }
    }
    for (const auto& [k, pt] : movedPlaces) m_places.insert(k, pt);
    if (placesMoved) {
        savePlaces();
        emit placesChanged();
    }

    if (!oldPath.isEmpty() && !newPath.isEmpty() && m_folderColors.contains(oldPath)) {
        const QString c = m_folderColors.take(oldPath);
        m_folderColors.insert(newPath, c);
        saveFolderColors();
        emit colorsChanged();
    }
    if (!oldPath.isEmpty() && !newPath.isEmpty() && m_folderGlyphs.contains(oldPath)) {
        const QString g = m_folderGlyphs.take(oldPath);
        m_folderGlyphs.insert(newPath, g);
        saveFolderGlyphs();
        emit glyphsChanged();
    }
}

void DesktopStateStore::setFolderColors(const QStringList& dirs, const QString& colorName) {
    if (dirs.isEmpty()) return;
    const bool clear = colorName.isEmpty() || colorName == QLatin1StringView("none");
    for (const QString& d : dirs) {
        if (clear) m_folderColors.remove(d);
        else m_folderColors.insert(d, colorName);
    }
    saveFolderColors();
    emit colorsChanged();
}

void DesktopStateStore::setFolderGlyphs(const QStringList& dirs, const QString& glyphValue) {
    if (dirs.isEmpty()) return;
    for (const QString& d : dirs) {
        if (glyphValue.isEmpty()) m_folderGlyphs.remove(d);
        else m_folderGlyphs.insert(d, glyphValue);
    }
    saveFolderGlyphs();
    emit glyphsChanged();
}

} // namespace lerp::shell

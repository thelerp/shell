#include "platform/WatchedJsonFile.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <sys/stat.h>

namespace lerp::shell {

QJsonDocument readJsonFile(const QString& path, bool* ok) {
    if (ok) *ok = false;
    if (path.isEmpty()) return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError) return {};
    if (ok) *ok = true;
    return doc;
}

QJsonObject readJsonObjectFile(const QString& path, bool* ok) {
    bool parsed = false;
    const QJsonDocument doc = readJsonFile(path, &parsed);
    if (!parsed || !doc.isObject()) {
        if (ok) *ok = false;
        return {};
    }
    if (ok) *ok = true;
    return doc.object();
}

bool writeJsonAtomic(const QString& path,
                     const QJsonDocument& doc,
                     QJsonDocument::JsonFormat format,
                     bool ownerOnly) {
    if (path.isEmpty()) return false;
    const QString dir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dir)) return false;
    constexpr auto ownerRw = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    if (ownerOnly && !QFile::setPermissions(dir, ownerRw | QFileDevice::ExeOwner)) return false;

    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (ownerOnly && !out.setPermissions(ownerRw)) {
        out.cancelWriting();
        return false;
    }
    const QByteArray bytes = doc.toJson(format);
    if (out.write(bytes) != bytes.size()) {
        out.cancelWriting();
        return false;
    }
    return out.commit();
}

WatchedJsonFile::WatchedJsonFile(QObject* parent)
    : QObject(parent) {
    m_writeGuard.setSingleShot(true);
    connect(&m_writeGuard, &QTimer::timeout, this, [this]() {
        m_selfWriting = false;
        if (m_reloadPending) {
            m_reloadPending = false;
            onWatchedChange();
        }
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this](const QString&) { onWatchedChange(); });
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString&) { onWatchedChange(); });
}

void WatchedJsonFile::setPath(const QString& path, int writeGuardMs) {
    m_path = path.isEmpty() ? QString() : QDir::cleanPath(path);
    m_writeGuard.setInterval(std::max(50, writeGuardMs));
    m_lastFp = currentFingerprint();
    rearmWatch();
}

bool WatchedJsonFile::exists() const {
    return !m_path.isEmpty() && QFileInfo::exists(m_path);
}

QJsonDocument WatchedJsonFile::read(bool* ok) {
    m_lastFp = currentFingerprint();
    rearmWatch();
    return readJsonFile(m_path, ok);
}

QJsonObject WatchedJsonFile::readObject(bool* ok) {
    m_lastFp = currentFingerprint();
    rearmWatch();
    return readJsonObjectFile(m_path, ok);
}

bool WatchedJsonFile::write(const QJsonDocument& doc, QJsonDocument::JsonFormat format, bool ownerOnly) {
    m_selfWriting = true;
    m_reloadPending = false;
    m_writeGuard.start();
    const bool ok = writeJsonAtomic(m_path, doc, format, ownerOnly);
    m_lastFp = currentFingerprint();
    rearmWatch();
    return ok;
}

WatchedJsonFile::Fingerprint WatchedJsonFile::currentFingerprint() const {
    if (m_path.isEmpty()) return {};
    const QByteArray encoded = QFile::encodeName(m_path);
    struct stat st {};
    if (::stat(encoded.constData(), &st) != 0) return {};
    return {
        true,
        static_cast<std::uint64_t>(st.st_dev),
        static_cast<std::uint64_t>(st.st_ino),
        static_cast<qint64>(st.st_mtim.tv_sec),
        static_cast<qint64>(st.st_mtim.tv_nsec),
        static_cast<qint64>(st.st_size),
    };
}

void WatchedJsonFile::rearmWatch() {
    if (!m_watcher.files().isEmpty()) m_watcher.removePaths(m_watcher.files());
    if (!m_watcher.directories().isEmpty()) m_watcher.removePaths(m_watcher.directories());
    if (m_path.isEmpty()) return;
    const QFileInfo fi(m_path);
    if (fi.dir().exists()) {
        m_watcher.addPath(fi.absolutePath());
    } else {
        // Walk up parent paths lexically (QDir::cdUp() fails when intermediate
        // directories do not exist yet) until an existing ancestor directory is found.
        QString cur = fi.absolutePath();
        while (!cur.isEmpty() && !QFileInfo(cur).isDir()) {
            const QString parent = QFileInfo(cur).absolutePath();
            if (parent == cur) break;
            cur = parent;
        }
        if (!cur.isEmpty() && QFileInfo(cur).isDir()) m_watcher.addPath(cur);
    }
    if (fi.exists()) m_watcher.addPath(fi.absoluteFilePath());
}

void WatchedJsonFile::onWatchedChange() {
    rearmWatch();
    const Fingerprint next = currentFingerprint();
    if (next == m_lastFp) return;
    if (m_selfWriting) {
        m_reloadPending = true;
        return;
    }
    m_lastFp = next;
    emit externalChanged();
}

} // namespace lerp::shell

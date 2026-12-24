#pragma once

#include <QFileSystemWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

#include <cstdint>

namespace lerp::shell {

[[nodiscard]] QJsonDocument readJsonFile(const QString& path, bool* ok = nullptr);
[[nodiscard]] QJsonObject readJsonObjectFile(const QString& path, bool* ok = nullptr);

bool writeJsonAtomic(const QString& path,
                     const QJsonDocument& doc,
                     QJsonDocument::JsonFormat format = QJsonDocument::Indented,
                     bool ownerOnly = false);

// Watches a JSON file across atomic renames while suppressing self-write echo via a
// write-guard window and coalescing external edits that arrive during the guard.
class WatchedJsonFile final : public QObject {
    Q_OBJECT

public:
    explicit WatchedJsonFile(QObject* parent = nullptr);

    void setPath(const QString& path, int writeGuardMs = 450);
    [[nodiscard]] const QString& path() const noexcept { return m_path; }
    [[nodiscard]] bool exists() const;

    [[nodiscard]] QJsonDocument read(bool* ok = nullptr);
    [[nodiscard]] QJsonObject readObject(bool* ok = nullptr);
    bool write(const QJsonDocument& doc,
               QJsonDocument::JsonFormat format = QJsonDocument::Indented,
               bool ownerOnly = false);

signals:
    void externalChanged();

private:
    struct Fingerprint {
        bool exists = false;
        std::uint64_t dev = 0;
        std::uint64_t ino = 0;
        qint64 mtimeSec = 0;
        qint64 mtimeNsec = 0;
        qint64 size = 0;
        bool operator==(const Fingerprint&) const = default;
    };

    [[nodiscard]] Fingerprint currentFingerprint() const;
    void rearmWatch();
    void onWatchedChange();

    QString m_path;
    QFileSystemWatcher m_watcher;
    QTimer m_writeGuard;
    Fingerprint m_lastFp;
    bool m_selfWriting = false;
    bool m_reloadPending = false;
};

} // namespace lerp::shell

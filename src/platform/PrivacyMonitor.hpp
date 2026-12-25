#pragma once

#include <QByteArray>
#include <QColor>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

class QProcess;

namespace lerp::shell {

class PrivacyMonitor : public QObject {
    Q_OBJECT

public:
    struct Snapshot {
        QStringList micApps;
        QStringList camApps;
        QStringList shareApps;

        bool operator==(const Snapshot&) const = default;
    };

    static constexpr int kPollIntervalMs = 3000;
    static inline const QColor kMicColor = QColor::fromRgb(0xFF9F0A);
    static inline const QColor kCamColor = QColor::fromRgb(0x30D158);
    static inline const QColor kShareColor = QColor::fromRgb(0xBF5AF2);

    explicit PrivacyMonitor(QObject* parent = nullptr);
    ~PrivacyMonitor() override;

    void start();
    void stop();
    void refresh();
    [[nodiscard]] bool isRunning() const noexcept { return m_running; }

    [[nodiscard]] const QStringList& micApps() const noexcept { return m_snapshot.micApps; }
    [[nodiscard]] const QStringList& camApps() const noexcept { return m_snapshot.camApps; }
    [[nodiscard]] const QStringList& shareApps() const noexcept { return m_snapshot.shareApps; }

    [[nodiscard]] bool recording() const noexcept { return m_recording; }
    [[nodiscard]] int recordingSeconds() const noexcept { return m_recordingSeconds; }
    [[nodiscard]] QString formattedRecordingTime() const;
    void setRecording(bool recording);

    [[nodiscard]] QVector<QColor> indicatorDots() const;
    [[nodiscard]] bool anyActive() const noexcept;

    [[nodiscard]] static Snapshot parsePwDump(const QByteArray& json);

signals:
    void changed();

private:
    void applySnapshot(Snapshot snapshot);
    void cleanupProcess();

    QTimer m_pollTimer;
    QTimer m_recordingTimer;
    QProcess* m_process = nullptr;
    QString m_pwDumpPath;
    Snapshot m_snapshot;
    int m_recordingSeconds = 0;
    bool m_recording = false;
    bool m_running = false;
    bool m_inFlight = false;
};

} // namespace lerp::shell

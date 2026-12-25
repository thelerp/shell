#include "platform/PrivacyMonitor.hpp"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QProcess>
#include <QStandardPaths>

namespace lerp::shell {

namespace {

enum class CaptureKind {
    None,
    Mic,
    Cam,
    Share,
};

struct PwNode {
    QString mediaClass;
    QString applicationName;
    QString nodeDescription;
    QString infoDescription;
    QString nodeName;
    QString infoName;
    QString mediaName;
    QString applicationId;
    QString mediaRole;
    bool hasDeviceApi = false;
};

bool isAudioInStream(const QString& mediaClass) {
    return mediaClass == QLatin1StringView("Stream/Input/Audio")
        || mediaClass.startsWith(QLatin1StringView("Stream/Input/Audio/"))
        || mediaClass == QLatin1StringView("Audio/Input")
        || mediaClass.startsWith(QLatin1StringView("Audio/Input/"));
}

bool isSink(const QString& mediaClass) {
    return mediaClass == QLatin1StringView("Audio/Sink")
        || mediaClass.startsWith(QLatin1StringView("Audio/Sink/"))
        || mediaClass == QLatin1StringView("Video/Sink")
        || mediaClass.startsWith(QLatin1StringView("Video/Sink/"))
        || mediaClass == QLatin1StringView("Sink");
}

bool isVideo(const QString& mediaClass) {
    return mediaClass == QLatin1StringView("Video")
        || mediaClass.startsWith(QLatin1StringView("Video/"))
        || mediaClass.endsWith(QLatin1StringView("/Video"))
        || mediaClass.contains(QLatin1StringView("/Video/"));
}

qint64 extractNodeId(const QJsonObject& info,
                     QLatin1StringView infoKey,
                     QLatin1StringView propKey) {
    const QJsonValue direct = info.value(infoKey);
    if (direct.isDouble()) {
        return direct.toInteger(-1);
    }
    if (direct.isString()) {
        bool ok = false;
        const qint64 parsed = direct.toString().toLongLong(&ok);
        if (ok) {
            return parsed;
        }
    }

    const QJsonObject props = info.value(QStringLiteral("props")).toObject();
    const QJsonValue fallback = props.value(propKey);
    if (fallback.isDouble()) {
        return fallback.toInteger(-1);
    }
    if (fallback.isString()) {
        bool ok = false;
        const qint64 parsed = fallback.toString().toLongLong(&ok);
        if (ok) {
            return parsed;
        }
    }
    return -1;
}

QString resolveAppName(const PwNode& node) {
    QString name;
    for (const QString& candidate : {node.applicationName,
                                     node.nodeDescription,
                                     node.infoDescription,
                                     node.nodeName,
                                     node.infoName}) {
        if (!candidate.isEmpty()) {
            name = candidate;
            break;
        }
    }

    if (name.endsWith(QLatin1StringView(" input"), Qt::CaseInsensitive)) {
        name.chop(6);
    } else if (name.endsWith(QLatin1StringView(" output"), Qt::CaseInsensitive)) {
        name.chop(7);
    }
    return name.isEmpty() ? QStringLiteral("An app") : name;
}

CaptureKind classifyLink(const PwNode& source, const PwNode& target) {
    if (source.mediaClass.isEmpty()) {
        return CaptureKind::None;
    }

    if (isAudioInStream(target.mediaClass)) {
        if (isSink(source.mediaClass)
            || target.mediaName.compare(QLatin1StringView("peak detect"), Qt::CaseInsensitive) == 0
            || target.applicationId.contains(QLatin1StringView("pavucontrol"),
                                             Qt::CaseInsensitive)) {
            return CaptureKind::None;
        }
        return CaptureKind::Mic;
    }

    if (!isVideo(target.mediaClass) || !isVideo(source.mediaClass)) {
        return CaptureKind::None;
    }

    const QString& nodeName = !source.nodeName.isEmpty() ? source.nodeName : source.infoName;
    const bool isCamera = source.hasDeviceApi
        || source.mediaRole == QLatin1StringView("Camera")
        || nodeName.startsWith(QLatin1StringView("v4l2"))
        || nodeName.startsWith(QLatin1StringView("libcamera"));
    return isCamera ? CaptureKind::Cam : CaptureKind::Share;
}

} // namespace

PrivacyMonitor::PrivacyMonitor(QObject* parent)
    : QObject(parent) {
    m_pollTimer.setInterval(kPollIntervalMs);
    connect(&m_pollTimer, &QTimer::timeout, this, &PrivacyMonitor::refresh);

    m_recordingTimer.setInterval(1000);
    connect(&m_recordingTimer, &QTimer::timeout, this, [this]() {
        ++m_recordingSeconds;
        emit changed();
    });
}

PrivacyMonitor::~PrivacyMonitor() {
    stop();
}

void PrivacyMonitor::start() {
    if (m_running) {
        return;
    }
    m_running = true;
    m_pwDumpPath = QStandardPaths::findExecutable(QStringLiteral("pw-dump"));
    if (m_pwDumpPath.isEmpty()) {
        return;
    }
    m_pollTimer.start();
    refresh();
}

void PrivacyMonitor::stop() {
    m_running = false;
    m_pollTimer.stop();
    cleanupProcess();
}

void PrivacyMonitor::refresh() {
    if (m_inFlight) {
        return;
    }
    if (m_pwDumpPath.isEmpty()) {
        m_pwDumpPath = QStandardPaths::findExecutable(QStringLiteral("pw-dump"));
        if (m_pwDumpPath.isEmpty()) {
            return;
        }
    }

    cleanupProcess();

    m_inFlight = true;
    m_process = new QProcess(this);
    m_process->setProgram(m_pwDumpPath);

    connect(m_process,
            &QProcess::finished,
            this,
            [this](int exitCode, QProcess::ExitStatus exitStatus) {
                QByteArray output;
                if (m_process && exitStatus == QProcess::NormalExit && exitCode == 0) {
                    output = m_process->readAllStandardOutput();
                }
                m_inFlight = false;
                if (m_process) {
                    m_process->deleteLater();
                    m_process = nullptr;
                }
                if (!output.isEmpty()) {
                    applySnapshot(parsePwDump(output));
                }
            });

    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        if (!m_process || m_process->state() == QProcess::NotRunning) {
            m_inFlight = false;
            if (m_process) {
                m_process->deleteLater();
                m_process = nullptr;
            }
        }
    });

    m_process->start(QIODevice::ReadOnly);
}

QString PrivacyMonitor::formattedRecordingTime() const {
    const int minutes = m_recordingSeconds / 60;
    const int seconds = m_recordingSeconds % 60;
    return QStringLiteral("%1:%2").arg(minutes).arg(seconds, 2, 10, QLatin1Char('0'));
}

void PrivacyMonitor::setRecording(bool recording) {
    if (m_recording == recording) {
        return;
    }
    m_recording = recording;
    if (m_recording) {
        m_recordingSeconds = 0;
        m_recordingTimer.start();
    } else {
        m_recordingTimer.stop();
        m_recordingSeconds = 0;
    }
    emit changed();
}

QVector<QColor> PrivacyMonitor::indicatorDots() const {
    QVector<QColor> dots;
    if (!m_snapshot.micApps.isEmpty()) {
        dots.push_back(kMicColor);
    }
    if (!m_snapshot.camApps.isEmpty()) {
        dots.push_back(kCamColor);
    }
    if (!m_snapshot.shareApps.isEmpty() || m_recording) {
        dots.push_back(kShareColor);
    }
    return dots;
}

bool PrivacyMonitor::anyActive() const noexcept {
    return !m_snapshot.micApps.isEmpty() || !m_snapshot.camApps.isEmpty()
        || !m_snapshot.shareApps.isEmpty() || m_recording;
}

PrivacyMonitor::Snapshot PrivacyMonitor::parsePwDump(const QByteArray& json) {
    Snapshot result;
    if (json.isEmpty()) {
        return result;
    }

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) {
        return result;
    }

    const QJsonArray items = doc.array();
    QHash<qint64, PwNode> nodes;

    for (const QJsonValue& val : items) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        if (obj.value(QStringLiteral("type")).toString()
            != QLatin1StringView("PipeWire:Interface:Node")) {
            continue;
        }
        const qint64 id = obj.value(QStringLiteral("id")).toInteger(-1);
        if (id < 0) {
            continue;
        }

        const QJsonObject info = obj.value(QStringLiteral("info")).toObject();
        QJsonObject props = info.value(QStringLiteral("props")).toObject();
        if (props.isEmpty()) {
            props = obj.value(QStringLiteral("props")).toObject();
        }

        const QJsonValue deviceApi = props.value(QStringLiteral("device.api"));
        PwNode node{
            .mediaClass = props.value(QStringLiteral("media.class")).toString(),
            .applicationName = props.value(QStringLiteral("application.name")).toString(),
            .nodeDescription = props.value(QStringLiteral("node.description")).toString(),
            .infoDescription = info.value(QStringLiteral("description")).toString(),
            .nodeName = props.value(QStringLiteral("node.name")).toString(),
            .infoName = info.value(QStringLiteral("name")).toString(),
            .mediaName = props.value(QStringLiteral("media.name")).toString(),
            .applicationId = props.value(QStringLiteral("application.id")).toString(),
            .mediaRole = props.value(QStringLiteral("media.role")).toString(),
            .hasDeviceApi = !deviceApi.isUndefined() && !deviceApi.isNull()
                && !deviceApi.toString().isEmpty(),
        };
        nodes.insert(id, std::move(node));
    }

    for (const QJsonValue& val : items) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        if (obj.value(QStringLiteral("type")).toString()
            != QLatin1StringView("PipeWire:Interface:Link")) {
            continue;
        }

        const QJsonObject info = obj.value(QStringLiteral("info")).toObject();
        if (info.value(QStringLiteral("state")).toString() != QLatin1StringView("active")) {
            continue;
        }

        const qint64 sourceId = extractNodeId(
            info, QLatin1StringView("output-node-id"), QLatin1StringView("link.output.node"));
        const qint64 targetId = extractNodeId(
            info, QLatin1StringView("input-node-id"), QLatin1StringView("link.input.node"));

        const auto sourceIt = nodes.constFind(sourceId);
        const auto targetIt = nodes.constFind(targetId);
        if (sourceIt == nodes.constEnd() || targetIt == nodes.constEnd()) {
            continue;
        }

        const CaptureKind kind = classifyLink(sourceIt.value(), targetIt.value());
        if (kind == CaptureKind::None) {
            continue;
        }

        const QString who = resolveAppName(targetIt.value());
        QStringList* dest = nullptr;
        switch (kind) {
            case CaptureKind::Mic:
                dest = &result.micApps;
                break;
            case CaptureKind::Cam:
                dest = &result.camApps;
                break;
            case CaptureKind::Share:
                dest = &result.shareApps;
                break;
            case CaptureKind::None:
                break;
        }
        if (dest && !dest->contains(who)) {
            dest->push_back(who);
        }
    }

    return result;
}

void PrivacyMonitor::applySnapshot(Snapshot snapshot) {
    if (m_snapshot == snapshot) {
        return;
    }
    m_snapshot = std::move(snapshot);
    emit changed();
}

void PrivacyMonitor::cleanupProcess() {
    m_inFlight = false;
    if (!m_process) {
        return;
    }
    m_process->disconnect(this);
    if (m_process->state() != QProcess::NotRunning) {
        m_process->kill();
        m_process->waitForFinished(500);
    }
    m_process->deleteLater();
    m_process = nullptr;
}

} // namespace lerp::shell

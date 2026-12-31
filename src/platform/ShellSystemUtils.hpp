#pragma once

#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>

class QScreen;

namespace lerp::shell {

class HyprClient;
struct MonitorState;

namespace sys {

// Canonical hardware/sysfs probes (single source across Bar, ControlCenter, Popovers).
[[nodiscard]] bool detectSysfsEthernetUp();
[[nodiscard]] bool detectWifiHardware();
[[nodiscard]] bool detectBluetoothAdapter();
[[nodiscard]] bool hasRfkillWlanDevice();

// Canonical glyph level mappers (consistent thresholds across Bar, OSD, CC, Popovers).
[[nodiscard]] qreal speakerGlyphLevel(double volume01, bool muted) noexcept;
[[nodiscard]] qreal wifiSignalLevel(int signalPct, bool active) noexcept;

// Canonical path helpers.
[[nodiscard]] QString xdgConfigHome();
[[nodiscard]] QString xdgDataHome();
[[nodiscard]] QString xdgStateHome();
[[nodiscard]] QString xdgCacheHome();
[[nodiscard]] QString expandHomePath(const QString& raw, const QString& homePath = {});
[[nodiscard]] QString compactHomePath(const QString& raw);

// Canonical monitor/screen resolution helpers.
[[nodiscard]] const MonitorState* monitorForScreen(const HyprClient* hypr, const QString& screenName);
[[nodiscard]] QScreen* focusedScreen(const HyprClient* hypr, QScreen* preferred = nullptr);

// Canonical wallpaper helpers.
[[nodiscard]] QString findOppositeWallpaperSibling(const QString& currentPath, bool wantDark);

inline void scrubSecret(QString& s) {
    if (!s.isEmpty()) {
        s.fill(QChar(u'\0'));
        s.clear();
    }
}

} // namespace sys

// Coalesced, leak-free async QProcess runner.
// Cancels/supersedes prior in-flight invocations via generation counter,
// always cleans up on errorOccurred, and never blocks the UI thread in its dtor.
class CoalescedProcess final : public QObject {
    Q_OBJECT

public:
    explicit CoalescedProcess(QObject* parent = nullptr);
    ~CoalescedProcess() override;

    void run(const QString& program,
             const QStringList& args,
             std::function<void(int exitCode, const QByteArray& stdoutData)> onDone);
    void cancel();

private:
    QPointer<QProcess> m_proc;
    std::uint64_t m_gen = 0;
};

} // namespace lerp::shell

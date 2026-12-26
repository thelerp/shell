#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>

namespace lerp::shell {

struct ShellContext;

// Single shared model for live audio, Wi-Fi/Ethernet, and Bluetooth state across
// panel modules, bar popovers, and Control Center (eliminates duplicate pactl/bridge parsing).
class ShellSystemState final : public QObject {
    Q_OBJECT

public:
    explicit ShellSystemState(const ShellContext& ctx, QObject* parent = nullptr);

    void bindServices();
    void refreshAudio();
    void refreshNetwork(bool includeWifiScan = false);
    void refreshBluetooth();

    // Audio
    [[nodiscard]] double volume() const noexcept { return m_volume; }
    [[nodiscard]] double savedVolume() const noexcept { return m_savedVolume; }
    [[nodiscard]] double balance() const noexcept { return m_balance; }
    [[nodiscard]] bool muted() const noexcept { return m_muted; }
    [[nodiscard]] const QString& defaultSink() const noexcept { return m_defaultSink; }
    [[nodiscard]] const QVariantList& sinks() const noexcept { return m_sinks; }

    void setVolume(double vol, bool muted);
    void toggleMute();

    // Network
    [[nodiscard]] bool wifiPresent() const noexcept { return m_wifiPresent; }
    [[nodiscard]] bool wifiOn() const noexcept { return m_wifiOn; }
    [[nodiscard]] const QString& wifiSsid() const noexcept { return m_wifiSsid; }
    [[nodiscard]] int wifiSignal() const noexcept { return m_wifiSignal; }
    [[nodiscard]] bool ethernetUp() const noexcept { return m_ethernetNmUp || m_ethernetSysfsUp; }
    [[nodiscard]] const QVariantList& wifiAps() const noexcept { return m_wifiAps; }

    void setWifiEnabled(bool enabled);

    // Bluetooth
    [[nodiscard]] bool btPresent() const noexcept { return m_btPresent; }
    [[nodiscard]] bool btOn() const noexcept { return m_btOn; }

signals:
    void audioChanged(bool sinksChanged);
    void networkChanged(bool hardwareChanged);
    void bluetoothChanged(bool hardwareChanged);

private:
    void applyVolumeToBackend(double vol, bool muted);

    const ShellContext& m_ctx;
    bool m_bound = false;

    double m_volume = 0.5;
    double m_savedVolume = 0.5;
    double m_balance = 0.0;
    bool m_muted = false;
    QString m_defaultSink;
    QVariantList m_sinks;

    bool m_wifiPresent = false;
    bool m_wifiOn = false;
    QString m_wifiSsid;
    int m_wifiSignal = 0;
    bool m_ethernetNmUp = false;
    bool m_ethernetSysfsUp = false;
    QVariantList m_wifiAps;

    bool m_btPresent = false;
    bool m_btOn = false;
};

} // namespace lerp::shell

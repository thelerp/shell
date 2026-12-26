#include "ShellSystemState.hpp"

#include "ShellContext.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"
#include "ui/ShellGlass.hpp"

#include <lerp/core/AudioBridge.h>
#include <lerp/core/BluetoothBridge.h>
#include <lerp/core/NetworkBridge.h>
#include <lerp/core/SystemTypes.hpp>
#include <lerp/core/TypedSettings.h>

#include <QVariantMap>

#include <algorithm>
#include <cmath>

namespace lerp::shell {

ShellSystemState::ShellSystemState(const ShellContext& ctx, QObject* parent)
    : QObject(parent)
    , m_ctx(ctx) {
    m_wifiPresent = sys::detectWifiHardware() || sys::hasRfkillWlanDevice();
    m_ethernetSysfsUp = sys::detectSysfsEthernetUp();
    m_btPresent = sys::detectBluetoothAdapter();
}

void ShellSystemState::bindServices() {
    if (m_bound) return;
    m_bound = true;

    if (m_ctx.settings) {
        m_ctx.settings->system().overamplification.observe(this, [this](bool enabled) {
            if (!enabled) {
                if (m_savedVolume > 1.0) m_savedVolume = 1.0;
                if (m_volume > 1.0) m_volume = 1.0;
            }
            emit audioChanged(false);
        });
    }

    if (m_ctx.audio) {
        connect(m_ctx.audio, &AudioBridge::soundStateReady, this,
                [this](const lerp::core::AudioStateInfo& info) {
            if (info.available) {
                m_balance = std::clamp(info.balance, -1.0, 1.0);
                m_volume = std::clamp(info.volume, 0.0, policy::maxSinkVolume(m_ctx));
                if (m_volume > 0.001) m_savedVolume = m_volume;
                m_muted = info.muted;
            }
            const QString nextDefault = !info.sinkName.isEmpty() ? info.sinkName : m_defaultSink;
            QVariantList nextSinks = m_sinks;
            if (!info.outputs.isEmpty()) {
                nextSinks.clear();
                nextSinks.reserve(info.outputs.size());
                for (const lerp::core::AudioNodeInfo& node : info.outputs) {
                    QVariantMap row;
                    row.insert(QStringLiteral("name"), node.name);
                    const QString desc = !node.description.isEmpty()
                        ? node.description
                        : (!node.displayName.isEmpty() ? node.displayName : node.name);
                    row.insert(QStringLiteral("description"), desc);
                    row.insert(QStringLiteral("default"), node.isDefault);
                    nextSinks.push_back(row);
                }
            }
            const bool sinksChanged = (nextSinks != m_sinks || nextDefault != m_defaultSink);
            m_defaultSink = nextDefault;
            m_sinks = std::move(nextSinks);
            emit audioChanged(sinksChanged);
        });
    }

    if (m_ctx.network) {
        connect(m_ctx.network, &NetworkBridge::wifiStateInfoReady, this,
                [this](const lerp::core::WifiStateInfo& st) {
            const bool present = st.available && !st.device.trimmed().isEmpty();
            const bool hwChanged = (present != m_wifiPresent);
            m_wifiPresent = present;
            m_wifiOn = present && st.enabled;
            const bool active = m_wifiOn && st.active;
            m_wifiSsid = active ? st.ssid.trimmed() : QString();
            m_wifiSignal = active ? st.signal : 0;
            emit networkChanged(hwChanged);
        });
        connect(m_ctx.network, &NetworkBridge::servicesInfoReady, this,
                [this](const QVector<lerp::core::NetworkServiceInfo>& svcs) {
            m_ethernetNmUp = std::any_of(svcs.cbegin(), svcs.cend(),
                                         [](const lerp::core::NetworkServiceInfo& svc) {
                return svc.type == QLatin1String("802-3-ethernet") && svc.active;
            });
            m_ethernetSysfsUp = sys::detectSysfsEthernetUp();
            emit networkChanged(false);
        });
        connect(m_ctx.network, &NetworkBridge::wifiAccessPointsInfoReady, this,
                [this](const QVector<lerp::core::WifiAccessPointInfo>& aps) {
            m_wifiAps.clear();
            m_wifiAps.reserve(aps.size());
            for (const lerp::core::WifiAccessPointInfo& ap : aps) {
                QVariantMap row;
                row.insert(QStringLiteral("ssid"), ap.ssid);
                row.insert(QStringLiteral("signal"), ap.signal);
                row.insert(QStringLiteral("active"), ap.active);
                row.insert(QStringLiteral("secure"), ap.secure);
                m_wifiAps.push_back(row);
            }
            emit networkChanged(false);
        });
        connect(m_ctx.network, &NetworkBridge::networkChanged, this, [this]() {
            refreshNetwork(false);
        });
    }

    if (m_ctx.bluetooth) {
        connect(m_ctx.bluetooth, &BluetoothBridge::bluetoothChanged,
                this, &ShellSystemState::refreshBluetooth);
    }

    refreshAudio();
    refreshNetwork(false);
    refreshBluetooth();
}

void ShellSystemState::refreshAudio() {
    if (m_ctx.audio) m_ctx.audio->refreshSoundInfo();
}

void ShellSystemState::refreshNetwork(bool includeWifiScan) {
    m_ethernetSysfsUp = sys::detectSysfsEthernetUp();
    if (m_ctx.network) {
        m_ctx.network->refreshWifiState();
        m_ctx.network->refreshServices();
        if (includeWifiScan) m_ctx.network->refreshWifiAccessPoints();
    }
    emit networkChanged(false);
}

void ShellSystemState::refreshBluetooth() {
    const bool present = sys::detectBluetoothAdapter();
    const bool hwChanged = (present != m_btPresent);
    m_btPresent = present;
    m_btOn = present && (!m_ctx.bluetooth || m_ctx.bluetooth->available());
    emit bluetoothChanged(hwChanged);
}

void ShellSystemState::applyVolumeToBackend(double vol, bool muted) {
    const double applied = muted ? 0.0 : std::clamp(vol, 0.0, policy::maxSinkVolume(m_ctx));
    if (m_ctx.audio) {
        const double l = m_balance > 0.0 ? applied * (1.0 - m_balance) : applied;
        const double r = m_balance < 0.0 ? applied * (1.0 + m_balance) : applied;
        (void)m_ctx.audio->setChannelVolumes(l, r);
    } else if (m_ctx.actions) {
        m_ctx.actions->setSinkVolumePercent(static_cast<int>(std::lround(applied * 100.0)));
    }
}

void ShellSystemState::setVolume(double vol, bool muted) {
    const bool wasMuted = m_muted;
    m_volume = std::clamp(vol, 0.0, policy::maxSinkVolume(m_ctx));
    m_muted = muted || m_volume <= 0.001;
    if (!m_muted) m_savedVolume = m_volume;
    if (wasMuted != m_muted && m_ctx.actions) {
        m_ctx.actions->setSinkMuted(m_muted);
    }
    applyVolumeToBackend(m_volume, m_muted);
    emit audioChanged(false);
}

void ShellSystemState::toggleMute() {
    if (m_muted) {
        m_muted = false;
        if (m_volume <= 0.001) {
            m_volume = std::clamp(std::max(0.05, m_savedVolume), 0.0, policy::maxSinkVolume(m_ctx));
        }
    } else {
        if (m_volume > 0.001) m_savedVolume = m_volume;
        m_muted = true;
    }
    if (m_ctx.actions) m_ctx.actions->setSinkMuted(m_muted);
    if (!m_muted || !m_ctx.actions) applyVolumeToBackend(m_volume, m_muted);
    emit audioChanged(false);
}

void ShellSystemState::setWifiEnabled(bool enabled) {
    m_wifiOn = m_wifiPresent && enabled;
    if (!m_wifiOn) m_wifiSsid.clear();
    if (m_ctx.network) m_ctx.network->setWifiEnabled(enabled);
    emit networkChanged(false);
}

} // namespace lerp::shell

#pragma once

#include <QObject>

struct IdleWayland;

namespace lerp::shell {

class HyprClient;

struct IdleTimeouts {
    int blankMinutes = 0;
    int lockMinutes = 0;
    int suspendMinutes = 0;
    bool operator==(const IdleTimeouts&) const = default;
};

class IdleController : public QObject {
    Q_OBJECT

public:
    explicit IdleController(HyprClient* hypr, QObject* parent = nullptr);
    ~IdleController() override;

    [[nodiscard]] bool start();
    void stop();

    [[nodiscard]] bool isAvailable() const noexcept { return m_available; }
    [[nodiscard]] bool isInhibited() const noexcept { return m_inhibited; }
    [[nodiscard]] bool isDpmsOff() const noexcept { return m_dpmsOff; }

    void setTimeouts(const IdleTimeouts& timeouts);
    void setInhibited(bool inhibited);

signals:
    void availableChanged(bool available);
    void dpmsChanged(bool off);
    void lockRequested();
    void suspendRequested();

private:
    void rebuildNotifications();
    void setDpms(bool off);
    void triggerLock();
    void triggerSuspend();
    static void onWaylandEvent(void* userdata, int kind, int resumed);

    HyprClient* m_hypr = nullptr;
    IdleWayland* m_wl = nullptr;
    IdleTimeouts m_timeouts{};
    bool m_available = false;
    bool m_inhibited = false;
    bool m_dpmsOff = false;
};

} // namespace lerp::shell

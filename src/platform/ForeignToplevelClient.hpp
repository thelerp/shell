#pragma once

#include <QObject>
#include <QRect>
#include <QStringView>

#include <cstdint>

struct FtWayland;
struct wl_surface;

namespace lerp::shell {

// Tracks Wayland zwlr_foreign_toplevel_handle_v1 handles and maps each to its
// 64-bit Hyprland window address via hyprland_toplevel_mapping_manager_v1 so
// DockWindow can report surface-local minimize/restore target rectangles.
class ForeignToplevelClient final : public QObject {
    Q_OBJECT

public:
    explicit ForeignToplevelClient(QObject* parent = nullptr);
    ~ForeignToplevelClient() override;

    bool start();
    void stop();

    [[nodiscard]] bool isAvailable() const noexcept { return m_available; }

    [[nodiscard]] static std::uint64_t parseWindowAddress(QStringView raw) noexcept;

    [[nodiscard]] bool hasWindow(std::uint64_t address) const noexcept;
    [[nodiscard]] bool hasWindow(QStringView address) const noexcept;

    bool setMinimizeRect(std::uint64_t address, wl_surface* surface, const QRect& rect);
    bool setMinimizeRect(QStringView address, wl_surface* surface, const QRect& rect);
    bool clearMinimizeRect(std::uint64_t address, wl_surface* surface);
    bool clearMinimizeRect(QStringView address, wl_surface* surface);

signals:
    void availableChanged(bool available);
    void toplevelsChanged();

private:
    static void onWaylandEvent(void* userdata, std::uint64_t address, int added);

    FtWayland* m_wl = nullptr;
    bool m_available = false;
    bool m_changeQueued = false;
};

} // namespace lerp::shell

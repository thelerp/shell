#pragma once

#include "ShellContext.hpp"
#include "panels/PanelConfig.hpp"
#include "panels/PanelLayoutStore.hpp"
#include "panels/ScreenPool.hpp"
#include "surfaces/DesktopStateStore.hpp"

#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QScreen>
#include <QString>

#include <memory>
#include <unordered_map>
#include <vector>

namespace lerp::shell {

class DesktopWindow;
class PanelWindow;

class PanelManager final : public QObject {
    Q_OBJECT

public:
    explicit PanelManager(const ShellContext& ctx, QObject* parent = nullptr);
    ~PanelManager() override;

    void start();
    void shutdown();

    [[nodiscard]] PanelLayoutStore& store() noexcept { return m_store; }
    [[nodiscard]] const PanelLayoutStore& store() const noexcept { return m_store; }
    [[nodiscard]] const OverlayLayoutConfig& overlayLayout() const noexcept { return m_store.layout().overlays; }

    [[nodiscard]] int reservedEdgePx(const QScreen* screen, PanelEdge edge) const noexcept;
    [[nodiscard]] int visibleEdgePx(const QScreen* screen, PanelEdge edge) const noexcept;
    [[nodiscard]] QPoint panelOriginPx(QStringView panelId, const QScreen* screen) const noexcept;
    [[nodiscard]] bool hasActiveDock(const QScreen* screen) const noexcept;
    [[nodiscard]] bool hasAnyVisiblePanel() const noexcept;

    void togglePrimaryBar();
    void setGaming(bool active);
    void reconcile();

signals:
    void firstFrameReady();
    void panelActionTriggered(const QString& action, QScreen* screen, const QPoint& anchorScreenLocal, PanelEdge edge);

private:
    struct PanelInstance {
        QString panelId;
        QPointer<QScreen> screen;
        std::unique_ptr<PanelWindow> panel;
    };

    void syncDesktopWindows();
    void syncPanels();
    void wireDesktopDockProviders();
    [[nodiscard]] bool shouldReserveExclusiveZone(const PanelConfig& candidate, QScreen* screen) const;

    const ShellContext& m_ctx;
    ScreenPool m_screenPool;
    PanelLayoutStore m_store;
    DesktopStateStore m_desktopState;
    std::unordered_map<QScreen*, std::unique_ptr<DesktopWindow>> m_desktops;
    std::vector<PanelInstance> m_instances;
    bool m_loggedFirstFrame = false;
};

} // namespace lerp::shell

#pragma once

#include "ShellContext.hpp"
#include "overlays/NotificationGrouping.hpp"
#include "ui/ShellGlass.hpp"
#include "ui/ShellWindow.hpp"

#include <QSet>
#include <QString>
#include <QTimer>
#include <QVector>

#include <memory>

class QQuickItem;
class QResizeEvent;
class QScreen;
class QVariantAnimation;
class QWheelEvent;

namespace lerp::kit {
class BackdropBlur;
class ImageView;
class Label;
class SystemGlyph;
} // namespace lerp::kit

namespace lerp::shell {

// Click-through Layer::Top backdrop behind NotificationCenterWindow driven by
// hyprlerp's `lerp-notif-bg` blur_mask layer rule.
class NotifBackdropWindow final : public ShellLayerWindow {
    Q_OBJECT

public:
    explicit NotifBackdropWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~NotifBackdropWindow() override;

    void openOn(QScreen* screen, qreal targetNotifH);
    void setTargetHeight(qreal targetNotifH, bool reduceMotion);
    void setProgress(qreal t);
    void closeAndTrim();

protected:
    void resizeEvent(QResizeEvent* ev) override;

private:
    void applyLayerConfig(QScreen* screen);
    void syncMaskGeometry();

    const ShellContext& m_ctx;
    lerp::kit::ImageView* m_maskView = nullptr;
    QVariantAnimation* m_heightAnim = nullptr;
    QScreen* m_screen = nullptr;

    qreal m_targetNotifH = 64.0;
    qreal m_displayedNotifH = 64.0;
    qreal m_progress = 0.0;
    int m_lastMaskW = 0;
    int m_lastMaskH = 0;
    BackdropMaskEdges m_lastEdges;
    bool m_hasMask = false;
};

// Floating Liquid Glass toast stack driven by NotifDaemon::toastsChanged().
// Stays hidden (zero idle EGL swapchain) when empty or while NotificationCenterWindow is open.
class NotificationToastWindow final : public ShellLayerWindow {
    Q_OBJECT

public:
    explicit NotificationToastWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~NotificationToastWindow() override;

    void setSuppressed(bool suppressed);
    [[nodiscard]] bool isSuppressed() const noexcept { return m_suppressed; }

    void syncToasts();

private:
    [[nodiscard]] bool isSessionLocked() const;
    void syncDaemonNotificationPolicy();
    void clearCards();
    void hideToastsAndTrim();
    void applyLayerConfig(QScreen* screen, int totalWidth, int totalHeight);
    void syncScreenAndTheme();

    const ShellContext& m_ctx;
    QVector<QQuickItem*> m_cardRoots;
    QVector<lerp::kit::BackdropBlur*> m_cardBackdrops;
    bool m_suppressed = false;
};

// Frameless Notification Centre overlay with per-app collapsible stacks,
// expanded group headers, and a feathered NotifBackdropWindow behind it.
class NotificationCenterWindow final : public OverlayWindowBase {
    Q_OBJECT

public:
    explicit NotificationCenterWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~NotificationCenterWindow() override;

    void openOn(QScreen* screen);
    void closeOverlay();

protected:
    void onAppearanceChanged() override;
    void onBeforeClose() override;
    void onFinishClose() override;
    void resizeEvent(QResizeEvent* ev) override;
    void wheelEvent(QWheelEvent* ev) override;

private:
    struct RowEntry {
        QQuickItem* root = nullptr;
        lerp::kit::BackdropBlur* backdrop = nullptr;
        QVector<std::shared_ptr<GlassSurface>> headerPills;
        qreal y = 0.0;
        qreal height = 0.0;
        bool isHeader = false;
    };

    static void deactivateRow(const RowEntry& entry);
    void buildUi();
    void clearHistoryRows();
    void rebuild();
    RowEntry buildGroupHeaderRow(const NotificationDisplayRow& row,
                                 qreal yPos,
                                 const OverlayPalette& pal,
                                 bool glassOn,
                                 bool reduceTrans);
    void setGroupExpanded(const QString& groupKey, bool expanded);
    [[nodiscard]] bool isBackdropBlurAllowed() const;
    void syncChromeGeometry();
    void syncScrollState();
    void updateInputRegion();
    void deactivateAllBackdrops();
    void applyLayerConfig(QScreen* screen, int windowHeight);
    void applySlideProgress(qreal t);
    void finishClose();

    QTimer m_ageTimer;
    std::unique_ptr<NotifBackdropWindow> m_backdrop;
    QSet<QString> m_expandedApps;

    QQuickItem* m_stage = nullptr;
    QQuickItem* m_header = nullptr;
    lerp::kit::Label* m_titleLabel = nullptr;
    GlassSurface m_clearTopGlass;
    lerp::kit::SystemGlyph* m_clearTopGlyph = nullptr;

    QQuickItem* m_emptyBox = nullptr;
    GlassSurface m_emptyGlass;
    lerp::kit::Label* m_emptyLabel = nullptr;

    QQuickItem* m_cardsViewport = nullptr;
    QQuickItem* m_cardsStack = nullptr;
    QVector<RowEntry> m_rowEntries;

    lerp::kit::InteractiveArea* m_clearBotBtn = nullptr;
    GlassSurface m_clearBotGlass;
    lerp::kit::SystemGlyph* m_clearBotGlyph = nullptr;

    qreal m_viewportHeight = 0.0;
    qreal m_stackHeight = 0.0;
    qreal m_scrollY = 0.0;
    qreal m_maxScroll = 0.0;
    qreal m_clearY = 0.0;
    int m_windowHeight = 64;
    bool m_hasHistory = false;
    bool m_clearTopHovered = false;
    bool m_clearBotHovered = false;
};

} // namespace lerp::shell

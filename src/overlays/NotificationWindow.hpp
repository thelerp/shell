#pragma once

#include "ShellContext.hpp"
#include "ui/ShellGlass.hpp"
#include "ui/ShellWindow.hpp"

#include <QString>
#include <QTimer>
#include <QVector>

class QQuickItem;
class QResizeEvent;
class QScreen;
class QWheelEvent;

namespace lerp::kit {
class BackdropBlur;
class Label;
class SystemGlyph;
} // namespace lerp::kit

namespace lerp::shell {

// Floating top-right Liquid Glass toast stack driven by NotifDaemon::toastsChanged().
// Stays hidden (zero idle EGL swapchain) when empty or when NotificationCenterWindow
// is open, and schedules a GPU memory trim on hide.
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
    void applyLayerConfig(QScreen* screen, int totalHeight);
    void syncScreenAndTheme();

    const ShellContext& m_ctx;
    QVector<QQuickItem*> m_cardRoots;
    QVector<lerp::kit::BackdropBlur*> m_cardBackdrops;
    bool m_suppressed = false;
};

// Frameless transparent top-right Notification Centre overlay with individual
// floating Liquid Glass cards, floating top-right close circle, and centered
// bottom Clear All circle.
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
    struct CardEntry {
        QQuickItem* root = nullptr;
        lerp::kit::BackdropBlur* backdrop = nullptr;
        qreal y = 0.0;
        qreal height = 0.0;
    };

    void buildUi();
    void clearHistoryCards();
    void rebuild();
    void syncChromeGeometry();
    void syncScrollState();
    void updateInputRegion();
    void deactivateAllBackdrops();
    void applyLayerConfig(QScreen* screen, int windowHeight);
    void applySlideProgress(qreal t);
    void finishClose();

    QTimer m_ageTimer;

    QQuickItem* m_stage = nullptr;
    QQuickItem* m_header = nullptr;
    lerp::kit::Label* m_titleLabel = nullptr;
    lerp::kit::InteractiveArea* m_closeBtn = nullptr;
    GlassSurface m_closeGlass;
    lerp::kit::SystemGlyph* m_closeGlyph = nullptr;

    QQuickItem* m_emptyPill = nullptr;
    GlassSurface m_emptyGlass;
    lerp::kit::Label* m_emptyLabel = nullptr;

    QQuickItem* m_cardsViewport = nullptr;
    QQuickItem* m_cardsStack = nullptr;
    QVector<CardEntry> m_cardEntries;

    lerp::kit::InteractiveArea* m_clearBtn = nullptr;
    GlassSurface m_clearGlass;
    lerp::kit::SystemGlyph* m_clearGlyph = nullptr;

    qreal m_viewportHeight = 0.0;
    qreal m_stackHeight = 0.0;
    qreal m_scrollY = 0.0;
    qreal m_maxScroll = 0.0;
    qreal m_clearY = 0.0;
    int m_windowHeight = 110;
    bool m_hasHistory = false;
    bool m_closeHovered = false;
    bool m_clearHovered = false;
};

} // namespace lerp::shell

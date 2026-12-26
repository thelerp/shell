#pragma once

#include "ShellContext.hpp"
#include "ui/ShellWindow.hpp"

#include <lerp/kit/Reactive.hpp>

#include <QElapsedTimer>
#include <QRect>
#include <QString>
#include <QTimer>

#include <array>
#include <memory>

class QExposeEvent;
class QResizeEvent;
class QScreen;

namespace lerp::kit {
class FlexItem;
class GlassContainer;
class Label;
class SystemGlyph;
} // namespace lerp::kit

namespace lerp::shell {

class VisualAlertWindow;

// Lazy-mapped click-through Liquid Glass OSD pill matching the mac QML OsdWindow
// (256x67 capsule, 24px glyph, 22 segmented pill bars, smooth opacity+scale animation).
// Starts hidden with zero idle EGL swapchain and releases it via hideAndTrim() after
// 1500ms of inactivity.
class OsdWindow : public ShellLayerWindow {
    Q_OBJECT

public:
    explicit OsdWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~OsdWindow() override;

    void showOsd(const QString& kind, double value, bool muted = false);
    void showPluginOsd(const QString& icon, const QString& label, double value = -1.0);
    void hideOsd();
    void flashVisualAlert(QScreen* screen, const QRect& activeWindowRect = QRect());

protected:
    void exposeEvent(QExposeEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    static constexpr int kSegmentCount = 22;

    void present(const QString& glyphKind,
                 const QString& labelText,
                 double progressValue,
                 bool showProgress,
                 bool dimmed,
                 qreal glyphLevel = 3.0,
                 bool glyphFlag = false);
    void applySurfaceConfig(const QString& screenName, int screenHeight);
    void syncTheme();
    void updateSegments(double value, bool dimmed);
    void animateOpen();
    void animateClose();

    const ShellContext& m_ctx;
    QString m_currentScreenName;
    int m_currentScreenH = 0;
    QTimer m_hideTimer;
    bool m_showing = false;
    bool m_closing = false;
    bool m_boosted = false;
    double m_animValue = 0.0;
    double m_targetValue = 0.0;

    // Reactive OSD state — drives glyph and text-only label automatically.
    lerp::kit::State<QString> m_glyphKind{QStringLiteral("speaker")};
    lerp::kit::State<qreal> m_glyphLevel{3.0};
    lerp::kit::State<bool> m_glyphFlag{false};
    lerp::kit::State<QString> m_labelText;
    lerp::kit::State<bool> m_showProgress{true};
    lerp::kit::State<bool> m_dimmed{false};

    lerp::kit::GlassContainer* m_root = nullptr;
    lerp::kit::SystemGlyph* m_glyph = nullptr;
    lerp::kit::FlexItem* m_segmentsRow = nullptr;
    std::array<lerp::kit::FlexItem*, kSegmentCount> m_segTracks{};
    std::array<lerp::kit::FlexItem*, kSegmentCount> m_segFills{};
    lerp::kit::Label* m_boostLabel = nullptr;
    lerp::kit::Label* m_pluginLabel = nullptr;

    std::unique_ptr<VisualAlertWindow> m_visualAlert;
    QElapsedTimer m_visualAlertCooldown;
};

} // namespace lerp::shell

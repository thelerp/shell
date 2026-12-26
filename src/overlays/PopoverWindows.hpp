#pragma once

#include "panels/PanelConfig.hpp"
#include "ui/ShellWindow.hpp"

#include <QDate>
#include <QString>
#include <QVariantList>

#include <cstdint>
#include <vector>

class A11yBridge;
class QKeyEvent;
class QQuickItem;
class QResizeEvent;
class QScreen;

namespace lerp::kit {
class FlexItem;
class Label;
class Switch;
class ZStackItem;
} // namespace lerp::kit

namespace lerp::shell {

enum class PopoverKind : std::uint8_t {
    None,
    SystemMenu,
    Calendar,
    Volume,
    Wifi,
    Bluetooth,
    Accessibility,
};

class BarPopoverWindow : public OverlayWindowBase {
    Q_OBJECT
public:
    explicit BarPopoverWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~BarPopoverWindow() override;

    void open(PopoverKind kind, QScreen* screen, QPoint anchorLocal = QPoint(-1, -1), PanelEdge edge = PanelEdge::Top);
    void toggle(PopoverKind kind, QScreen* screen, QPoint anchorLocal = QPoint(-1, -1), PanelEdge edge = PanelEdge::Top);
    void closeOverlay();

    [[nodiscard]] PopoverKind currentKind() const noexcept { return m_kind; }

signals:
    void actionTriggered(const QString& action);

protected:
    void onAppearanceChanged() override;
    void onBeforeClose() override;
    void onFinishClose() override;
    void keyPressEvent(QKeyEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    struct MenuRowUi {
        bool isSep = false;
        bool confirm = false;
        QString label;
        QString action;
        QString glyphKind;
        lerp::kit::FlexItem* pill = nullptr;
        lerp::kit::SystemGlyph* glyph = nullptr;
        lerp::kit::Label* text = nullptr;
    };

    struct CalendarCellUi {
        lerp::kit::FlexItem* pill = nullptr;
        lerp::kit::Label* text = nullptr;
    };

    void clearBody();
    void rebuildContent();
    qreal buildSystemMenu(qreal w, const OverlayPalette& pal);
    qreal buildCalendar(qreal w, const OverlayPalette& pal);
    qreal buildVolume(qreal w, const OverlayPalette& pal);
    qreal buildWifi(qreal w, const OverlayPalette& pal);
    qreal buildBluetooth(qreal w, const OverlayPalette& pal);
    qreal buildAccessibility(qreal w, const OverlayPalette& pal);

    void updateSystemMenuVisuals();
    void activateMenuRow(int index);
    void stepMenuSelection(int delta);
    void updateCalendarGrid();
    void syncAccessibilityControls();
    void ensureA11yBridge();
    void syncVolumeControls();
    void applyGeometryAndSurface(int widthPx, int heightPx);
    void applyStageAnim(qreal t);
    void syncGlass();

    QQuickItem* m_stage = nullptr;
    GlassSurface m_glass;
    QQuickItem* m_body = nullptr;

    PopoverKind m_kind = PopoverKind::None;
    QPoint m_anchorLocal{-1, -1};
    PanelEdge m_edge = PanelEdge::Top;
    qreal m_cornerRadius = 14.0;

    // SystemMenu state
    std::vector<MenuRowUi> m_menuRows;
    int m_menuSel = -1;
    QString m_armedAction;

    // Calendar state
    int m_calYear = 0;
    int m_calMonth = 0;
    lerp::kit::Label* m_calMonthLabel = nullptr;
    lerp::kit::ZStackItem* m_calTodayBtn = nullptr;
    std::vector<CalendarCellUi> m_calCells;
    std::vector<lerp::kit::Label*> m_calWeekLabels;

    // Accessibility state
    A11yBridge* m_a11yBridge = nullptr;
    bool m_orcaRunning = false;
    bool m_syncingA11y = false;
    lerp::kit::Switch* m_a11yHighContrast = nullptr;
    lerp::kit::Switch* m_a11yScreenReader = nullptr;
    lerp::kit::Switch* m_a11yReduceMotion = nullptr;
    lerp::kit::Switch* m_a11yVisualAlerts = nullptr;
    lerp::kit::Switch* m_a11yLargeCursor = nullptr;

    // Volume UI refs (state owned by ShellSystemState)
    lerp::kit::CapsuleSlider* m_volSlider = nullptr;
    lerp::kit::Label* m_volPctLabel = nullptr;
    lerp::kit::SystemGlyph* m_volMuteGlyph = nullptr;

    // Network UI state (network snapshot owned by ShellSystemState)
    QString m_connectingSsid;
};

} // namespace lerp::shell

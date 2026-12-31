#include "overlays/PopoverWindows.hpp"

#include "ShellSystemState.hpp"

#include "overlays/ContextMenuWindow.hpp"
#include "overlays/OverlayUtils.hpp"
#include "panels/PanelManager.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"

#include <lerp/core/A11yBridge.h>
#include <lerp/core/AudioBridge.h>
#include <lerp/core/BluetoothBridge.h>
#include <lerp/core/NetworkBridge.h>
#include <lerp/core/SystemTypes.hpp>
#include <lerp/core/TypedSettings.h>
#include <lerp/kit/Declarative.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLocale>
#include <QMetaObject>
#include <QResizeEvent>
#include <QScreen>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <utility>

namespace lerp::shell {

namespace {

using namespace lerp::kit;
namespace T = lerp::kit::Tokens;

constexpr int kTopGap = 6, kEdgeMargin = 8, kDefaultRightMargin = 12;
constexpr int kMenuW = 228, kCalW = 310, kCalWeekW = 342, kPanelW = 296;
constexpr int kOpenMs = 220, kCloseMs = 130;
constexpr int kDefaultCursorSize = 24, kLargeCursorSize = 40, kLargeCursorThreshold = 36;

constexpr qreal kMenuRadius = menu_style::kRadius, kCalRadius = 24.0, kPanelRadius = T::Radius::Window;
constexpr qreal kMenuRowH = menu_style::kRowH, kMenuSepH = menu_style::kSepH, kMenuGlyphSz = menu_style::kGlyphSize;
constexpr qreal kRowH = T::ControlSize::RowCompact, kFooterH = 30.0, kPad = 10.0;
constexpr qreal kBadgeSz = 26.0, kBadgeGlyphSz = 14.0, kMaxListH = 204.0, kCalPillSz = 28.0;
constexpr QColor kWhite(0xFF, 0xFF, 0xFF);
constexpr QColor kDarkInk(0x1D, 0x1D, 0x1F);

QString sinkGlyph(const QString& desc, const QString& name) {
    const QString low = (desc + QLatin1Char(' ') + name).toLower();
    if (low.contains(QLatin1String("headphone")) || low.contains(QLatin1String("headset"))
        || low.contains(QLatin1String("airpod")) || low.contains(QLatin1String("earbud"))) {
        return QStringLiteral("headphones");
    }
    if (low.contains(QLatin1String("hdmi")) || low.contains(QLatin1String("displayport"))
        || low.contains(QLatin1String("monitor"))) {
        return QStringLiteral("monitor");
    }
    return QStringLiteral("speaker");
}

qreal finalizeRoot(FlexItem* root, qreal w) {
    root->setFixedWidth(w);
    root->relayout(true);
    const qreal h = root->implicitHeight();
    root->setHeight(h);
    return h;
}

FlexItem* makeHairline(const QColor& color, qreal padTop = 0.0, qreal padBottom = 0.0, qreal padH = T::Space::Sm) {
    return ui::VStack()
        .padding(padTop, padH, padBottom, padH)
        .children(ui::Box().fixedHeight(T::Border::Hairline).bg(color, T::Border::Hairline * 0.5))
        .get();
}

FlexItem* makeSingleLineRow(qreal h, const QString& text, int px, QFont::Weight weight, const QColor& color,
                            qreal padH = T::Space::Sm) {
    return ui::HStack()
        .fixedHeight(h).align(FlexAlign::Center).padding(T::Space::None, padH)
        .children(ui::Text(text).font(px, weight).color(color).elide(TextElide::Right).maxLines(1).grow(1.0))
        .get();
}

ZStackItem* makeCircleGlyphBtn(qreal sz, qreal glyphSz, const QString& kind, const OverlayPalette& pal,
                               std::function<void()> onClick, SystemGlyph** glyphOut = nullptr) {
    FlexItem* bg = nullptr;
    SystemGlyph* glyph = nullptr;
    auto bgBox = ui::Box().curve(CornerCurve::Circular).bg(pal.hover, sz * 0.5).visible(false).ref(bg);
    auto* stack = ui::ZStack()
        .fixedSize(sz, sz)
        .children(
            bgBox,
            ui::Glyph(kind, glyphSz).color(pal.fg).z(1.0).zAlign(ZAlign::Center).ref(glyph),
            ui::HitArea().cursor(Qt::PointingHandCursor).z(2.0)
                .onHover([bg](bool h) { bg->setVisible(h); })
                .onClick(std::move(onClick)))
        .get();
    if (glyphOut) *glyphOut = glyph;
    return stack;
}

struct RowSpec {
    QString glyph{};
    QString title{};
    QString rightText{};
    QString rightGlyph{};
    QColor badgeBg{};
    QColor badgeFg{};
    QColor titleColor{};
    QColor rightGlyphColor{};
    QFont::Weight weight = QFont::Normal;
    qreal level = 3.0;
    bool flag = false;
    bool interactive = false;
    bool busy = false;
    std::function<void()> onClick{};
};

ZStackItem* makeRow(const OverlayPalette& pal, RowSpec spec) {
    FlexItem* bg = nullptr;
    auto bgBox = ui::Box().bg(pal.hover, T::Radius::Lg).visible(false).ref(bg);

    ui::Child trailing = ui::Child::none();
    if (!spec.rightText.isEmpty()) {
        trailing = ui::Text(spec.rightText).font(T::Type::Label).color(pal.fg2).align(TextAlign::End);
    } else if (!spec.rightGlyph.isEmpty()) {
        const qreal gSz = spec.rightGlyph == QLatin1String("lock") ? 12.0 : 13.0;
        trailing = ui::Glyph(spec.rightGlyph, gSz).color(spec.rightGlyphColor);
    }

    auto content = ui::HStack()
        .align(FlexAlign::Center).spacing(T::Space::Sm).padding(T::Space::None, T::Space::Sm).z(1.0)
        .children(
            ui::ZStack().fixedSize(kBadgeSz, kBadgeSz).children(
                ui::Box().curve(CornerCurve::Circular).bg(spec.badgeBg, kBadgeSz * 0.5),
                ui::Glyph(spec.glyph, kBadgeGlyphSz).color(spec.badgeFg).level(spec.level).flag(spec.flag)
                    .z(1.0).zAlign(ZAlign::Center)),
            ui::Text(spec.title).font(T::Type::BodySm, spec.weight).color(spec.titleColor)
                .elide(TextElide::Right).maxLines(1).grow(1.0),
            trailing);

    ui::Child hit = ui::Child::none();
    if (spec.interactive) {
        auto area = ui::HitArea().z(2.0)
            .onHover([bg, busy = spec.busy](bool h) { bg->setVisible(h && !busy); })
            .onClick(std::move(spec.onClick));
        if (!spec.busy) area.cursor(Qt::PointingHandCursor);
        hit = area;
    }

    return ui::ZStack().fixedHeight(kRowH).children(bgBox, content, hit).get();
}

ScrollView* makeScrollList(qsizetype count) {
    const qreal natH = static_cast<qreal>(count) * kRowH
        + static_cast<qreal>(std::max<qsizetype>(0, count - 1)) * T::Space::Xxs;
    const qreal listH = std::min(natH, kMaxListH);
    auto* scroll = new ScrollView();
    scroll->setContentPadding(0.0, 0.0);
    scroll->setContentSpacing(T::Space::Xxs);
    scroll->setImplicitHeight(listH);
    scroll->setHeight(listH);
    return scroll;
}

FlexItem* makeSettingsFooterRow(const QString& text, const OverlayPalette& pal,
                                BarPopoverWindow* win, SystemActions* actions,
                                const QString& settingsPage = {}) {
    FlexItem* bg = nullptr;
    auto bgBox = ui::Box().bg(pal.hover, T::Radius::Lg).visible(false).ref(bg);
    return ui::VStack()
        .padding(T::Space::Xs, T::Space::None, T::Space::None, T::Space::None).spacing(T::Space::Xs)
        .children(
            makeHairline(pal.sep),
            ui::ZStack().fixedHeight(kFooterH).children(
                bgBox,
                ui::HStack().align(FlexAlign::Center).padding(T::Space::None, T::Space::Sm).z(1.0)
                    .children(ui::Text(text).font(T::Type::BodySm).color(pal.fg)
                                  .elide(TextElide::Right).maxLines(1).grow(1.0)),
                ui::HitArea().cursor(Qt::PointingHandCursor).z(2.0)
                    .onHover([bg](bool h) { bg->setVisible(h); })
                    .onClick([win, actions, settingsPage]() {
                        win->closeOverlay();
                        if (!actions) return;
                        if (!settingsPage.isEmpty()) actions->openSettingsPage(settingsPage);
                        else actions->runSessionAction(QStringLiteral("settings"));
                    })))
        .get();
}

} // namespace

BarPopoverWindow::BarPopoverWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, /*useDismissLayer=*/true, parent) {
    m_stage = new QQuickItem(contentItem());
    m_stage->setZ(1.0);
    m_stage->setTransformOrigin(QQuickItem::Top);

    m_glass.attach(m_stage, QRectF(0.0, 0.0, 100.0, 100.0), m_cornerRadius, QStringLiteral("liquid"));

    m_body = new QQuickItem(m_stage);
    m_body->setZ(2.0);

    m_transition->setOpenTiming(kOpenMs, QEasingCurve::OutExpo);
    m_transition->setCloseTiming(kCloseMs, QEasingCurve::OutCubic);
    m_transition->onStep = [this](qreal t, bool) { applyStageAnim(t); };

    bindAppearanceSignals();

    if (m_ctx.settings) {
        auto& bar = m_ctx.settings->bar();
        bar.weekStartsMonday.observe(this, [this]() {
            if (isOpen() && m_kind == PopoverKind::Calendar) rebuildContent();
        });
        bar.showWeekNumbers.observe(this, [this]() {
            if (isOpen() && m_kind == PopoverKind::Calendar) rebuildContent();
        });

        auto syncA11yIfOpen = [this]() {
            if (isOpen() && m_kind == PopoverKind::Accessibility) syncAccessibilityControls();
        };
        auto& app = m_ctx.settings->appearance();
        app.highContrast.observe(this, syncA11yIfOpen);
        app.reduceMotion.observe(this, syncA11yIfOpen);
        app.cursorSize.observe(this, syncA11yIfOpen);
        m_ctx.settings->accessibility().visualAlerts.observe(this, syncA11yIfOpen);
    }

    if (m_ctx.systemState) {
        connect(m_ctx.systemState, &ShellSystemState::audioChanged, this, [this](bool sinksChanged) {
            if (isOpen() && m_kind == PopoverKind::Volume) {
                if (sinksChanged) rebuildContent();
                else syncVolumeControls();
            }
        });
        connect(m_ctx.systemState, &ShellSystemState::networkChanged, this, [this](bool) {
            if (m_ctx.systemState && !m_connectingSsid.isEmpty()
                && m_connectingSsid == m_ctx.systemState->wifiSsid()) {
                m_connectingSsid.clear();
            }
            if (isOpen() && m_kind == PopoverKind::Wifi) rebuildContent();
        });
        connect(m_ctx.systemState, &ShellSystemState::bluetoothChanged, this, [this](bool) {
            if (isOpen() && m_kind == PopoverKind::Bluetooth) rebuildContent();
        });
    }

    if (m_ctx.network) {
        connect(m_ctx.network, &NetworkBridge::operationFinished, this,
                [this](const QString& op, bool ok, const QString& error) {
            if (op != QLatin1String("connectWifi")) return;
            const QString targetSsid = std::exchange(m_connectingSsid, {});
            if (!ok && !targetSsid.isEmpty() && m_ctx.promptWifiPassword
                && error.contains(QLatin1String("password is required"), Qt::CaseInsensitive)) {
                QScreen* targetScreen = m_screen;
                closeOverlay();
                m_ctx.promptWifiPassword(targetScreen, targetSsid);
                return;
            }
            if (isOpen() && m_kind == PopoverKind::Wifi && m_ctx.systemState) {
                m_ctx.systemState->refreshNetwork(true);
            }
        });
    }
    // Deliberately remain hidden on construction (zero idle EGL swapchain).
}

BarPopoverWindow::~BarPopoverWindow() {
    if (m_transition) m_transition->stop();
}

void BarPopoverWindow::onAppearanceChanged() {
    if (isOpen()) {
        rebuildContent();
        syncGlass();
    }
}

void BarPopoverWindow::onBeforeClose() {
    closeOverlay();
}

void BarPopoverWindow::onFinishClose() {
    m_kind = PopoverKind::None;
    clearBody();
    m_glass.deactivate();
    if (m_glass.fallbackBg()) m_glass.fallbackBg()->setVisible(false);
    closeDismissLayer();
    hideAndTrim();
}

void BarPopoverWindow::toggle(PopoverKind kind, QScreen* screen, QPoint anchorLocal, PanelEdge edge) {
    if (isOpen() && m_kind == kind && (!screen || screen == m_screen)) { closeOverlay(); return; }
    open(kind, screen, anchorLocal, edge);
}

void BarPopoverWindow::open(PopoverKind kind, QScreen* screen, QPoint anchorLocal, PanelEdge edge) {
    if (kind == PopoverKind::None) { closeOverlay(); return; }

    const bool resume = m_transition->isClosing() && isVisible();
    QScreen* target = resolveTargetScreen(screen ? screen : m_screen.data());
    m_kind = kind;
    m_screen = target;
    m_anchorLocal = anchorLocal;
    m_edge = edge;
    m_armedAction.clear();
    m_menuSel = -1;

    if (kind == PopoverKind::Calendar) {
        const QDate today = QDate::currentDate();
        m_calYear = today.year();
        m_calMonth = today.month();
    } else if (kind == PopoverKind::Volume) {
        if (m_ctx.systemState) m_ctx.systemState->refreshAudio();
    } else if (kind == PopoverKind::Wifi) {
        m_connectingSsid.clear();
        if (m_ctx.systemState) m_ctx.systemState->refreshNetwork(true);
    } else if (kind == PopoverKind::Bluetooth) {
        if (m_ctx.systemState) m_ctx.systemState->refreshBluetooth();
    } else if (kind == PopoverKind::Accessibility) {
        ensureA11yBridge();
        if (m_a11yBridge) m_a11yBridge->refreshSpeechStatus();
    }

    m_open = true;
    openDismissLayer(target, QStringLiteral("lerp-bar-dismiss"));
    if (target) setScreen(target);
    rebuildContent();
    m_transition->open(isReduceMotion(), resume);
    if (!isVisible()) show();
    requestActivate();
}

void BarPopoverWindow::closeOverlay() {
    const bool wasOpen = m_open;
    if (!wasOpen && !isVisible()) return;
    if (!wasOpen && m_transition->isClosing()) return;

    m_open = false;
    m_armedAction.clear();
    m_menuSel = -1;

    m_transition->close(isReduceMotion() || !isVisible());
    if (wasOpen) emit closed();
}

void BarPopoverWindow::keyPressEvent(QKeyEvent* ev) {
    if (!ev) return;
    const int key = ev->key();
    if (m_kind == PopoverKind::SystemMenu) {
        if (key == Qt::Key_Down) { stepMenuSelection(1); ev->accept(); return; }
        if (key == Qt::Key_Up) { stepMenuSelection(-1); ev->accept(); return; }
        if ((key == Qt::Key_Return || key == Qt::Key_Enter) && m_menuSel >= 0) {
            activateMenuRow(m_menuSel);
            ev->accept();
            return;
        }
    }
    OverlayWindowBase::keyPressEvent(ev);
}

void BarPopoverWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    const QSizeF sz(static_cast<qreal>(width()), static_cast<qreal>(height()));
    if (m_stage) m_stage->setSize(sz);
    if (m_body) m_body->setSize(sz);
    m_glass.setGeometry(QRectF(QPointF(0.0, 0.0), sz), m_cornerRadius);
    syncGlass();
}

void BarPopoverWindow::clearBody() {
    m_menuRows.clear();
    m_calCells.clear();
    m_calWeekLabels.clear();
    m_calMonthLabel = nullptr;
    m_calTodayBtn = nullptr;
    m_volSlider = nullptr;
    m_volPctLabel = nullptr;
    m_volMuteGlyph = nullptr;
    m_a11yHighContrast = nullptr;
    m_a11yScreenReader = nullptr;
    m_a11yReduceMotion = nullptr;
    m_a11yVisualAlerts = nullptr;
    m_a11yLargeCursor = nullptr;
    if (!m_body) return;
    for (QQuickItem* child : m_body->childItems()) {
        disposeQuickItem(child);
    }
}

void BarPopoverWindow::rebuildContent() {
    clearBody();
    if (m_kind == PopoverKind::None) return;

    const OverlayPalette pal = currentPalette();
    int w = kPanelW;
    qreal h = 100.0;
    switch (m_kind) {
    case PopoverKind::SystemMenu: w = kMenuW;  m_cornerRadius = kMenuRadius;  h = buildSystemMenu(w, pal); break;
    case PopoverKind::Calendar: {
        const bool showWeeks = m_ctx.settings && m_ctx.settings->bar().showWeekNumbers.get();
        w = showWeeks ? kCalWeekW : kCalW;
        m_cornerRadius = kCalRadius;
        h = buildCalendar(w, pal);
        break;
    }
    case PopoverKind::Volume:        w = kPanelW; m_cornerRadius = kPanelRadius; h = buildVolume(w, pal);        break;
    case PopoverKind::Wifi:          w = kPanelW; m_cornerRadius = kPanelRadius; h = buildWifi(w, pal);          break;
    case PopoverKind::Bluetooth:     w = kPanelW; m_cornerRadius = kPanelRadius; h = buildBluetooth(w, pal);     break;
    case PopoverKind::Accessibility: w = kPanelW; m_cornerRadius = kPanelRadius; h = buildAccessibility(w, pal); break;
    case PopoverKind::None:          return;
    }
    applyGeometryAndSurface(w, std::max(48, static_cast<int>(std::ceil(h))));
}

qreal BarPopoverWindow::buildSystemMenu(qreal w, const OverlayPalette& pal) {
    struct Spec { bool isSep; const char* label; const char* glyph; const char* action; bool confirm; };
    static constexpr Spec kSpecs[] = {
        {false, "About This PC", "m_about", "about", false},
        {false, "System Settings\xE2\x80\xA6", "m_settings", "settings", false},
        {false, "Wallpaper\xE2\x80\xA6", "photo", "wallpaper", false},
        {true, "", "", "", false},
        {false, "Force Quit\xE2\x80\xA6", "close", "forcequit", false},
        {true, "", "", "", false},
        {false, "Sleep", "m_sleep", "sleep", false},
        {false, "Restart\xE2\x80\xA6", "m_restart", "restart", true},
        {false, "Shut Down\xE2\x80\xA6", "m_power", "shutdown", true},
        {true, "", "", "", false},
        {false, "Lock Screen", "m_lock", "lock", false},
        {false, "Log Out\xE2\x80\xA6", "m_logout", "logout", true},
    };

    constexpr qreal kPadX = menu_style::kPadX, kPadY = menu_style::kPadY;
    constexpr qreal kSepPadV = (kMenuSepH - T::Border::Hairline) * 0.5;

    auto root = ui::VStack().padding(kPadY, kPadX).spacing(T::Space::None);
    m_menuRows.reserve(std::size(kSpecs));

    for (int i = 0; i < static_cast<int>(std::size(kSpecs)); ++i) {
        const auto& s = kSpecs[i];
        MenuRowUi row{s.isSep, s.confirm, QString::fromUtf8(s.label), QString::fromLatin1(s.action),
                      QString::fromLatin1(s.glyph), nullptr, nullptr, nullptr};
        if (s.isSep) {
            root.child(makeHairline(pal.sep, kSepPadV, kSepPadV));
            m_menuRows.push_back(std::move(row));
            continue;
        }

        auto pillBox = ui::Box().bg(pal.accent, T::Radius::Sm).visible(false).ref(row.pill);
        root.child(ui::ZStack().fixedHeight(kMenuRowH).children(
            pillBox,
            ui::HStack()
                .align(FlexAlign::Center).spacing(menu_style::kGlyphGap)
                .padding(T::Space::None, menu_style::kRowPadRight, T::Space::None, menu_style::kRowPadLeft).z(1.0)
                .children(
                    ui::Glyph(row.glyphKind, kMenuGlyphSz).color(pal.fg).ref(row.glyph),
                    ui::Text(row.label).font(T::Type::BodySm).color(pal.fg)
                        .elide(TextElide::Right).maxLines(1).grow(1.0).ref(row.text)),
            ui::HitArea().cursor(Qt::PointingHandCursor).z(2.0)
                .onHover([this, i](bool h) {
                    if (h) m_menuSel = i;
                    else if (m_menuSel == i) m_menuSel = -1;
                    updateSystemMenuVisuals();
                })
                .onClick([this, i]() { activateMenuRow(i); })));
        m_menuRows.push_back(std::move(row));
    }

    auto* mounted = std::move(root).mount(m_body);
    updateSystemMenuVisuals();
    return finalizeRoot(mounted, w);
}

void BarPopoverWindow::updateSystemMenuVisuals() {
    const OverlayPalette pal = currentPalette();
    for (int i = 0; i < static_cast<int>(m_menuRows.size()); ++i) {
        auto& row = m_menuRows[static_cast<std::size_t>(i)];
        if (row.isSep || !row.pill || !row.glyph || !row.text) continue;
        const bool armed = row.confirm && !m_armedAction.isEmpty() && m_armedAction == row.action;
        const bool hot = armed || (m_menuSel == i);
        row.pill->setVisible(hot);
        if (hot) row.pill->setCustomBackground(armed ? pal.danger : pal.accent, T::Radius::Sm);
        row.glyph->setColor(hot ? kWhite : pal.fg);
        row.text->setCustomColor(hot ? kWhite : pal.fg);
        row.text->setText(armed ? QStringLiteral("Click again to confirm") : row.label);
    }
}

void BarPopoverWindow::activateMenuRow(int index) {
    if (index < 0 || index >= static_cast<int>(m_menuRows.size())) return;
    const MenuRowUi row = m_menuRows[static_cast<std::size_t>(index)];
    if (row.isSep) return;
    if (row.confirm && m_armedAction != row.action) {
        m_armedAction = row.action;
        m_menuSel = index;
        updateSystemMenuVisuals();
        return;
    }
    const QString action = row.action;
    closeOverlay();
    if (action == QLatin1String("wallpaper") || action == QLatin1String("forcequit")) {
        emit actionTriggered(action);
    } else if (m_ctx.actions) {
        m_ctx.actions->runSessionAction(action == QLatin1String("about") ? QStringLiteral("settings") : action);
    }
}

void BarPopoverWindow::stepMenuSelection(int delta) {
    const int n = static_cast<int>(m_menuRows.size());
    if (n <= 0) return;
    int cur = m_menuSel;
    for (int step = 0; step < n; ++step) {
        cur = (cur < 0) ? (delta > 0 ? 0 : n - 1) : ((cur + delta + n) % n);
        if (!m_menuRows[static_cast<std::size_t>(cur)].isSep) { m_menuSel = cur; updateSystemMenuVisuals(); return; }
    }
}

qreal BarPopoverWindow::buildCalendar(qreal w, const OverlayPalette& pal) {
    constexpr qreal kPadH = T::Space::Lg, kPadV = 14.0, kGap = T::Space::Sm;
    constexpr qreal kNavSz = 26.0, kBarH = 28.0, kCellH = 30.0, kTodayW = 46.0;
    const QLocale loc = QLocale::system();
    const QDate today = QDate::currentDate();
    if (m_calYear <= 0 || m_calMonth < 1 || m_calMonth > 12) { m_calYear = today.year(); m_calMonth = today.month(); }

    auto resetToday = [this]() {
        const QDate now = QDate::currentDate();
        m_calYear = now.year();
        m_calMonth = now.month();
        updateCalendarGrid();
    };
    auto shiftMonth = [this](int delta) {
        const QDate shifted = QDate(m_calYear, m_calMonth, 1).addMonths(delta);
        m_calYear = shifted.year();
        m_calMonth = shifted.month();
        updateCalendarGrid();
    };

    FlexItem* todayPill = nullptr;
    auto todayPillBox = ui::Box().curve(CornerCurve::Circular).bg(pal.btnOff, 11.0).ref(todayPill);
    auto todayBtn = ui::ZStack().fixedSize(kTodayW, 22.0).ref(m_calTodayBtn).children(
        todayPillBox,
        ui::Text(QStringLiteral("Today")).font(T::Type::Caption, QFont::DemiBold).color(pal.fg)
            .align(TextAlign::Center).z(1.0),
        ui::HitArea().cursor(Qt::PointingHandCursor).z(2.0)
            .onHover([todayPill, pal](bool h) { todayPill->setCustomBackground(h ? pal.btnHover : pal.btnOff, 11.0); })
            .onClick(resetToday));

    const bool mondayFirst = m_ctx.settings && m_ctx.settings->bar().weekStartsMonday.get();
    const bool showWeekNumbers = m_ctx.settings && m_ctx.settings->bar().showWeekNumbers.get();
    constexpr qreal kWeekColW = T::ControlSize::Sm;
    constexpr qreal kDowH = T::Space::Xl;

    auto* dowGrid = ui::Grid().columns(7).cellHeight(kDowH).get();
    for (int col = 0; col < 7; ++col) {
        const int dow = ((mondayFirst ? 0 : 6) + col) % 7 + 1;
        QString label = loc.dayName(dow, QLocale::ShortFormat);
        if (label.size() > 2) label = label.left(2);
        dowGrid->addChild(ui::Text(label).font(T::Type::Caption, QFont::DemiBold).color(pal.fg2).align(TextAlign::Center));
    }

    auto* daysGrid = ui::Grid().columns(7).cellHeight(kCellH).get();
    m_calCells.clear();
    m_calCells.reserve(42);
    for (int i = 0; i < 42; ++i) {
        FlexItem* pill = nullptr;
        Label* lbl = nullptr;
        daysGrid->addChild(ui::ZStack().children(
            ui::Box().fixedSize(kCalPillSz, kCalPillSz).curve(CornerCurve::Circular)
                .bg(pal.accent, kCalPillSz * 0.5).visible(false).zAlign(ZAlign::Center).ref(pill),
            ui::Text().font(T::Type::BodySm).color(pal.fg).align(TextAlign::Center).z(1.0).ref(lbl)));
        m_calCells.push_back(CalendarCellUi{pill, lbl});
    }

    m_calWeekLabels.clear();
    ui::Child dowRow = ui::Child(dowGrid);
    ui::Child daysRow = ui::Child(daysGrid);
    if (showWeekNumbers) {
        dowRow = ui::HStack().spacing(T::Space::Xs).align(FlexAlign::Center).children(
            ui::Box().fixedSize(kWeekColW, kDowH),
            ui::Child(dowGrid, 1.0));

        auto weekCol = ui::VStack().fixedWidth(kWeekColW).spacing(T::Space::None);
        m_calWeekLabels.reserve(6);
        for (int row = 0; row < 6; ++row) {
            Label* wkLbl = nullptr;
            weekCol.child(
                ui::HStack().fixedSize(kWeekColW, kCellH).align(FlexAlign::Center).children(
                    ui::Text().font(T::Type::Caption, QFont::Medium)
                        .color(ColorRole::TextMuted).align(TextAlign::Center).grow(1.0).ref(wkLbl)));
            m_calWeekLabels.push_back(wkLbl);
        }

        daysRow = ui::HStack().spacing(T::Space::Xs).align(FlexAlign::Start).children(
            std::move(weekCol),
            ui::Child(daysGrid, 1.0));
    }

    auto* root = ui::VStack()
        .padding(kPadV, kPadH).spacing(kGap)
        .children(
            ui::VStack().spacing(T::Space::Xs).children(
                makeSingleLineRow(16.0, loc.toString(today, QStringLiteral("dddd")),
                                  T::Type::Label, QFont::DemiBold, pal.fg2, T::Space::None),
                ui::ZStack().fixedHeight(28.0).children(
                    ui::Text(loc.toString(today, QStringLiteral("d MMMM yyyy")))
                        .font(22, QFont::DemiBold).color(pal.fg).elide(TextElide::Right).maxLines(1),
                    ui::HitArea().cursor(Qt::PointingHandCursor).z(2.0).onClick(resetToday))),
            ui::HStack().fixedHeight(kBarH).align(FlexAlign::Center).spacing(T::Space::Xs).children(
                ui::Text().font(T::Type::Body, QFont::DemiBold).color(pal.fg)
                    .elide(TextElide::Right).maxLines(1).grow(1.0).ref(m_calMonthLabel),
                todayBtn,
                makeCircleGlyphBtn(kNavSz, 14.0, QStringLiteral("chevL"), pal, [shiftMonth]() { shiftMonth(-1); }),
                makeCircleGlyphBtn(kNavSz, 14.0, QStringLiteral("chevR"), pal, [shiftMonth]() { shiftMonth(1); })),
            ui::VStack().spacing(T::Space::Xs).children(dowRow, daysRow))
        .mount(m_body);

    updateCalendarGrid();
    return finalizeRoot(root, w);
}

void BarPopoverWindow::updateCalendarGrid() {
    if (m_calCells.size() != 42) return;
    const OverlayPalette pal = currentPalette();
    const QLocale loc = QLocale::system();
    const QDate today = QDate::currentDate();
    const QDate first(m_calYear, m_calMonth, 1);
    const bool mondayFirst = m_ctx.settings && m_ctx.settings->bar().weekStartsMonday.get();
    const QDate start = first.addDays(-(mondayFirst ? (first.dayOfWeek() - 1) : (first.dayOfWeek() % 7)));

    if (m_calMonthLabel) {
        m_calMonthLabel->setText(loc.monthName(m_calMonth, QLocale::LongFormat) + QLatin1Char(' ') + QString::number(m_calYear));
    }
    if (m_calTodayBtn) m_calTodayBtn->setVisible(m_calYear != today.year() || m_calMonth != today.month());

    for (int i = 0; i < 42; ++i) {
        const QDate d = start.addDays(i);
        const bool inMonth = (d.month() == m_calMonth && d.year() == m_calYear);
        const bool isToday = (d == today);
        auto& cell = m_calCells[static_cast<std::size_t>(i)];
        cell.pill->setVisible(isToday);
        if (isToday) cell.pill->setCustomBackground(pal.accent, kCalPillSz * 0.5);
        cell.text->setText(QString::number(d.day()));
        cell.text->setFontWeight(isToday ? QFont::DemiBold : QFont::Normal);
        cell.text->setCustomColor(isToday ? kWhite : (inMonth ? pal.fg : pal.fg3));
    }

    if (m_calWeekLabels.size() == 6) {
        for (int row = 0; row < 6; ++row) {
            if (auto* wkLbl = m_calWeekLabels[static_cast<std::size_t>(row)]) {
                // Mid-row date (Thu for Mon-start, Wed for Sun-start) always belongs to the row's ISO week.
                const int isoWeek = start.addDays(row * 7 + 3).weekNumber();
                wkLbl->setText(QString::number(isoWeek));
            }
        }
    }
}

qreal BarPopoverWindow::buildVolume(qreal w, const OverlayPalette& pal) {
    constexpr qreal kSliderH = 26.0;
    QColor fillColor = kWhite;
    fillColor.setAlpha(pal.dark ? 235 : 245);

    QQuickItem* outputList = nullptr;
    const QVariantList& sinks = m_ctx.systemState ? m_ctx.systemState->sinks() : QVariantList{};
    const QString& defSink = m_ctx.systemState ? m_ctx.systemState->defaultSink() : QString{};
    if (sinks.isEmpty()) {
        outputList = makeSingleLineRow(30.0, QStringLiteral("No output devices"), T::Type::Label, QFont::Normal, pal.fg2);
    } else {
        auto* scroll = makeScrollList(sinks.size());
        for (const QVariant& entry : sinks) {
            const QVariantMap m = entry.toMap();
            QString name = m.value(QStringLiteral("name")).toString();
            if (name.isEmpty()) name = m.value(QStringLiteral("id")).toString();
            QString desc = m.value(QStringLiteral("description")).toString();
            if (desc.isEmpty()) desc = m.value(QStringLiteral("label")).toString();
            if (desc.isEmpty()) desc = name;
            const bool isDef = defSink.isEmpty()
                ? m.value(QStringLiteral("default")).toBool() || m.value(QStringLiteral("isDefault")).toBool()
                    || m.value(QStringLiteral("active")).toBool()
                : name == defSink;

            scroll->content()->addChild(makeRow(pal, {
                .glyph = sinkGlyph(desc, name), .title = desc, .rightText = {},
                .rightGlyph = isDef ? QStringLiteral("check") : QString(),
                .badgeBg = isDef ? kWhite : pal.btnOff, .badgeFg = isDef ? kDarkInk : pal.fg,
                .titleColor = pal.fg, .rightGlyphColor = pal.accent, .interactive = true,
                .onClick = [this, name]() {
                    if (!m_ctx.actions || name.isEmpty()) return;
                    m_ctx.actions->setDefaultAudioSink(name);
                    if (m_ctx.systemState) m_ctx.systemState->refreshAudio();
                    rebuildContent();
                },
            }));
        }
        outputList = scroll;
    }

    auto* root = ui::VStack()
        .padding(kPad).spacing(T::Space::None)
        .children(
            ui::VStack().spacing(T::Space::Xs).children(
                ui::HStack().fixedHeight(24.0).align(FlexAlign::Center).padding(T::Space::None, T::Space::Sm).children(
                    ui::Text(QStringLiteral("Sound")).font(T::Type::Body, QFont::DemiBold).color(pal.fg).grow(1.0),
                    ui::Text().font(T::Type::Label).color(pal.fg2).align(TextAlign::End).fixedWidth(48.0).ref(m_volPctLabel)),
                ui::HStack().fixedHeight(kSliderH).align(FlexAlign::Center).spacing(T::Space::Sm)
                    .padding(T::Space::None, T::Space::Xs)
                    .children(
                        makeCircleGlyphBtn(kSliderH, 16.0, QStringLiteral("speaker"), pal, [this]() {
                            if (m_ctx.systemState) m_ctx.systemState->toggleMute();
                        }, &m_volMuteGlyph),
                        ui::Capsule(CapsuleSlider::Style::CapsuleHorizontal)
                            .height(kSliderH).colors(pal.track, fillColor).grow(1.0).ref(m_volSlider)
                            .onChanged([this](double v) {
                                if (!m_ctx.systemState) return;
                                const double vol = std::clamp(v, 0.0, 1.0) * policy::maxSinkVolume(m_ctx);
                                m_ctx.systemState->setVolume(vol, vol <= 0.001);
                            }))),
            makeHairline(pal.sep, 10.0, 6.0),
            ui::VStack().spacing(T::Space::Xxs).children(
                makeSingleLineRow(20.0, QStringLiteral("Output"), T::Type::Label, QFont::DemiBold, pal.fg2),
                outputList),
            makeSettingsFooterRow(QStringLiteral("Sound Settings\u2026"), pal, this, m_ctx.actions))
        .mount(m_body);

    syncVolumeControls();
    return finalizeRoot(root, w);
}

void BarPopoverWindow::syncVolumeControls() {
    const double maxVol = policy::maxSinkVolume(m_ctx);
    const bool muted = m_ctx.systemState ? m_ctx.systemState->muted() : false;
    const double rawVol = m_ctx.systemState ? m_ctx.systemState->volume() : 0.5;
    const double shownVol = muted ? 0.0 : std::clamp(rawVol, 0.0, maxVol);
    const double sliderVal = std::clamp(shownVol / maxVol, 0.0, 1.0);
    const bool boosted = !muted && shownVol > 1.001;
    const OverlayPalette pal = currentPalette();
    if (m_volSlider) m_volSlider->setValue(sliderVal);
    if (m_volPctLabel) {
        m_volPctLabel->setText(QStringLiteral("%1%").arg(qRound(shownVol * 100.0)));
        m_volPctLabel->setCustomColor(boosted ? resolveColor(ColorRole::Warning) : pal.fg2);
    }
    if (m_volMuteGlyph) {
        m_volMuteGlyph->setLevel(sys::speakerGlyphLevel(shownVol, muted));
        m_volMuteGlyph->setColor(muted ? pal.fg2 : pal.fg);
    }
}

qreal BarPopoverWindow::buildWifi(qreal w, const OverlayPalette& pal) {
    const auto* st = m_ctx.systemState;
    const bool ethUp = st ? st->ethernetUp() : false;
    const bool wifiPresent = st ? st->wifiPresent() : false;
    const bool wifiOn = st ? st->wifiOn() : false;
    const QString wifiSsid = st ? st->wifiSsid() : QString();
    const int wifiSignal = st ? st->wifiSignal() : 0;
    const QVariantList& wifiAps = st ? st->wifiAps() : QVariantList{};
    constexpr qreal kHdrH = 30.0;

    ui::Child toggleCtrl = ui::Child::none();
    if (wifiPresent) {
        toggleCtrl = ui::Toggle().checked(wifiOn).onToggled([this](bool on) {
            if (m_ctx.systemState) m_ctx.systemState->setWifiEnabled(on);
        });
    }

    auto root = ui::VStack()
        .padding(kPad).spacing(T::Space::None)
        .children(
            ui::HStack().fixedHeight(kHdrH).align(FlexAlign::Center)
                .padding(T::Space::None, T::Space::Xs, T::Space::None, T::Space::Sm)
                .children(
                    ui::Text(wifiPresent ? QStringLiteral("Wi-Fi") : QStringLiteral("Network"))
                        .font(T::Type::Body, QFont::DemiBold).color(pal.fg).grow(1.0),
                    toggleCtrl),
            makeHairline(pal.sep, 5.0, 5.0));

    if (ethUp || (wifiOn && !wifiSsid.isEmpty())) {
        root.child(ui::VStack().padding(T::Space::None, T::Space::None, T::Space::Xs, T::Space::None).children(
            makeRow(pal, {
                .glyph = ethUp ? QStringLiteral("ethernet") : QStringLiteral("wifi"),
                .title = ethUp ? QStringLiteral("Ethernet") : wifiSsid,
                .rightText = QStringLiteral("Connected"), .rightGlyph = {},
                .badgeBg = kWhite, .badgeFg = pal.accent, .titleColor = pal.fg, .rightGlyphColor = {},
                .weight = ethUp ? QFont::Normal : QFont::DemiBold,
                .level = ethUp ? 3.0 : sys::wifiSignalLevel(wifiSignal, true),
            })));
    }

    if (wifiPresent && wifiOn) {
        QVector<QVariantMap> aps;
        aps.reserve(wifiAps.size());
        for (const QVariant& entry : wifiAps) {
            const QVariantMap ap = entry.toMap();
            if (!ap.value(QStringLiteral("ssid")).toString().isEmpty()) aps.push_back(ap);
        }

        QQuickItem* listItem = nullptr;
        if (aps.isEmpty()) {
            listItem = makeSingleLineRow(30.0, QStringLiteral("No networks found"), T::Type::Label, QFont::Normal, pal.fg2);
        } else {
            auto* scroll = makeScrollList(aps.size());
            for (const QVariantMap& ap : aps) {
                const QString ssid = ap.value(QStringLiteral("ssid")).toString();
                const int sig = ap.value(QStringLiteral("signal"), 0).toInt();
                const bool active = ap.value(QStringLiteral("active"), false).toBool()
                    || (!wifiSsid.isEmpty() && ssid == wifiSsid);
                const bool secure = ap.value(QStringLiteral("secure"), false).toBool();
                const bool busy = (!m_connectingSsid.isEmpty() && m_connectingSsid == ssid);

                scroll->content()->addChild(makeRow(pal, {
                    .glyph = QStringLiteral("wifi"), .title = ssid,
                    .rightText = busy ? QStringLiteral("Connecting\u2026") : QString(),
                    .rightGlyph = (!busy && active) ? QStringLiteral("check")
                                                    : ((!busy && secure) ? QStringLiteral("lock") : QString()),
                    .badgeBg = active ? kWhite : pal.btnOff, .badgeFg = active ? pal.accent : pal.fg,
                    .titleColor = pal.fg, .rightGlyphColor = active ? pal.accent : pal.fg2,
                    .level = sys::wifiSignalLevel(sig, true), .interactive = true, .busy = busy,
                    .onClick = [this, ssid, busy]() {
                        if (busy || !m_ctx.network) return;
                        m_connectingSsid = ssid;
                        m_ctx.network->connectWifi(ssid);
                        QMetaObject::invokeMethod(this, &BarPopoverWindow::rebuildContent, Qt::QueuedConnection);
                    },
                }));
            }
            listItem = scroll;
        }

        root.child(ui::VStack().spacing(T::Space::Xxs).children(
            makeSingleLineRow(20.0, QStringLiteral("Networks"), T::Type::Label, QFont::DemiBold, pal.fg2),
            listItem));
    } else if (!ethUp) {
        root.child(makeSingleLineRow(30.0,
                                     wifiPresent ? QStringLiteral("Wi-Fi is Off") : QStringLiteral("Not Connected"),
                                     T::Type::Label, QFont::Normal, pal.fg2));
    }

    root.child(makeSettingsFooterRow(QStringLiteral("Network Settings\u2026"), pal, this, m_ctx.actions));

    return finalizeRoot(std::move(root).mount(m_body), w);
}

qreal BarPopoverWindow::buildBluetooth(qreal w, const OverlayPalette& pal) {
    const bool hasAdapter = m_ctx.systemState ? m_ctx.systemState->btPresent() : sys::detectBluetoothAdapter();
    const bool btReady = m_ctx.systemState ? m_ctx.systemState->btOn() : false;
    constexpr qreal kHdrH = 30.0;

    auto* root = ui::VStack()
        .padding(kPad).spacing(T::Space::None)
        .children(
            ui::HStack().fixedHeight(kHdrH).align(FlexAlign::Center).spacing(T::Space::Sm)
                .padding(T::Space::None, T::Space::Sm)
                .children(
                    ui::Text(QStringLiteral("Bluetooth")).font(T::Type::Body, QFont::DemiBold).color(pal.fg).grow(1.0),
                    ui::Text(!hasAdapter ? QStringLiteral("No Adapter")
                                         : (btReady ? QStringLiteral("Available") : QStringLiteral("Unavailable")))
                        .font(T::Type::Label).color(pal.fg2).align(TextAlign::End)),
            makeHairline(pal.sep, 5.0, 5.0),
            makeRow(pal, {
                .glyph = QStringLiteral("bluetooth"),
                .title = !hasAdapter ? QStringLiteral("No Bluetooth adapter detected")
                                     : (btReady ? QStringLiteral("Bluetooth is available")
                                                : QStringLiteral("Bluetooth service unavailable")),
                .rightText = {}, .rightGlyph = {},
                .badgeBg = btReady ? kWhite : pal.btnOff, .badgeFg = btReady ? pal.accent : pal.fg2,
                .titleColor = btReady ? pal.fg : pal.fg2, .rightGlyphColor = {}, .flag = !btReady,
            }),
            makeSettingsFooterRow(QStringLiteral("Bluetooth Settings\u2026"), pal, this, m_ctx.actions))
        .mount(m_body);

    return finalizeRoot(root, w);
}

void BarPopoverWindow::ensureA11yBridge() {
    if (m_a11yBridge) return;
    m_a11yBridge = new A11yBridge(this);
    connect(m_a11yBridge, &A11yBridge::speechStatusReady, this, [this](const QVariantMap& st) {
        m_orcaRunning = st.value(QStringLiteral("orcaRunning")).toBool();
        if (isOpen() && m_kind == PopoverKind::Accessibility) {
            syncAccessibilityControls();
        }
    });
}

void BarPopoverWindow::syncAccessibilityControls() {
    if (m_syncingA11y) return;
    m_syncingA11y = true;
    const auto* s = m_ctx.settings;
    if (m_a11yHighContrast) {
        m_a11yHighContrast->setChecked(s && s->appearance().highContrast.get());
    }
    if (m_a11yScreenReader) {
        m_a11yScreenReader->setChecked(m_orcaRunning);
    }
    if (m_a11yReduceMotion) {
        m_a11yReduceMotion->setChecked(s && s->appearance().reduceMotion.get());
    }
    if (m_a11yVisualAlerts) {
        m_a11yVisualAlerts->setChecked(s && s->accessibility().visualAlerts.get());
    }
    if (m_a11yLargeCursor) {
        m_a11yLargeCursor->setChecked(s && s->appearance().cursorSize.get() >= kLargeCursorThreshold);
    }
    m_syncingA11y = false;
}

qreal BarPopoverWindow::buildAccessibility(qreal w, const OverlayPalette& pal) {
    ensureA11yBridge();

    auto makeA11yRow = [&](IconId icon, const QString& title, bool initialChecked,
                           Switch*& switchRef, std::function<void(bool)> onToggled) {
        return ui::HStack()
            .fixedHeight(T::ControlSize::RowCompact)
            .align(FlexAlign::Center)
            .spacing(T::Space::Sm)
            .padding(T::Space::None, T::Space::Sm)
            .children(
                ui::Icon(icon).iconSize(T::Space::Lg).color(pal.fg2),
                ui::Text(title)
                    .font(T::Type::BodySm)
                    .color(pal.fg)
                    .elide(TextElide::Right)
                    .maxLines(1)
                    .grow(1.0),
                ui::Toggle()
                    .checked(initialChecked)
                    .ref(switchRef)
                    .onToggled([this, cb = std::move(onToggled)](bool on) {
                        if (m_syncingA11y) return;
                        if (cb) cb(on);
                    }));
    };

    const auto* s = m_ctx.settings;
    const bool highContrast = s && s->appearance().highContrast.get();
    const bool reduceMotion = s && s->appearance().reduceMotion.get();
    const bool visualAlerts = s && s->accessibility().visualAlerts.get();
    const bool largeCursor = s && s->appearance().cursorSize.get() >= kLargeCursorThreshold;

    auto* root = ui::VStack()
        .padding(T::Space::Md)
        .spacing(T::Space::Xxs)
        .children(
            ui::HStack()
                .fixedHeight(T::ControlSize::Sm)
                .align(FlexAlign::Center)
                .spacing(T::Space::Sm)
                .padding(T::Space::None, T::Space::Sm)
                .children(
                    ui::Icon(IconId::Accessibility).iconSize(T::Space::Lg).color(pal.fg2),
                    ui::Text(QStringLiteral("Accessibility"))
                        .font(T::Type::Body, QFont::DemiBold)
                        .color(pal.fg)
                        .grow(1.0)),
            makeHairline(pal.sep, T::Space::Xs, T::Space::Xs),
            makeA11yRow(IconId::Contrast, QStringLiteral("High Contrast"), highContrast, m_a11yHighContrast,
                        [this](bool on) {
                            if (m_ctx.settings) m_ctx.settings->appearance().highContrast.set(on);
                        }),
            makeA11yRow(IconId::Speaker, QStringLiteral("Screen Reader"), m_orcaRunning, m_a11yScreenReader,
                        [this](bool on) {
                            m_orcaRunning = on;
                            ensureA11yBridge();
                            if (m_a11yBridge) (void)m_a11yBridge->setOrca(on);
                        }),
            makeA11yRow(IconId::Sparkles, QStringLiteral("Reduce Motion"), reduceMotion, m_a11yReduceMotion,
                        [this](bool on) {
                            if (m_ctx.settings) m_ctx.settings->appearance().reduceMotion.set(on);
                        }),
            makeA11yRow(IconId::Bell, QStringLiteral("Visual Alerts"), visualAlerts, m_a11yVisualAlerts,
                        [this](bool on) {
                            if (m_ctx.settings) m_ctx.settings->accessibility().visualAlerts.set(on);
                        }),
            makeA11yRow(IconId::Mouse, QStringLiteral("Large Cursor"), largeCursor, m_a11yLargeCursor,
                        [this](bool on) {
                            if (m_ctx.settings) {
                                m_ctx.settings->appearance().cursorSize.set(on ? kLargeCursorSize : kDefaultCursorSize);
                            }
                        }),
            makeSettingsFooterRow(QStringLiteral("Accessibility Settings\u2026"), pal, this, m_ctx.actions,
                                  QStringLiteral("accessibility")))
        .mount(m_body);

    return finalizeRoot(root, w);
}

void BarPopoverWindow::applyGeometryAndSurface(int widthPx, int heightPx) {
    const QScreen* scr = m_screen.data();
    if (!scr) scr = resolveTargetScreen();

    const EdgeMargins edges = overlayEdgeMargins(m_ctx, scr);
    const bool hasExplicitAnchor = (m_anchorLocal.x() >= 0 || m_anchorLocal.y() >= 0);
    const PanelEdge resolvedEdge = (!hasExplicitAnchor && m_edge == PanelEdge::Top && edges.top == 0 && edges.bottom > 0)
        ? PanelEdge::Bottom
        : m_edge;

    LayerSurfaceConfig cfg;
    cfg.layer = LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = QStringLiteral("lerp-bar");
    cfg.screenName = scr ? scr->name() : QString();
    cfg.keyboard = LayerSurfaceConfig::KeyboardMode::Exclusive;
    applyEdgePopoverLayer(cfg, resolvedEdge, m_anchorLocal, QSize(widthPx, heightPx), scr, edges,
                          kEdgeMargin, kTopGap, m_stage,
                          /*startAlignDefault=*/(m_kind == PopoverKind::SystemMenu),
                          /*defaultEndMargin=*/(m_kind == PopoverKind::Calendar ? kEdgeMargin : kDefaultRightMargin));

    const QSizeF sz(static_cast<qreal>(widthPx), static_cast<qreal>(heightPx));
    resize(widthPx, heightPx);
    if (m_stage) m_stage->setSize(sz);
    if (m_body) m_body->setSize(sz);
    m_glass.setGeometry(QRectF(QPointF(0.0, 0.0), sz), m_cornerRadius);
    setLayerConfig(cfg);
    syncGlass();
}

void BarPopoverWindow::applyStageAnim(qreal t) {
    if (!m_stage) return;
    const qreal c = motion::clamp01(t);
    m_stage->setOpacity(c);
    m_stage->setScale(0.95 + 0.05 * c);
}

void BarPopoverWindow::syncGlass() {
    if (m_kind == PopoverKind::None) return;
    m_glass.sync(isGlassEnabled(), isReduceTransparency(), currentPalette());
}

} // namespace lerp::shell

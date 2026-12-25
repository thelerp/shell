#include "panels/PanelModule.hpp"

#include "ShellSystemState.hpp"

#include "overlays/ContextMenuWindow.hpp"
#include "overlays/OverlayUtils.hpp"
#include "panels/modules/DockAppsModule.hpp"
#include "panels/modules/TaskbarModule.hpp"
#include "platform/HyprClient.hpp"
#include "platform/PrivacyMonitor.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"
#include "platform/TrayWatcher.hpp"
#include "plugins/PluginHost.hpp"
#include "surfaces/BarItems.hpp"
#include "ui/ShellGlass.hpp"

#include <lerp/core/AudioBridge.h>
#include <lerp/core/BluetoothBridge.h>
#include <lerp/core/NetworkBridge.h>
#include <lerp/core/PowerBridge.h>
#include <lerp/core/SystemTypes.hpp>
#include <lerp/core/TypedSettings.h>
#include <lerp/kit/Glyphs.hpp>
#include <lerp/kit/LerpKit.hpp>

#include <QCursor>
#include <QDateTime>
#include <QIcon>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace lerp::shell {

using namespace Qt::StringLiterals;
using namespace lerp::kit;
namespace T = lerp::kit::Tokens;

namespace {

constexpr double kVolumeWheelStep = 0.03;
constexpr qreal kTraySlotSz = 26.0;
constexpr qreal kTrayGap = 4.0;
constexpr qreal kTrayIconSz = 16.0;

Label* makeBarLabel(QQuickItem* parent, int px, TextElide elide = TextElide::None) {
    auto* l = new Label(parent);
    l->setFontSize(px);
    l->setFontWeight(QFont::DemiBold);
    l->setMonospace(false);
    l->setElide(elide);
    l->setMaxLines(1);
    return l;
}

// Compact base shared by all BarButton-backed modules.
class BarButtonModule : public PanelModule {
public:
    BarButtonModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb, qreal extent = 28.0)
        : PanelModule(std::move(id), parent)
        , m_ctx(ctx)
        , m_cb(std::move(cb))
        , m_btn(new BarButton(parent))
        , m_extent(extent) {
        m_btn->setCursor(QCursor(Qt::PointingHandCursor));
    }
    ~BarButtonModule() override { delete m_btn; }

    [[nodiscard]] QQuickItem* item() const override { return m_btn; }
    [[nodiscard]] qreal preferredMainExtent(qreal crossAxisPx) const override {
        if (!isModuleVisible()) return 0.0;
        return m_host.formFactor == FormFactor::Vertical ? std::clamp(crossAxisPx - 4.0, 26.0, 38.0) : m_extent;
    }
    void syncTheme(const BarPalette& pal, bool dark) override {
        m_pal = pal;
        m_dark = dark;
        m_btn->setHoverColor(pal.hover);
        applyTheme();
    }

protected:
    virtual void applyTheme() {}

    void setVisibleAndNotify(bool vis) {
        if (setIntrinsicVisible(vis) && m_cb.onGeometryChanged) m_cb.onGeometryChanged();
    }

    void bindAction(QString action) {
        m_btn->onLeftClick = [this, act = std::move(action)](const QPoint&) {
            if (!m_cb.onAction) return;
            const QPoint anchor = panelScreenLocalPos(
                m_btn, QPointF(m_btn->width() * 0.5, m_btn->height() * 0.5), m_host, m_ctx.panels);
            m_cb.onAction(act, anchor, m_host.edge);
        };
    }

    const ShellContext& m_ctx;
    PanelModuleCallbacks m_cb;
    BarButton* m_btn = nullptr;
    BarPalette m_pal;
    bool m_dark = true;
    qreal m_extent = 28.0;
};

struct ActionButtonSpec {
    QString glyphKind;
    IconId lucideIcon = IconId::None;
    qreal iconSz = 16.0;
    qreal btnExtent = 30.0;
    QString action;
    bool followLogoMode = false;
    bool onlyWhenA11yMenu = false;
};

// Unified icon/glyph button module covering logo, launcher, activities, search, control-center, a11y.
class ActionButtonModule final : public BarButtonModule {
public:
    ActionButtonModule(QString id, ActionButtonSpec spec, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : BarButtonModule(std::move(id), ctx, parent, std::move(cb), spec.btnExtent)
        , m_spec(std::move(spec)) {
        if (m_spec.lucideIcon != IconId::None) {
            m_icon = new Icon(m_btn);
            m_icon->setIcon(m_spec.lucideIcon);
            m_icon->setSize(m_spec.iconSz);
        } else {
            m_glyph = new SystemGlyph(m_btn);
            m_glyph->setKind(m_spec.glyphKind);
            m_glyph->setSize(QSizeF(m_spec.iconSz, m_spec.iconSz));
        }
        bindAction(m_spec.action);
        if (m_ctx.settings) {
            if (m_spec.followLogoMode) {
                m_ctx.settings->bar().barLogoMode.observe(this, [this]() { refreshLogo(); });
                refreshLogo();
            }
            if (m_spec.onlyWhenA11yMenu) {
                m_ctx.settings->bar().showA11yMenu.observe(this, [this]() {
                    setVisibleAndNotify(m_ctx.settings->bar().showA11yMenu.get());
                });
                setIntrinsicVisible(m_ctx.settings->bar().showA11yMenu.get());
            }
        }
    }

    void setBounds(const QRectF& r) override {
        BarButtonModule::setBounds(r);
        if (m_glyph) centerIn(m_glyph, r.width(), r.height(), m_spec.iconSz, m_spec.iconSz);
        if (m_icon) centerIn(m_icon, r.width(), r.height(), m_spec.iconSz, m_spec.iconSz);
    }

protected:
    void applyTheme() override {
        if (m_glyph) m_glyph->setColor(m_pal.fg);
        if (m_icon) m_icon->setCustomColor(m_pal.fg);
    }

private:
    void refreshLogo() {
        if (!m_glyph || !m_ctx.settings) return;
        const QString lm = m_ctx.settings->bar().barLogoMode.get().trimmed().toLower();
        m_glyph->setKind(lm == u"lerp" ? u"lerp"_s : u"arch"_s);
    }

    ActionButtonSpec m_spec;
    SystemGlyph* m_glyph = nullptr;
    Icon* m_icon = nullptr;
};

// Edge sliver that toggles Hyprlerp's native show-desktop mode.
class ShowDesktopModule final : public BarButtonModule {
public:
    ShowDesktopModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : BarButtonModule(std::move(id), ctx, parent, std::move(cb), 10.0)
        , m_line(new FlexItem(FlexDirection::Row, m_btn)) {
        m_btn->onLeftClick = [this](const QPoint&) {
            if (m_ctx.hypr) m_ctx.hypr->toggleShowDesktop();
        };
    }

    [[nodiscard]] qreal preferredMainExtent(qreal) const override { return 10.0; }
    void setBounds(const QRectF& r) override {
        BarButtonModule::setBounds(r);
        if (m_host.formFactor == FormFactor::Vertical) {
            m_line->setPosition(QPointF(4.0, 1.0));
            m_line->setSize(QSizeF(std::max<qreal>(4.0, r.width() - 8.0), 1.0));
        } else {
            m_line->setPosition(QPointF(1.0, 6.0));
            m_line->setSize(QSizeF(1.0, std::max<qreal>(6.0, r.height() - 12.0)));
        }
    }

protected:
    void applyTheme() override { m_line->setCustomBackground(m_pal.sep, 0.0); }

private:
    FlexItem* m_line = nullptr;
};

// Workspaces strip (adapts cleanly to Horizontal bars, tall taskbars, and Vertical side rails).
class WorkspacesModule final : public PanelModule {
public:
    WorkspacesModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : PanelModule(std::move(id), parent), m_ctx(ctx), m_cb(std::move(cb)), m_ws(new WsBoxItem(parent)) {
        m_ws->onSelect = [this](int idx) {
            if (m_ctx.hypr && idx >= 0 && idx < m_workspaces.size()) {
                m_ctx.hypr->focusWorkspaceTarget(m_workspaces[idx]);
            }
        };
        m_ws->onStep = [this](int d) {
            if (m_ctx.hypr) m_ctx.hypr->stepWorkspace(d);
        };
        if (m_ctx.hypr) {
            connect(m_ctx.hypr, &HyprClient::monitorsChanged, this, [this]() { rebuild(); });
            connect(m_ctx.hypr, &HyprClient::windowsChanged, this, [this]() { rebuild(); });
        }
        rebuild();
    }

    ~WorkspacesModule() override { delete m_ws; }
    [[nodiscard]] QQuickItem* item() const override { return m_ws; }
    [[nodiscard]] qreal preferredMainExtent(qreal) const override { return m_extent; }
    void syncHostState(const PanelHostState& st) override {
        const bool changed = (m_host.formFactor != st.formFactor || m_host.thicknessPx != st.thicknessPx
                              || m_host.screenName != st.screenName);
        PanelModule::syncHostState(st);
        if (changed) rebuild();
    }
    void syncTheme(const BarPalette& pal, bool) override {
        m_pal = pal;
        rebuild();
    }

private:
    void rebuild() {
        m_workspaces = m_ctx.hypr ? m_ctx.hypr->workspaces() : QVector<WorkspaceState>{};
        if (m_workspaces.isEmpty()) {
            WorkspaceState def;
            def.id = 1;
            def.name = u"1"_s;
            m_workspaces.push_back(std::move(def));
        }

        int activeIdx = 0;
        if (const MonitorState* mon = sys::monitorForScreen(m_ctx.hypr, m_host.screenName)) {
            for (int i = 0; i < m_workspaces.size(); ++i) {
                const auto& ws = m_workspaces[i];
                const bool match = (!mon->activeWorkspaceAddress.isEmpty() && !ws.address.isEmpty())
                    ? (ws.address == mon->activeWorkspaceAddress)
                    : (mon->activeWorkspaceId >= 0 && ws.id == mon->activeWorkspaceId)
                        || (!mon->activeWorkspaceName.isEmpty() && ws.name == mon->activeWorkspaceName);
                if (match) {
                    activeIdx = i;
                    break;
                }
            }
        }
        const qreal next = m_ws->sync(static_cast<int>(m_workspaces.size()), activeIdx, m_pal,
                                      m_host.formFactor == FormFactor::Vertical,
                                      static_cast<qreal>(m_host.thicknessPx));
        if (std::abs(next - m_extent) > 0.5) {
            m_extent = next;
            if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
        }
    }

    const ShellContext& m_ctx;
    PanelModuleCallbacks m_cb;
    WsBoxItem* m_ws = nullptr;
    QVector<WorkspaceState> m_workspaces;
    BarPalette m_pal;
    qreal m_extent = 0.0;
};

// Active Application / Window Title (Horizontal panels only, shrinkable).
class ActiveAppModule final : public PanelModule {
public:
    ActiveAppModule(QString id, bool showWindowTitle, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : PanelModule(std::move(id), parent)
        , m_showWindowTitle(showWindowTitle)
        , m_ctx(ctx)
        , m_cb(std::move(cb))
        , m_label(makeBarLabel(parent, 14, TextElide::Right)) {
        if (m_ctx.hypr) connect(m_ctx.hypr, &HyprClient::activeWindowChanged, this, [this]() { refresh(); });
        refresh();
    }

    ~ActiveAppModule() override { delete m_label; }
    [[nodiscard]] QQuickItem* item() const override { return m_label; }
    [[nodiscard]] ModuleSizePolicy sizePolicy() const noexcept override { return ModuleSizePolicy::Shrinkable; }
    [[nodiscard]] qreal minMainExtent() const noexcept override { return 24.0; }
    [[nodiscard]] qreal preferredMainExtent(qreal) const override {
        return isModuleVisible() ? (std::ceil(m_label->implicitWidth()) + 16.0) : 0.0;
    }
    void setBounds(const QRectF& r) override {
        const qreal lw = std::min<qreal>(std::ceil(m_label->implicitWidth()), std::max<qreal>(0.0, r.width() - 8.0));
        const qreal lh = std::ceil(m_label->implicitHeight());
        m_label->setPosition(QPointF(r.x() + 8.0, r.y() + std::round((r.height() - lh) * 0.5)));
        m_label->setSize(QSizeF(lw, lh));
    }
    void syncHostState(const PanelHostState& st) override {
        PanelModule::syncHostState(st);
        if (setIntrinsicVisible(st.formFactor == FormFactor::Horizontal) && m_cb.onGeometryChanged) {
            m_cb.onGeometryChanged();
        }
    }
    void syncTheme(const BarPalette& pal, bool) override { m_label->setCustomColor(pal.fg); }

private:
    void refresh() {
        QString text = u"Desktop"_s;
        if (m_ctx.hypr) {
            const WindowState& active = m_ctx.hypr->activeWindow();
            if (m_showWindowTitle) {
                const QString title = active.title.trimmed();
                text = !title.isEmpty() ? title : formatActiveAppName(active);
            } else {
                text = formatActiveAppName(active);
            }
        }
        if (text != m_lastText) {
            m_lastText = text;
            m_label->setText(text);
            if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
        }
    }

    bool m_showWindowTitle = false;
    const ShellContext& m_ctx;
    PanelModuleCallbacks m_cb;
    Label* m_label = nullptr;
    QString m_lastText;
};

// System Tray Module (clips cleanly on overflow; adapts to Horizontal & Vertical).
class TrayModule final : public PanelModule {
public:
    TrayModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : PanelModule(std::move(id), parent), m_ctx(ctx), m_cb(std::move(cb)), m_container(new QQuickItem(parent)) {
        m_container->setClip(true);
        if (m_ctx.tray) connect(m_ctx.tray, &TrayWatcher::itemsChanged, this, [this]() { rebuild(); });
        if (m_ctx.settings) {
            auto& bar = m_ctx.settings->bar();
            bar.barTrayHidden.observe(this, [this]() { rebuild(); });
            bar.barTrayOrder.observe(this, [this]() { rebuild(); });
        }
        rebuild();
    }

    ~TrayModule() override {
        clearSlots();
        delete m_container;
    }

    [[nodiscard]] QQuickItem* item() const override { return m_container; }
    [[nodiscard]] qreal preferredMainExtent(qreal) const override {
        if (!isModuleVisible() || m_slots.empty()) return 0.0;
        const qreal n = static_cast<qreal>(m_slots.size());
        return n * kTraySlotSz + std::max<qreal>(0.0, n - 1.0) * kTrayGap;
    }
    void setBounds(const QRectF& r) override {
        PanelModule::setBounds(r);
        const bool vert = (m_host.formFactor == FormFactor::Vertical);
        qreal cur = 0.0;
        for (const auto& s : m_slots) {
            const qreal w = vert ? r.width() : kTraySlotSz;
            const qreal h = vert ? kTraySlotSz : r.height();
            s.btn->setPosition(QPointF(vert ? 0.0 : cur, vert ? cur : 0.0));
            s.btn->setSize(QSizeF(w, h));
            centerIn(s.img, w, h, kTrayIconSz, kTrayIconSz);
            cur += kTraySlotSz + kTrayGap;
        }
    }
    void syncTheme(const BarPalette& pal, bool) override {
        m_pal = pal;
        for (const auto& s : m_slots) s.btn->setHoverColor(pal.hover);
    }

private:
    struct Slot { BarButton* btn = nullptr; ImageView* img = nullptr; };

    void clearSlots() {
        for (const auto& s : m_slots) disposeQuickItem(s.btn);
        m_slots.clear();
    }

    void rebuild() {
        clearSlots();
        if (!m_ctx.tray) {
            setIntrinsicVisible(false);
            return;
        }
        const QStringList hidden = m_ctx.settings ? m_ctx.settings->bar().barTrayHidden.get() : QStringList{};
        const QStringList order = m_ctx.settings ? m_ctx.settings->bar().barTrayOrder.get() : QStringList{};
        const QSet<QString> hiddenSet(hidden.cbegin(), hidden.cend());

        QVector<TrayItem> items;
        for (const TrayItem& it : m_ctx.tray->items()) {
            if (!it.id.isEmpty() && !hiddenSet.contains(it.id)) items.push_back(it);
        }
        if (!order.isEmpty()) {
            std::stable_sort(items.begin(), items.end(), [&](const TrayItem& a, const TrayItem& b) {
                const qsizetype ia = order.indexOf(a.id);
                const qsizetype ib = order.indexOf(b.id);
                if (ia >= 0 && ib >= 0) return ia < ib;
                return ia >= 0;
            });
        }

        for (const TrayItem& ti : items) {
            auto* btn = new BarButton(m_container);
            btn->setHoverColor(m_pal.hover);
            btn->setCursor(QCursor(Qt::PointingHandCursor));
            auto* img = new ImageView(btn);
            img->setSize(QSizeF(kTrayIconSz, kTrayIconSz));
            QImage iconImg = ti.iconPixmap;
            if (iconImg.isNull() && !ti.iconName.isEmpty()) {
                if (const QIcon qic = QIcon::fromTheme(ti.iconName); !qic.isNull()) {
                    iconImg = qic.pixmap(32, 32).toImage();
                }
            }
            if (!iconImg.isNull()) img->setImage(iconImg);
            const QString key = ti.key;
            auto screenPt = [this, btn]() {
                return panelScreenLocalPos(btn, QPointF(btn->width() * 0.5, btn->height() * 0.5), m_host, m_ctx.panels);
            };
            btn->onLeftClick = [this, key, screenPt](const QPoint&) {
                if (m_ctx.tray) { const QPoint p = screenPt(); m_ctx.tray->activate(key, p.x(), p.y()); }
            };
            btn->onRightClick = [this, key, screenPt](const QPoint&) {
                if (!m_ctx.tray) return;
                const QPoint p = screenPt();
                QPointer<TrayModule> guard(this);
                QPointer<QScreen> targetScreen(m_host.screen);
                m_ctx.tray->fetchMenu(key, [guard, targetScreen, key, p](QVector<TrayMenuItem> menuItems) {
                    TrayModule* mod = guard.data();
                    if (!mod || !mod->m_ctx.tray) return;
                    if (menuItems.isEmpty()) {
                        mod->m_ctx.tray->contextMenu(key, p.x(), p.y());
                        return;
                    }
                    QVector<ContextMenuEntry> entries;
                    auto appendItems = [&](auto& self, const QVector<TrayMenuItem>& list, int indent) -> void {
                        for (const TrayMenuItem& mi : list) {
                            if (!mi.visible) continue;
                            if (mi.isSeparator) {
                                if (!entries.isEmpty() && !entries.back().isSep) {
                                    entries.push_back(ContextMenuEntry::separator());
                                }
                                continue;
                            }
                            if (!mi.children.isEmpty()) {
                                if (!mi.label.isEmpty()) {
                                    entries.push_back(ContextMenuEntry::plain(
                                        QString(indent * 2, u' ') + mi.label, nullptr, false, true));
                                }
                                self(self, mi.children, indent + 1);
                                continue;
                            }
                            if (mi.label.isEmpty()) continue;
                            const QString text = QString(indent * 2, u' ') + mi.label;
                            const int itemId = mi.id;
                            auto run = [guard, key, itemId]() {
                                if (TrayModule* m = guard.data(); m && m->m_ctx.tray) {
                                    m->m_ctx.tray->activateMenuItem(key, itemId);
                                }
                            };
                            if (mi.checked) {
                                entries.push_back(ContextMenuEntry::lucide(
                                    text, IconId::Check, std::move(run), false, !mi.enabled));
                            } else {
                                entries.push_back(ContextMenuEntry::plain(
                                    text, std::move(run), false, !mi.enabled));
                            }
                        }
                    };
                    appendItems(appendItems, menuItems, 0);
                    while (!entries.isEmpty() && entries.back().isSep) entries.pop_back();
                    if (entries.isEmpty()) {
                        mod->m_ctx.tray->contextMenu(key, p.x(), p.y());
                        return;
                    }
                    if (!mod->m_menu) {
                        mod->m_menu = std::make_unique<ContextMenuWindow>(mod->m_ctx);
                    }
                    mod->m_menu->openAt(targetScreen.data(), QPointF(p), std::move(entries),
                                        QStringLiteral("lerp-tray-menu"),
                                        QStringLiteral("lerp-tray-dismiss"));
                });
            };
            btn->onMiddleClick = [this, key, screenPt](const QPoint&) {
                if (m_ctx.tray) { const QPoint p = screenPt(); m_ctx.tray->secondaryActivate(key, p.x(), p.y()); }
            };
            m_slots.push_back({btn, img});
        }
        setIntrinsicVisible(!m_slots.empty());
        if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
    }

    const ShellContext& m_ctx;
    PanelModuleCallbacks m_cb;
    QQuickItem* m_container = nullptr;
    std::vector<Slot> m_slots;
    std::unique_ptr<ContextMenuWindow> m_menu;
    BarPalette m_pal;
};

class VolumeModule final : public BarButtonModule {
public:
    VolumeModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : BarButtonModule(std::move(id), ctx, parent, std::move(cb), 28.0)
        , m_glyph(new SystemGlyph(m_btn)) {
        m_glyph->setKind(u"speaker"_s);
        m_glyph->setSize(QSizeF(16.0, 16.0));
        m_glyph->setLevel(2.0);
        bindAction(u"popover:volume"_s);
        m_btn->onMiddleClick = [this](const QPoint&) { toggleMute(); };
        m_btn->onRightClick = [this](const QPoint&) { toggleMute(); };
        m_btn->onWheel = [this](int dy) {
            if (!m_ctx.systemState) return;
            const double cur = m_ctx.systemState->volume();
            const double next = std::clamp(cur + (dy > 0 ? kVolumeWheelStep : -kVolumeWheelStep),
                                           0.0, policy::maxSinkVolume(m_ctx));
            m_ctx.systemState->setVolume(next, next <= 0.001);
            if (m_ctx.showOsd) {
                const bool muted = m_ctx.systemState->muted();
                m_ctx.showOsd(u"volume"_s, muted ? 0.0 : m_ctx.systemState->volume(), muted);
            }
        };
        if (m_ctx.systemState) {
            connect(m_ctx.systemState, &ShellSystemState::audioChanged, this, [this](bool) { syncGlyph(); });
        }
        syncGlyph();
    }

    void setBounds(const QRectF& r) override {
        BarButtonModule::setBounds(r);
        centerIn(m_glyph, r.width(), r.height(), 16.0, 16.0);
    }

protected:
    void applyTheme() override { m_glyph->setColor(m_pal.fg); }

private:
    void syncGlyph() {
        const double vol = m_ctx.systemState ? m_ctx.systemState->volume() : 0.5;
        const bool muted = m_ctx.systemState ? m_ctx.systemState->muted() : false;
        m_glyph->setLevel(sys::speakerGlyphLevel(vol, muted));
    }
    void toggleMute() {
        if (!m_ctx.systemState) return;
        m_ctx.systemState->toggleMute();
        if (m_ctx.showOsd) {
            const bool muted = m_ctx.systemState->muted();
            m_ctx.showOsd(u"volume"_s, muted ? 0.0 : m_ctx.systemState->volume(), muted);
        }
    }

    SystemGlyph* m_glyph = nullptr;
};

// Wi-Fi / Ethernet Module
class WifiModule final : public BarButtonModule {
public:
    WifiModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : BarButtonModule(std::move(id), ctx, parent, std::move(cb), 30.0)
        , m_glyph(new SystemGlyph(m_btn)) {
        m_glyph->setKind(u"wifi"_s);
        m_glyph->setSize(QSizeF(17.0, 17.0));
        bindAction(u"popover:wifi"_s);
        if (m_ctx.systemState) {
            connect(m_ctx.systemState, &ShellSystemState::networkChanged, this, [this](bool) { syncGlyph(); });
        }
        syncGlyph();
    }

    void setBounds(const QRectF& r) override {
        BarButtonModule::setBounds(r);
        centerIn(m_glyph, r.width(), r.height(), 17.0, 17.0);
    }

protected:
    void applyTheme() override { m_glyph->setColor(m_pal.fg); }

private:
    void syncGlyph() {
        const auto* st = m_ctx.systemState;
        const bool wifiPresent = st && st->wifiPresent();
        const bool wifiOn = st && st->wifiOn();
        const bool ethUp = st && st->ethernetUp();
        const qreal level = st ? sys::wifiSignalLevel(st->wifiSignal(), wifiOn && !st->wifiSsid().isEmpty()) : 0.0;
        if (ethUp && !wifiOn) {
            m_glyph->setKind(u"ethernet"_s);
            m_glyph->setLevel(3.0);
        } else {
            m_glyph->setKind(u"wifi"_s);
            m_glyph->setLevel(wifiOn ? level : -1.0);
        }
        setVisibleAndNotify(wifiPresent || ethUp);
    }

    SystemGlyph* m_glyph = nullptr;
};

// Bluetooth Module
class BluetoothModule final : public BarButtonModule {
public:
    BluetoothModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : BarButtonModule(std::move(id), ctx, parent, std::move(cb), 28.0)
        , m_glyph(new SystemGlyph(m_btn)) {
        m_glyph->setKind(u"bluetooth"_s);
        m_glyph->setSize(QSizeF(16.0, 16.0));
        bindAction(u"popover:bluetooth"_s);
        if (m_ctx.bluetooth) {
            connect(m_ctx.bluetooth, &BluetoothBridge::bluetoothChanged, this, [this]() { refresh(); });
            QTimer::singleShot(0, this, [this]() { refresh(); });
        }
        refresh();
    }

    void setBounds(const QRectF& r) override {
        BarButtonModule::setBounds(r);
        centerIn(m_glyph, r.width(), r.height(), 16.0, 16.0);
    }

protected:
    void applyTheme() override { m_glyph->setColor(m_on ? m_pal.fg : m_pal.fg2); }

private:
    void refresh() {
        const bool present = sys::detectBluetoothAdapter();
        m_on = present && m_ctx.bluetooth && m_ctx.bluetooth->available();
        applyTheme();
        setVisibleAndNotify(present);
    }

    SystemGlyph* m_glyph = nullptr;
    bool m_on = false;
};

class BatteryModule final : public BarButtonModule {
public:
    BatteryModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : BarButtonModule(std::move(id), ctx, parent, std::move(cb), 38.0)
        , m_badge(new BatteryBadge(m_btn)) {
        setIntrinsicVisible(false);
        bindAction(u"cc"_s);
        if (m_ctx.power) {
            connect(m_ctx.power, &PowerBridge::batteryStateReady, this, [this](const lerp::core::BatteryInfo& info) {
                m_present = info.present;
                m_pct = std::clamp(info.percent, 0, 100);
                m_charging = (info.status.compare(u"Charging"_s, Qt::CaseInsensitive) == 0)
                    || (info.status.compare(u"Full"_s, Qt::CaseInsensitive) == 0 && info.ac);
                syncBadge();
            });
            connect(m_ctx.power, &PowerBridge::batteryChanged, this, [p = m_ctx.power]() { p->refreshBattery(); });
            m_ctx.power->subscribe();
            m_ctx.power->refreshBattery();
        }
        if (m_ctx.settings) m_ctx.settings->bar().showBatteryPercent.observe(this, [this]() { syncBadge(); });
    }

    [[nodiscard]] qreal preferredMainExtent(qreal) const override {
        if (!isModuleVisible()) return 0.0;
        return m_host.formFactor == FormFactor::Vertical ? 24.0 : (m_badge->badgeWidth() + 10.0);
    }
    void setBounds(const QRectF& r) override {
        BarButtonModule::setBounds(r);
        centerIn(m_badge, r.width(), r.height(), m_badge->badgeWidth(), 13.0);
    }
    void syncHostState(const PanelHostState& st) override {
        const bool orientChanged = (m_host.formFactor != st.formFactor);
        BarButtonModule::syncHostState(st);
        if (orientChanged) syncBadge();
    }

protected:
    void applyTheme() override { syncBadge(); }

private:
    void syncBadge() {
        const bool showPct = (m_host.formFactor == FormFactor::Horizontal)
            && (!m_ctx.settings || m_ctx.settings->bar().showBatteryPercent.get());
        m_badge->sync(m_pct, m_charging, showPct, m_pal);
        setVisibleAndNotify(m_present);
    }

    BatteryBadge* m_badge = nullptr;
    bool m_present = false;
    int m_pct = 100;
    bool m_charging = false;
};

class KeyboardModule final : public BarButtonModule {
public:
    KeyboardModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : BarButtonModule(std::move(id), ctx, parent, std::move(cb), 34.0)
        , m_label(makeBarLabel(m_btn, 12)) {
        m_label->setText(shortKeymapCode(m_ctx.hypr ? m_ctx.hypr->activeKeymap() : QString()));
        auto cycle = [this](const QString& dir) {
            if (!m_ctx.hypr) return;
            const QString kb = m_ctx.hypr->mainKeyboardName().isEmpty() ? u"all"_s : m_ctx.hypr->mainKeyboardName();
            m_ctx.hypr->requestJsonAsync(u"switchxkblayout %1 %2"_s.arg(kb, dir), nullptr);
        };
        m_btn->onLeftClick = [cycle](const QPoint&) { cycle(u"next"_s); };
        m_btn->onWheel = [cycle](int dy) { cycle(dy > 0 ? u"prev"_s : u"next"_s); };
        if (m_ctx.hypr) {
            connect(m_ctx.hypr, &HyprClient::keymapChanged, this, [this](const QString& km) {
                m_label->setText(shortKeymapCode(km));
                if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
            });
        }
    }

    void setBounds(const QRectF& r) override {
        BarButtonModule::setBounds(r);
        centerIn(m_label, r.width(), r.height(), std::ceil(m_label->implicitWidth()), std::ceil(m_label->implicitHeight()));
    }

protected:
    void applyTheme() override { m_label->setCustomColor(m_pal.fg); }

private:
    Label* m_label = nullptr;
};

class RecordingModule final : public BarButtonModule {
public:
    RecordingModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : BarButtonModule(std::move(id), ctx, parent, std::move(cb), 48.0)
        , m_pill(new FlexItem(FlexDirection::Row, m_btn))
        , m_dot(new FlexItem(FlexDirection::Row, m_pill))
        , m_label(makeBarLabel(m_pill, 11)) {
        const QColor red = roleColor(ColorRole::Danger);
        const QColor fg = Theme::readableOn(red);
        m_pill->setCustomBackground(withAlpha(red, 224), 9.0);
        m_dot->setCustomBackground(fg, 3.0);
        m_dot->setSize(QSizeF(6.0, 6.0));
        m_label->setCustomColor(fg);
        m_label->setText(u"0:00"_s);
        setIntrinsicVisible(false);
        bindAction(u"record"_s);
        if (m_ctx.privacy) {
            connect(m_ctx.privacy, &PrivacyMonitor::changed, this, [this]() { refresh(); });
            refresh();
        }
    }

    [[nodiscard]] qreal preferredMainExtent(qreal) const override {
        if (!isModuleVisible()) return 0.0;
        if (m_host.formFactor == FormFactor::Vertical) return 24.0;
        return std::max<qreal>(44.0, std::ceil(m_label->implicitWidth()) + 22.0) + 4.0;
    }
    void setBounds(const QRectF& r) override {
        BarButtonModule::setBounds(r);
        if (m_host.formFactor == FormFactor::Vertical) {
            m_label->setVisible(false);
            centerIn(m_pill, r.width(), r.height(), 18.0, 18.0);
            centerIn(m_dot, 18.0, 18.0, 6.0, 6.0);
            return;
        }
        m_label->setVisible(true);
        const qreal lw = std::ceil(m_label->implicitWidth());
        const qreal lh = std::ceil(m_label->implicitHeight());
        const qreal pillW = std::max<qreal>(44.0, r.width() - 4.0);
        constexpr qreal pillH = 18.0;
        m_pill->setPosition(QPointF(2.0, std::round((r.height() - pillH) * 0.5)));
        m_pill->setSize(QSizeF(pillW, pillH));
        m_dot->setPosition(QPointF(6.0, std::round((pillH - 6.0) * 0.5)));
        m_label->setPosition(QPointF(16.0, std::round((pillH - lh) * 0.5)));
        m_label->setSize(QSizeF(lw, lh));
    }

private:
    void refresh() {
        const bool rec = m_ctx.privacy && m_ctx.privacy->recording();
        if (rec) m_label->setText(m_ctx.privacy->formattedRecordingTime());
        setVisibleAndNotify(rec);
    }

    FlexItem* m_pill = nullptr;
    FlexItem* m_dot = nullptr;
    Label* m_label = nullptr;
};

class PrivacyModule final : public PanelModule {
public:
    PrivacyModule(QString id, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : PanelModule(std::move(id), parent), m_ctx(ctx), m_cb(std::move(cb)), m_box(new QQuickItem(parent)) {
        setIntrinsicVisible(false);
        for (int i = 0; i < 3; ++i) {
            auto* dot = new FlexItem(FlexDirection::Row, m_box);
            dot->setSize(QSizeF(6.0, 6.0));
            dot->setVisible(false);
            m_dots.push_back(dot);
        }
        if (m_ctx.privacy) {
            connect(m_ctx.privacy, &PrivacyMonitor::changed, this, [this]() { refresh(); });
            refresh();
        }
    }

    ~PrivacyModule() override { delete m_box; }
    [[nodiscard]] QQuickItem* item() const override { return m_box; }
    [[nodiscard]] qreal preferredMainExtent(qreal) const override {
        return (isModuleVisible() && m_count > 0) ? (static_cast<qreal>(m_count) * 9.0 - 1.0) : 0.0;
    }
    void setBounds(const QRectF& r) override {
        PanelModule::setBounds(r);
        const bool vert = (m_host.formFactor == FormFactor::Vertical);
        for (int i = 0; i < m_count; ++i) {
            auto* d = m_dots[static_cast<std::size_t>(i)];
            d->setPosition(vert ? QPointF(std::round((r.width() - 6.0) * 0.5), static_cast<qreal>(i) * 9.0)
                                : QPointF(static_cast<qreal>(i) * 9.0, std::round((r.height() - 6.0) * 0.5)));
        }
    }

private:
    void refresh() {
        const QVector<QColor> dots = m_ctx.privacy ? m_ctx.privacy->indicatorDots() : QVector<QColor>{};
        m_count = static_cast<int>(std::min<qsizetype>(dots.size(), static_cast<qsizetype>(m_dots.size())));
        for (int i = 0; i < static_cast<int>(m_dots.size()); ++i) {
            auto* d = m_dots[static_cast<std::size_t>(i)];
            if (i < m_count) {
                d->setCustomBackground(dots[i], 3.0);
                d->setVisible(true);
            } else {
                d->setVisible(false);
            }
        }
        setIntrinsicVisible(m_count > 0);
        if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
    }

    const ShellContext& m_ctx;
    PanelModuleCallbacks m_cb;
    QQuickItem* m_box = nullptr;
    std::vector<FlexItem*> m_dots;
    int m_count = 0;
};

// Supports 1-line, 2-line stacked time+date, and vertical HH/mm layouts.
// Config: { lines: 1|2, format: "...", dateFormat: "...", clickAction: "notif"|"popover:calendar" }
class ClockModule final : public BarButtonModule {
public:
    ClockModule(const PanelModuleConfig& cfg, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : BarButtonModule(cfg.id, ctx, parent, std::move(cb), 64.0)
        , m_primary(makeBarLabel(m_btn, 14))
        , m_secondary(makeBarLabel(m_btn, 11))
        , m_lines(std::clamp(cfg.config.value(u"lines"_s, 1).toInt(), 1, 2))
        , m_cfgFormat(cfg.config.value(u"format"_s).toString().trimmed())
        , m_cfgDateFormat(cfg.config.value(u"dateFormat"_s).toString().trimmed()) {
        m_primary->setLetterSpacing(0.1);
        m_secondary->setFontWeight(QFont::Medium);
        m_secondary->setVisible(false);
        const QString clickAct = cfg.config.value(u"clickAction"_s, u"notif"_s).toString().trimmed();
        bindAction(clickAct.isEmpty() ? u"notif"_s : clickAct);

        m_timer.setSingleShot(true);
        connect(&m_timer, &QTimer::timeout, this, [this]() { updateClock(); });
        if (m_ctx.settings) {
            auto& bar = m_ctx.settings->bar();
            bar.use24h.observe(this, [this]() { updateClock(); });
            bar.showDate.observe(this, [this]() { updateClock(); });
            bar.showWeekDay.observe(this, [this]() { updateClock(); });
            bar.showSeconds.observe(this, [this]() { updateClock(); });
        }
        if (m_ctx.plugins) {
            connect(&m_ctx.plugins->registry(), &plugin::PluginRegistry::pluginSettingChanged, this,
                    [this](const QString& pid, const QString&) {
                        if (pid == u"lerp.clock") updateClock();
                    });
        }
        updateClock();
    }

    ~ClockModule() override { m_timer.stop(); }

    [[nodiscard]] qreal preferredMainExtent(qreal) const override {
        if (!isModuleVisible()) return 0.0;
        if (m_host.formFactor == FormFactor::Vertical) return 38.0;
        const qreal w1 = std::ceil(m_primary->implicitWidth());
        const qreal w2 = m_secondary->isVisible() ? std::ceil(m_secondary->implicitWidth()) : 0.0;
        return std::max(w1, w2) + 16.0;
    }

    void setBounds(const QRectF& r) override {
        BarButtonModule::setBounds(r);
        const qreal w1 = std::ceil(m_primary->implicitWidth());
        const qreal h1 = std::ceil(m_primary->implicitHeight());
        if (m_secondary->isVisible()) {
            const qreal w2 = std::ceil(m_secondary->implicitWidth());
            const qreal h2 = std::ceil(m_secondary->implicitHeight());
            const qreal totalH = h1 + h2 + 1.0;
            const qreal topY = std::round((r.height() - totalH) * 0.5);
            m_primary->setPosition(QPointF(std::round((r.width() - w1) * 0.5), topY));
            m_primary->setSize(QSizeF(w1, h1));
            m_secondary->setPosition(QPointF(std::round((r.width() - w2) * 0.5), topY + h1 + 1.0));
            m_secondary->setSize(QSizeF(w2, h2));
        } else {
            centerIn(m_primary, r.width(), r.height(), w1, h1, 0.5);
        }
    }

    void syncHostState(const PanelHostState& st) override {
        const bool changed = (m_host.formFactor != st.formFactor || m_host.thicknessPx != st.thicknessPx);
        BarButtonModule::syncHostState(st);
        if (changed) updateClock();
    }

protected:
    void applyTheme() override {
        m_primary->setCustomColor(m_pal.fg);
        m_secondary->setCustomColor(m_pal.fg2);
    }

private:
    void updateClock() {
        const auto* bar = m_ctx.settings ? &m_ctx.settings->bar() : nullptr;
        bool use24h = bar ? bar->use24h.get() : true;
        bool showDate = bar ? bar->showDate.get() : true;
        bool showWeekDay = bar ? bar->showWeekDay.get() : true;
        bool showSeconds = bar ? bar->showSeconds.get() : false;
        QString customFmt = m_cfgFormat;

        if (m_ctx.plugins) {
            if (auto* st = m_ctx.plugins->registry().settingsStore(u"lerp.clock"_s)) {
                if (customFmt.isEmpty()) customFmt = st->value(u"customFormat"_s).toString().trimmed();
                if (const QVariant v = st->value(u"use24h"_s); v.isValid()) use24h = v.toBool();
                if (const QVariant v = st->value(u"showDate"_s); v.isValid()) showDate = v.toBool();
                if (const QVariant v = st->value(u"showWeekday"_s); v.isValid()) showWeekDay = v.toBool();
                if (const QVariant v = st->value(u"showSeconds"_s); v.isValid()) showSeconds = v.toBool();
            }
        }

        const QDateTime now = QDateTime::currentDateTime();
        const QString timeFmt = use24h
            ? (showSeconds ? u"HH:mm:ss"_s : u"HH:mm"_s)
            : (showSeconds ? u"h:mm:ss AP"_s : u"h:mm AP"_s);

        QString line1;
        QString line2;
        if (m_host.formFactor == FormFactor::Vertical) {
            m_primary->setFontSize(13);
            m_secondary->setFontSize(12);
            line1 = now.toString(use24h ? u"HH"_s : u"hh"_s);
            line2 = now.toString(u"mm"_s);
        } else if (m_lines == 2 && m_host.thicknessPx >= 38) {
            m_primary->setFontSize(12);
            m_secondary->setFontSize(11);
            line1 = now.toString(customFmt.isEmpty() ? timeFmt : customFmt);
            line2 = now.toString(m_cfgDateFormat.isEmpty() ? u"M/d/yyyy"_s : m_cfgDateFormat);
        } else {
            m_primary->setFontSize(14);
            if (!customFmt.isEmpty()) {
                line1 = now.toString(customFmt);
            } else {
                QStringList parts;
                if (showWeekDay) parts.push_back(now.toString(u"ddd"_s));
                if (showDate) parts.push_back(now.toString(u"MMM d"_s));
                parts.push_back(now.toString(timeFmt));
                line1 = parts.join(u"  "_s);
            }
        }

        const bool wantSecond = !line2.isEmpty();
        if (line1 != m_lastLine1 || line2 != m_lastLine2 || m_secondary->isVisible() != wantSecond) {
            m_lastLine1 = line1;
            m_lastLine2 = line2;
            m_primary->setText(line1);
            m_secondary->setText(line2);
            m_secondary->setVisible(wantSecond);
            if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
        }
        const int ms = now.time().msec();
        const bool tickSec = showSeconds || customFmt.contains(u's');
        m_timer.start(tickSec ? std::max(50, 1000 - ms) : std::max(250, (60 - now.time().second()) * 1000 - ms));
    }

    Label* m_primary = nullptr;
    Label* m_secondary = nullptr;
    QTimer m_timer;
    int m_lines = 1;
    QString m_cfgFormat;
    QString m_cfgDateFormat;
    QString m_lastLine1;
    QString m_lastLine2;
};

// Native ELF Plugin Slot Module (section wildcard or direct plugin.<id>; adapts to Vertical panels).
class PluginSlotModule final : public PanelModule {
public:
    PluginSlotModule(const PanelModuleConfig& cfg, const ShellContext& ctx, QQuickItem* parent, PanelModuleCallbacks cb)
        : PanelModule(cfg.id, parent), m_ctx(ctx), m_cb(std::move(cb)), m_container(new QQuickItem(parent)) {
        m_container->setClip(true);
        if (cfg.id.startsWith(u"plugin.")) m_singlePluginId = cfg.id.mid(7).trimmed();
        else m_sectionFilter = cfg.config.value(u"section"_s, u"all"_s).toString().trimmed().toLower();

        if (m_ctx.plugins) {
            connect(m_ctx.plugins, &plugin::PluginHost::pluginAboutToUnload, this, [this](const QString& pid) { removeEntry(pid); });
            connect(m_ctx.plugins, &plugin::PluginHost::barWidgetsChanged, this, [this]() { rebuild(); });
            connect(m_ctx.plugins, &plugin::PluginHost::barWidgetStateChanged, this, [this](const QString& pid) { updateEntryState(pid); });
        }
        rebuild();
    }

    ~PluginSlotModule() override {
        clearEntries(true);
        delete m_container;
    }

    [[nodiscard]] QQuickItem* item() const override { return m_container; }
    [[nodiscard]] qreal preferredMainExtent(qreal) const override {
        qreal total = 0.0;
        for (const auto& e : m_entries) {
            const qreal ew = entryExtent(e);
            if (ew <= 0.0) continue;
            if (total > 0.0) total += 4.0;
            total += ew;
        }
        return total;
    }

    void setBounds(const QRectF& r) override {
        PanelModule::setBounds(r);
        const bool vert = (m_host.formFactor == FormFactor::Vertical);
        qreal cur = 0.0;
        for (const auto& e : m_entries) {
            const qreal ew = entryExtent(e);
            if (ew <= 0.0) continue;
            placeEntry(e, vert ? QRectF(0.0, cur, r.width(), ew) : QRectF(cur, 0.0, ew, r.height()), vert);
            cur += ew + 4.0;
        }
    }

    void syncTheme(const BarPalette& pal, bool) override {
        m_pal = pal;
        for (auto& e : m_entries) {
            if (e.btn) e.btn->setHoverColor(pal.hover);
            if (m_ctx.plugins && !e.isCustomItem) e.applyState(m_ctx.plugins->barWidgetState(e.pluginId), m_pal);
        }
    }

private:
    struct Entry {
        QString pluginId;
        QString iconName;
        bool isCustomItem = false;
        QPointer<QQuickItem> customItem;
        BarButton* btn = nullptr;
        SystemGlyph* glyph = nullptr;
        Icon* lucideIcon = nullptr;
        Label* label = nullptr;
        bool hasGlyph = false;
        bool hasLucide = false;
        bool hasText = false;
        bool visible = true;

        [[nodiscard]] QQuickItem* activeIcon() const noexcept {
            // Track icon presence explicitly rather than QQuickItem::isVisible(),
            // which becomes false whenever a clipped parent container is hidden.
            if (hasGlyph && glyph) return glyph;
            if (hasLucide && lucideIcon) return lucideIcon;
            return nullptr;
        }

        void destroy(bool immediate) {
            if (auto* it = customItem.data()) {
                it->setVisible(false);
                it->setParentItem(nullptr);
                delete it;
            }
            customItem = nullptr;
            if (btn) {
                if (immediate) {
                    btn->setVisible(false);
                    btn->setParentItem(nullptr);
                    delete btn;
                } else {
                    disposeQuickItem(btn);
                }
                btn = nullptr;
            }
        }

        void applyState(const plugin::BarWidgetState& st, const BarPalette& pal) {
            if (!btn) return;
            const QString nextIcon = st.icon.trimmed();
            hasText = !st.text.isEmpty();
            visible = st.visible && (!nextIcon.isEmpty() || hasText);
            btn->setVisible(visible);
            btn->setCursor(st.clickable ? QCursor(Qt::PointingHandCursor) : QCursor(Qt::ArrowCursor));
            const QColor fg = st.active ? (st.accentColor.isValid() ? st.accentColor : resolveColor(ColorRole::Accent)) : pal.fg;

            bool usedGlyph = false, usedLucide = false;
            if (!nextIcon.isEmpty()) {
                if (SystemGlyph::isKnownKind(nextIcon)) {
                    if (!glyph) { glyph = new SystemGlyph(btn); glyph->setSize(QSizeF(15.0, 15.0)); }
                    if (glyph->kind() != nextIcon) glyph->setKind(nextIcon);
                    glyph->setColor(fg);
                    glyph->setVisible(true);
                    usedGlyph = true;
                } else if (const IconId iid = iconIdFromName(nextIcon.toStdString()); iid != IconId::None) {
                    if (!lucideIcon) { lucideIcon = new Icon(btn); lucideIcon->setSize(15.0); }
                    if (iconName != nextIcon) lucideIcon->setIcon(iid);
                    lucideIcon->setCustomColor(fg);
                    lucideIcon->setVisible(true);
                    usedLucide = true;
                }
            }
            iconName = nextIcon;
            hasGlyph = usedGlyph;
            hasLucide = usedLucide;
            if (glyph && !usedGlyph) glyph->setVisible(false);
            if (lucideIcon && !usedLucide) lucideIcon->setVisible(false);

            if (hasText) {
                if (!label) label = makeBarLabel(btn, T::Type::BodySm);
                label->setText(st.text);
                label->setCustomColor(fg);
                label->setVisible(true);
            } else if (label) {
                label->setVisible(false);
            }
        }
    };

    [[nodiscard]] qreal entryExtent(const Entry& e) const {
        if (!e.visible) return 0.0;
        if (m_host.formFactor == FormFactor::Vertical) return 28.0;
        if (e.isCustomItem) {
            auto* it = e.customItem.data();
            if (!it) return 0.0;
            const qreal iw = it->implicitWidth();
            return std::max<qreal>(16.0, std::ceil(iw > 0.0 ? iw : (it->width() > 0.0 ? it->width() : 28.0)));
        }
        const bool hasIcon = e.activeIcon() != nullptr;
        const bool hasLabel = e.hasText && e.label != nullptr;
        if (!hasIcon && !hasLabel) return 0.0;
        return std::max<qreal>(28.0, (hasIcon ? 15.0 : 0.0) + ((hasIcon && hasLabel) ? 5.0 : 0.0)
                                         + (hasLabel ? std::ceil(e.label->implicitWidth()) : 0.0)
                                         + (hasLabel ? 16.0 : 12.0));
    }

    static void placeEntry(const Entry& e, const QRectF& cell, bool vert) {
        if (e.isCustomItem) {
            if (auto* it = e.customItem.data()) { it->setPosition(cell.topLeft()); it->setSize(cell.size()); }
            return;
        }
        if (!e.btn) return;
        e.btn->setPosition(cell.topLeft());
        e.btn->setSize(cell.size());
        QQuickItem* ic = e.activeIcon();
        const bool showLabel = !vert && e.hasText && e.label != nullptr;
        if (e.label) e.label->setVisible(showLabel);
        if (vert) {
            if (ic) centerIn(ic, cell.width(), cell.height(), 15.0, 15.0);
            return;
        }
        const qreal labelW = showLabel ? std::ceil(e.label->implicitWidth()) : 0.0;
        const qreal labelH = showLabel ? std::ceil(e.label->implicitHeight()) : 0.0;
        const qreal gap = (ic && showLabel) ? 5.0 : 0.0;
        qreal curX = std::round((cell.width() - ((ic ? 15.0 : 0.0) + gap + labelW)) * 0.5);
        if (ic) {
            ic->setPosition(QPointF(curX, std::round((cell.height() - 15.0) * 0.5)));
            curX += 15.0 + gap;
        }
        if (showLabel) {
            e.label->setPosition(QPointF(curX, std::round((cell.height() - labelH) * 0.5)));
            e.label->setSize(QSizeF(labelW, labelH));
        }
    }

    void clearEntries(bool immediate) {
        for (auto& e : m_entries) e.destroy(immediate);
        m_entries.clear();
    }

    void removeEntry(const QString& pluginId) {
        auto it = std::remove_if(m_entries.begin(), m_entries.end(), [&](Entry& e) {
            if (e.pluginId == pluginId) { e.destroy(true); return true; }
            return false;
        });
        if (it != m_entries.end()) {
            m_entries.erase(it, m_entries.end());
            setIntrinsicVisible(!m_entries.empty());
            if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
        }
    }

    void updateEntryState(const QString& pluginId) {
        if (!m_ctx.plugins) return;
        for (auto& e : m_entries) {
            if (e.pluginId == pluginId && !e.isCustomItem) {
                e.applyState(m_ctx.plugins->barWidgetState(pluginId), m_pal);
                if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
                return;
            }
        }
    }

    void rebuild() {
        clearEntries(false);
        if (!m_ctx.plugins) { setIntrinsicVisible(false); return; }

        QStringList sections;
        if (!m_singlePluginId.isEmpty() || m_sectionFilter == u"all") {
            sections = {u"left"_s, u"center-begin"_s, u"center"_s, u"center-end"_s, u"right-begin"_s, u"right"_s};
        } else if (m_sectionFilter == u"center") {
            sections = {u"center-begin"_s, u"center"_s, u"center-end"_s};
        } else {
            sections = {m_sectionFilter};
        }

        QStringList pluginIds;
        for (const QString& sec : sections) {
            for (const auto* desc : m_ctx.plugins->barWidgetsFor(sec, false)) {
                if (!desc || desc->id == u"lerp.clock") continue;
                if (!m_singlePluginId.isEmpty() && desc->id != m_singlePluginId) continue;
                if (!pluginIds.contains(desc->id)) pluginIds.push_back(desc->id);
            }
        }

        for (const QString& pid : pluginIds) {
            Entry entry;
            entry.pluginId = pid;
            if (QQuickItem* custom = m_ctx.plugins->createBarWidgetItem(pid, m_container)) {
                entry.isCustomItem = true;
                entry.customItem = custom;
                m_entries.push_back(std::move(entry));
                continue;
            }
            entry.btn = new BarButton(m_container);
            entry.btn->setHoverColor(m_pal.hover);
            BarButton* btnPtr = entry.btn;
            auto makeAnchor = [this, btnPtr]() {
                const QPoint pt = panelScreenLocalPos(btnPtr, QPointF(0.0, 0.0), m_host, m_ctx.panels);
                return plugin::SurfaceAnchor{
                    .screenName = m_host.screenName,
                    .x = pt.x(),
                    .y = pt.y(),
                    .width = qRound(btnPtr->width()),
                    .height = qRound(btnPtr->height()),
                    .edge = static_cast<int>(m_host.edge),
                    .valid = true,
                };
            };
            entry.btn->onLeftClick = [this, pid, makeAnchor](const QPoint&) {
                if (m_ctx.plugins) m_ctx.plugins->clickBarWidget(pid, static_cast<int>(Qt::LeftButton), makeAnchor());
            };
            entry.btn->onRightClick = [this, pid, makeAnchor](const QPoint&) {
                if (m_ctx.plugins) m_ctx.plugins->clickBarWidget(pid, static_cast<int>(Qt::RightButton), makeAnchor());
            };
            entry.btn->onMiddleClick = [this, pid, makeAnchor](const QPoint&) {
                if (m_ctx.plugins) m_ctx.plugins->clickBarWidget(pid, static_cast<int>(Qt::MiddleButton), makeAnchor());
            };
            entry.applyState(m_ctx.plugins->barWidgetState(pid), m_pal);
            m_entries.push_back(std::move(entry));
        }
        setIntrinsicVisible(!m_entries.empty());
        if (m_cb.onGeometryChanged) m_cb.onGeometryChanged();
    }

    const ShellContext& m_ctx;
    PanelModuleCallbacks m_cb;
    QQuickItem* m_container = nullptr;
    QString m_sectionFilter;
    QString m_singlePluginId;
    std::vector<Entry> m_entries;
    BarPalette m_pal;
};

class SeparatorModule final : public PanelModule {
public:
    SeparatorModule(QString id, QQuickItem* parent)
        : PanelModule(std::move(id), parent), m_line(new FlexItem(FlexDirection::Row, parent)) {}
    ~SeparatorModule() override { delete m_line; }
    [[nodiscard]] QQuickItem* item() const override { return m_line; }
    [[nodiscard]] qreal preferredMainExtent(qreal) const override { return 9.0; }
    void setBounds(const QRectF& r) override {
        if (m_host.formFactor == FormFactor::Vertical) {
            m_line->setPosition(QPointF(r.x() + 6.0, r.y() + std::round(r.height() * 0.5)));
            m_line->setSize(QSizeF(std::max<qreal>(4.0, r.width() - 12.0), 1.0));
        } else {
            m_line->setPosition(QPointF(r.x() + std::round(r.width() * 0.5), r.y() + 6.0));
            m_line->setSize(QSizeF(1.0, std::max<qreal>(4.0, r.height() - 12.0)));
        }
    }
    void syncTheme(const BarPalette& pal, bool) override { m_line->setCustomBackground(pal.sep, 0.0); }

private:
    FlexItem* m_line = nullptr;
};

class SpacerModule final : public PanelModule {
public:
    SpacerModule(QString id, QQuickItem* parent)
        : PanelModule(std::move(id), parent), m_box(new QQuickItem(parent)) {}
    ~SpacerModule() override { delete m_box; }
    [[nodiscard]] QQuickItem* item() const override { return m_box; }
    [[nodiscard]] ModuleSizePolicy sizePolicy() const noexcept override { return ModuleSizePolicy::Fill; }
    [[nodiscard]] qreal preferredMainExtent(qreal) const override { return 8.0; }

private:
    QQuickItem* m_box = nullptr;
};

} // namespace

std::unique_ptr<PanelModule> createPanelModule(const PanelModuleConfig& cfg,
                                               const ShellContext& ctx,
                                               QQuickItem* parentItem,
                                               PanelModuleCallbacks cb) {
    const QString& id = cfg.id;

    struct ActionEntry {
        QStringView id;
        ActionButtonSpec spec;
    };
    const ActionEntry actionTable[] = {
        {u"builtin.logo", {u"arch"_s, IconId::None, 15.0, 30.0, u"popover:menu"_s, true, false}},
        {u"builtin.activities", {{}, IconId::Layers, 16.0, 32.0, u"overview"_s, false, false}},
        {u"builtin.search", {u"search"_s, IconId::None, 16.0, 28.0, u"spotlight"_s, false, false}},
        {u"builtin.control-center", {u"cc"_s, IconId::None, 17.0, 32.0, u"cc"_s, false, false}},
        {u"builtin.quick-settings", {u"cc"_s, IconId::None, 17.0, 32.0, u"cc"_s, false, false}},
        {u"builtin.a11y", {{}, IconId::Accessibility, T::Space::Lg, T::ControlSize::Sm, u"popover:accessibility"_s, false, true}},
    };
    for (const auto& e : actionTable) {
        if (id == e.id) return std::make_unique<ActionButtonModule>(id, e.spec, ctx, parentItem, std::move(cb));
    }
    if (id == u"builtin.launcher-button") {
        const QString mode = cfg.config.value(u"mode"_s).toString().trimmed();
        const QString action = mode.isEmpty() ? u"spotlight"_s : (u"spotlight:"_s + mode);
        return std::make_unique<ActionButtonModule>(
            id, ActionButtonSpec{{}, IconId::Grid, 18.0, 36.0, action, false, false},
            ctx, parentItem, std::move(cb));
    }

    if (id == u"builtin.show-desktop") return std::make_unique<ShowDesktopModule>(id, ctx, parentItem, std::move(cb));
    if (id == u"builtin.workspaces") return std::make_unique<WorkspacesModule>(id, ctx, parentItem, std::move(cb));
    if (id == u"builtin.app-menu") return std::make_unique<ActiveAppModule>(id, false, ctx, parentItem, std::move(cb));
    if (id == u"builtin.window-title") return std::make_unique<ActiveAppModule>(id, true, ctx, parentItem, std::move(cb));
    if (id == u"builtin.taskbar-apps") return createTaskbarAppsModule(cfg, ctx, parentItem, std::move(cb));
    if (id == u"builtin.dock-apps") return createDockAppsModule(cfg, ctx, parentItem, std::move(cb));
    if (id == u"builtin.tray") return std::make_unique<TrayModule>(id, ctx, parentItem, std::move(cb));
    if (id == u"builtin.bluetooth") return std::make_unique<BluetoothModule>(id, ctx, parentItem, std::move(cb));
    if (id == u"builtin.volume") return std::make_unique<VolumeModule>(id, ctx, parentItem, std::move(cb));
    if (id == u"builtin.keyboard") return std::make_unique<KeyboardModule>(id, ctx, parentItem, std::move(cb));
    if (id == u"builtin.recording") return std::make_unique<RecordingModule>(id, ctx, parentItem, std::move(cb));
    if (id == u"builtin.battery") return std::make_unique<BatteryModule>(id, ctx, parentItem, std::move(cb));
    if (id == u"builtin.wifi") return std::make_unique<WifiModule>(id, ctx, parentItem, std::move(cb));
    if (id == u"builtin.clock") return std::make_unique<ClockModule>(cfg, ctx, parentItem, std::move(cb));
    if (id == u"builtin.privacy") return std::make_unique<PrivacyModule>(id, ctx, parentItem, std::move(cb));
    if (id == u"builtin.plugins" || id.startsWith(u"plugin.")) return std::make_unique<PluginSlotModule>(cfg, ctx, parentItem, std::move(cb));
    if (id == u"builtin.separator") return std::make_unique<SeparatorModule>(id, parentItem);
    if (id == u"builtin.spacer") return std::make_unique<SpacerModule>(id, parentItem);
    return nullptr;
}

} // namespace lerp::shell

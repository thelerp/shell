#include "overlays/NotificationWindow.hpp"

#include "panels/PanelManager.hpp"

#include "overlays/OverlayUtils.hpp"
#include "panels/PanelManager.hpp"
#include "platform/NotifDaemon.hpp"
#include "platform/SessionLockMonitor.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "ui/ShellMotion.hpp"
#include "ui/ShellWidgets.hpp"

#include <lerp/core/TypedSettings.h>
#include <lerp/kit/Glass.hpp>
#include <lerp/kit/Glyphs.hpp>
#include <lerp/kit/LerpKit.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QDateTime>
#include <QEasingCurve>
#include <QFileInfo>
#include <QPointer>
#include <QRegion>
#include <QResizeEvent>
#include <QScreen>
#include <QUrl>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <utility>

namespace lerp::shell {

namespace {

constexpr int kToastWidth = 360;
constexpr int kToastGap = 8;
constexpr int kToastMarginTopExtra = 8;
constexpr int kToastMarginRight = 10;

constexpr int kCenterWidth = 380;
constexpr int kCenterMarginTopExtra = 6;
constexpr int kCenterMarginRight = 8;
constexpr qreal kCenterHeaderH = 38.0;
constexpr qreal kHeaderTitleX = 6.0;
constexpr qreal kHeaderCloseSz = 28.0;
constexpr qreal kHeaderCloseR = 14.0;
constexpr qreal kHeaderCloseInsetRight = 4.0;
constexpr qreal kHeaderCloseGlyphSz = 10.0;

constexpr qreal kCenterCardsTopY = 46.0;
constexpr qreal kCenterCardGap = 8.0;
constexpr qreal kCenterEmptyPillH = 64.0;
constexpr qreal kClearBtnGapTop = 14.0;
constexpr qreal kClearBtnSz = 32.0;
constexpr qreal kClearBtnR = 16.0;
constexpr qreal kClearBtnGlyphSz = 12.0;
constexpr qreal kCenterMaxStackCap = 620.0;
constexpr qreal kCenterMinViewportH = 140.0;

constexpr qreal kCardRadius = 22.0;
constexpr qreal kCardPadding = 14.0;
constexpr qreal kIconSz = 38.0;
constexpr qreal kIconR = 10.0;
constexpr qreal kIconGap = 12.0;
constexpr qreal kIconBellSz = 20.0;

constexpr qreal kCardCloseSz = 22.0;
constexpr qreal kCardCloseR = 11.0;
constexpr qreal kCardCloseGlyphSz = 10.0;
constexpr qreal kCardCloseInsetTop = 10.0;
constexpr qreal kCardCloseInsetRight = 12.0;

constexpr qreal kPillH = 24.0;
constexpr qreal kPillR = 12.0;
constexpr qreal kActionGap = 6.0;

constexpr int kCenterOpenMs = 460;
constexpr int kCenterCloseMs = 280;
constexpr int kAgeRefreshMs = 30000;

QVector<NotificationToastWindow*>& liveToastWindows() {
    static QVector<NotificationToastWindow*> instances;
    return instances;
}

int& openCenterCount() {
    static int count = 0;
    return count;
}

void notifyToastWindowsOfCenterState() {
    for (NotificationToastWindow* w : QVector<NotificationToastWindow*>(liveToastWindows())) {
        if (w) w->syncToasts();
    }
}

bool resolvedNotificationsEnabled(const ShellContext& ctx) {
    return ctx.settings
        ? ctx.settings->notifications().notificationsEnabled.get()
        : true;
}

bool resolvedLockScreenNotifications(const ShellContext& ctx) {
    return ctx.settings
        ? ctx.settings->notifications().lockScreenNotifications.get()
        : true;
}

void configureNotifOverlay(ShellLayerWindow* win, const ShellContext& ctx, QScreen* screen,
                           int w, int h, int marginVertExtra, int marginHoriz,
                           lerp::kit::LayerSurfaceConfig::KeyboardMode kb) {
    if (screen && win->screen() != screen) win->setScreen(screen);
    const OverlayAnchor anchor = ctx.panels
        ? ctx.panels->overlayLayout().notificationsAnchor
        : OverlayAnchor::TopEnd;
    const EdgeMargins edges = overlayEdgeMargins(ctx, screen);

    lerp::kit::LayerSurfaceConfig cfg;
    cfg.layer = lerp::kit::LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = QStringLiteral("lerp-bar");
    cfg.screenName = screen ? screen->name() : QString();
    applyAnchoredLayer(cfg, anchor, edges, marginVertExtra, marginHoriz);
    cfg.exclusiveZone = -1;
    cfg.keyboard = kb;
    cfg.explicitSize = QSize(w, h);
    win->setLayerConfig(cfg);
}

lerp::kit::Label* makeAutoLabel(QQuickItem* parent, int px, QFont::Weight weight,
                                const QColor& color = {}, const QString& text = {}) {
    auto* lbl = new lerp::kit::Label(parent);
    lbl->setFontSize(px);
    lbl->setFontWeight(weight);
    if (color.isValid()) lbl->setCustomColor(color);
    if (!text.isEmpty()) lbl->setText(text);
    return lbl;
}

QString stripNotifMarkup(const QString& raw) {
    if (raw.isEmpty()) return {};
    QString stripped;
    stripped.reserve(raw.size());
    const qsizetype n = raw.size();
    for (qsizetype i = 0; i < n; ++i) {
        const QChar ch = raw[i];
        if (ch == u'<' && i + 1 < n) {
            const QChar nx = raw[i + 1];
            if (nx.isLetter() || nx == u'/' || nx == u'!' || nx == u'?') {
                if (const qsizetype close = raw.indexOf(u'>', i + 1); close > i) {
                    const QString tag = raw.mid(i + 1, close - i - 1).trimmed().toLower();
                    if (tag == QLatin1String("br") || tag == QLatin1String("br/")
                        || tag == QLatin1String("br /") || tag == QLatin1String("/p")
                        || tag == QLatin1String("/div") || tag == QLatin1String("/li")) {
                        if (!stripped.isEmpty() && !stripped.endsWith(u'\n')) stripped.append(u'\n');
                    }
                    i = close;
                    continue;
                }
            }
        }
        if (ch != u'\r') stripped.append(ch);
    }

    static constexpr std::pair<QStringView, char16_t> kEntities[] = {
        {u"amp", u'&'}, {u"lt", u'<'}, {u"gt", u'>'}, {u"quot", u'"'},
        {u"apos", u'\''}, {u"#39", u'\''}, {u"nbsp", u' '},
    };
    QString clean;
    clean.reserve(stripped.size());
    bool lastNl = false;
    auto emitChar = [&](QChar c) {
        if (c == u'\n') {
            if (!lastNl && !clean.isEmpty()) {
                clean.append(u'\n');
                lastNl = true;
            }
        } else {
            clean.append(c);
            lastNl = false;
        }
    };

    const qsizetype sn = stripped.size();
    for (qsizetype i = 0; i < sn; ++i) {
        if (stripped[i] != u'&') {
            emitChar(stripped[i]);
            continue;
        }
        const qsizetype semi = stripped.indexOf(u';', i + 1);
        if (semi <= i + 1 || semi - i > 10) {
            emitChar(u'&');
            continue;
        }
        const QStringView ent = QStringView(stripped).mid(i + 1, semi - i - 1);
        bool ok = false;
        for (const auto& [name, rep] : kEntities) {
            if (ent == name) {
                emitChar(QChar(rep));
                ok = true;
                break;
            }
        }
        if (!ok && ent.startsWith(u'#')) {
            const bool hex = ent.size() > 2 && (ent[1] == u'x' || ent[1] == u'X');
            const uint code = ent.mid(hex ? 2 : 1).toUInt(&ok, hex ? 16 : 10);
            if (ok && code > 0 && code <= 0x10FFFFu) {
                const char32_t cp = static_cast<char32_t>(code);
                for (const QChar c : QString::fromUcs4(&cp, 1)) emitChar(c);
            } else {
                ok = false;
            }
        }
        if (!ok) {
            for (qsizetype k = i; k <= semi; ++k) emitChar(stripped[k]);
        }
        i = semi;
    }
    return clean.trimmed();
}

QString formatRelativeTime(qint64 timestampMs, qint64 nowMs) {
    if (timestampMs <= 0) return {};
    const qint64 secs = std::max<qint64>(0, (nowMs - timestampMs) / 1000);
    if (secs < 60) return QStringLiteral("now");
    const qint64 mins = secs / 60;
    if (mins < 60) return QStringLiteral("%1m ago").arg(mins);
    const qint64 hrs = mins / 60;
    return hrs < 24 ? QStringLiteral("%1h ago").arg(hrs) : QStringLiteral("%1d ago").arg(hrs / 24);
}

QImage resolveNotifIconImage(const NotificationItem& item, int physPx,
                             IconCache* iconCache, bool* isThumbOut) {
    if (!item.image.isNull()) {
        if (isThumbOut) *isThumbOut = true;
        return item.image;
    }
    if (!item.imagePath.isEmpty()) {
        const QString local = item.imagePath.startsWith(QLatin1String("file://"))
            ? QUrl(item.imagePath).toLocalFile()
            : item.imagePath;
        if (!local.isEmpty() && QFileInfo::exists(local)) {
            if (QImage loaded(local); !loaded.isNull()) {
                if (isThumbOut) *isThumbOut = true;
                return loaded;
            }
        }
    }
    if (isThumbOut) *isThumbOut = false;
    return resolveAppIcon(item.appIcon, item.appName, physPx, iconCache);
}

bool hasDefaultAction(const NotificationItem& item) {
    return std::any_of(item.actions.cbegin(), item.actions.cend(),
                       [](const NotifAction& a) { return a.key == QLatin1String("default"); });
}

struct CardOptions {
    qreal width = static_cast<qreal>(kToastWidth);
    qreal yPos = 0.0;
    qreal radius = kCardRadius;
    qreal padding = kCardPadding;
    bool showTime = false;
    bool glassEnabled = true;
    bool reduceTransparency = false;
    int iconPhysPx = 76;
    qint64 nowMs = 0;
    IconCache* iconCache = nullptr;
    std::function<void()> onCardClick = {};
    std::function<void()> onCardRightClick = {};
    std::function<void()> onCloseClick = {};
    std::function<void(const QString& key)> onActionClick = {};
};

struct BuiltCard {
    QQuickItem* root = nullptr;
    lerp::kit::BackdropBlur* backdrop = nullptr;
    qreal height = 0.0;
};

struct CardHoverState {
    bool card = false;
    bool close = false;
    int actions = 0;

    [[nodiscard]] bool any() const noexcept { return card || close || actions > 0; }
};

BuiltCard buildNotificationCard(QQuickItem* parent, const NotificationItem& item,
                                const OverlayPalette& pal, const CardOptions& opt) {
    auto* root = new QQuickItem(parent);
    root->setPosition(QPointF(0.0, opt.yPos));
    root->setWidth(opt.width);

    auto* backdrop = new lerp::kit::BackdropBlur(root);
    backdrop->setZ(0.0);

    auto* fallbackBg = ui::makeFlex(root, 0.0, 0.0, opt.width, 0.0);
    fallbackBg->setZ(0.0);

    lerp::kit::FlexItem* criticalRim = nullptr;
    if (item.urgency == 2) {
        criticalRim = ui::makeFlex(root, 0.0, 0.0, opt.width, 0.0);
        criticalRim->setCustomBackground(Qt::transparent, opt.radius);
        criticalRim->setCustomBorder(pal.danger, 1.0);
        criticalRim->setZ(5.0);
    }

    auto* hit = ui::makeHit(root, 0.0, 0.0, opt.width, 0.0, 1.0);
    hit->onClick = opt.onCardClick;
    hit->onRightClick = opt.onCardRightClick;

    bool isThumb = false;
    if (const QImage img = resolveNotifIconImage(item, opt.iconPhysPx, opt.iconCache, &isThumb);
        !img.isNull()) {
        auto* iv = new lerp::kit::ImageView(root);
        iv->setFixedSize(kIconSz, kIconSz);
        ui::place(iv, opt.padding, opt.padding, kIconSz, kIconSz);
        iv->setFit(isThumb ? lerp::kit::ImageFit::Cover : lerp::kit::ImageFit::Contain);
        iv->setRadius(kIconR);
        iv->setImage(img);
        iv->setZ(2.0);
    } else {
        const QColor badgeBg = item.urgency == 2 ? pal.danger : pal.accent;
        auto* tile = ui::makeFlex(root, opt.padding, opt.padding, kIconSz, kIconSz);
        tile->setCustomBackground(badgeBg, kIconR);
        tile->setZ(2.0);

        auto* bell = ui::makeGlyph(tile, QStringLiteral("bell"),
                                   (kIconSz - kIconBellSz) * 0.5,
                                   (kIconSz - kIconBellSz) * 0.5,
                                   kIconBellSz, 1.0);
        bell->setColor(lerp::kit::Theme::readableOn(badgeBg));
    }

    const qreal textX = opt.padding + kIconSz + kIconGap;
    const qreal textW = std::max<qreal>(80.0, opt.width - textX - opt.padding);

    const QColor appColor = item.urgency == 2
        ? pal.danger
        : (pal.dark ? withAlpha(pal.fg, 173) : pal.fg2);
    const QColor timeColor = pal.dark ? withAlpha(pal.fg, 158) : pal.fg2;
    const QColor bodyColor = withAlpha(pal.fg, pal.dark ? 224 : 220);

    lerp::kit::Label* tsLabel = nullptr;
    qreal timeW = 0.0;
    if (opt.showTime) {
        if (const QString rel = formatRelativeTime(item.timestampMs, opt.nowMs); !rel.isEmpty()) {
            tsLabel = makeAutoLabel(root, 12, QFont::Normal, timeColor, rel);
            tsLabel->setZ(2.0);
            timeW = std::ceil(tsLabel->implicitWidth());
            ui::place(tsLabel, opt.width - opt.padding - timeW, opt.padding, timeW, tsLabel->implicitHeight());
        }
    }

    const QString eyebrowText = item.urgency == 2
        ? QStringLiteral("TIME SENSITIVE")
        : (item.appName.trimmed().isEmpty() ? QStringLiteral("Notification") : item.appName.trimmed());
    auto* appLbl = makeAutoLabel(root, 12, item.urgency == 2 ? QFont::Bold : QFont::Medium, appColor);
    appLbl->setMaxLines(1);
    appLbl->setElide(lerp::kit::TextElide::Right);
    appLbl->setFixedWidth(std::max<qreal>(40.0, textW - (timeW > 0.0 ? timeW + 8.0 : 0.0)));
    appLbl->setText(eyebrowText);
    appLbl->setZ(2.0);
    appLbl->setPosition(QPointF(textX, opt.padding));

    if (tsLabel) {
        tsLabel->setY(opt.padding + (appLbl->implicitHeight() - tsLabel->implicitHeight()) * 0.5);
    }

    qreal curY = opt.padding + appLbl->implicitHeight() + 2.0;

    if (const QString summary = item.summary.trimmed(); !summary.isEmpty()) {
        auto* sumLbl = makeAutoLabel(root, 14, QFont::DemiBold, pal.fg);
        sumLbl->setWrap(true);
        sumLbl->setMaxLines(2);
        sumLbl->setElide(lerp::kit::TextElide::Right);
        sumLbl->setFixedWidth(textW);
        sumLbl->setText(summary);
        sumLbl->setZ(2.0);
        sumLbl->setPosition(QPointF(textX, curY));
        curY += sumLbl->implicitHeight() + 2.0;
    }

    if (const QString cleanBody = stripNotifMarkup(item.body); !cleanBody.isEmpty()) {
        auto* bodyLbl = makeAutoLabel(root, 13, QFont::Normal, bodyColor);
        bodyLbl->setWrap(true);
        bodyLbl->setMaxLines(2);
        bodyLbl->setElide(lerp::kit::TextElide::Right);
        bodyLbl->setFixedWidth(textW);
        bodyLbl->setText(cleanBody);
        bodyLbl->setZ(2.0);
        bodyLbl->setPosition(QPointF(textX, curY));
        curY += bodyLbl->implicitHeight();
    }

    // Floating close button stays hidden at rest and swaps in for the timestamp on hover.
    auto hoverState = std::make_shared<CardHoverState>();

    auto* closeBtn = ui::makeHit(root,
                                 opt.width - kCardCloseInsetRight - kCardCloseSz,
                                 kCardCloseInsetTop,
                                 kCardCloseSz, kCardCloseSz, 4.0);
    closeBtn->setOpacity(0.0);

    const lerp::kit::Palette base = policy::themePalette(pal.dark);
    const QColor closeIdleBg = withAlpha(base.surfaceHigh, pal.dark ? 224 : 232);
    const QColor closeHovBg = withAlpha(base.surfaceHighest, pal.dark ? 240 : 244);
    const QColor closeBorder = withAlpha(pal.fg, pal.dark ? 56 : 36);

    auto* closePill = ui::makeFlex(closeBtn, 0.0, 0.0, kCardCloseSz, kCardCloseSz,
                                   lerp::kit::CornerCurve::Circular);
    closePill->setCustomBackground(closeIdleBg, kCardCloseR);
    closePill->setCustomBorder(closeBorder, 1.0);

    auto* closeGlyph = ui::makeGlyph(closeBtn, QStringLiteral("close"),
                                     (kCardCloseSz - kCardCloseGlyphSz) * 0.5,
                                     (kCardCloseSz - kCardCloseGlyphSz) * 0.5,
                                     kCardCloseGlyphSz, 1.0);
    closeGlyph->setColor(pal.fg2);

    auto syncHoverChrome = [hoverState, closeBtn, tsLabel]() {
        const bool showClose = hoverState->any();
        closeBtn->setOpacity(showClose ? 1.0 : 0.0);
        if (tsLabel) tsLabel->setOpacity(showClose ? 0.0 : 1.0);
    };

    hit->onHoverChanged = [hoverState, syncHoverChrome](bool h) {
        hoverState->card = h;
        syncHoverChrome();
    };
    closeBtn->onHoverChanged = [hoverState, syncHoverChrome, closePill, closeGlyph,
                                closeIdleBg, closeHovBg, closeBorder,
                                fg = pal.fg, fg2 = pal.fg2](bool h) {
        hoverState->close = h;
        closePill->setCustomBackground(h ? closeHovBg : closeIdleBg, kCardCloseR);
        closePill->setCustomBorder(closeBorder, 1.0);
        closeGlyph->setColor(h ? fg : fg2);
        syncHoverChrome();
    };
    closeBtn->onClick = opt.onCloseClick;

    // Optional action pills row (height 24, radius 12).
    qreal ax = textX;
    const qreal rowY = curY + 8.0;
    const qreal maxX = textX + textW;
    int placed = 0;
    for (const NotifAction& act : item.actions) {
        if (act.key.isEmpty() || act.key == QLatin1String("default")) continue;
        const QString text = act.label.trimmed();
        if (text.isEmpty()) continue;

        auto* lbl = makeAutoLabel(root, 11, QFont::Medium, pal.fg, text);
        lbl->setMaxLines(1);
        lbl->setElide(lerp::kit::TextElide::Right);
        const qreal desiredW = std::ceil(lbl->implicitWidth()) + 20.0;
        const qreal remainW = maxX - ax;
        if (placed > 0 && desiredW > remainW) {
            disposeQuickItem(lbl);
            break;
        }
        const qreal pillW = std::min(desiredW, std::max<qreal>(44.0, remainW));

        auto* pillHit = ui::makeHit(root, ax, rowY, pillW, kPillH, 3.0);

        auto* pillBg = ui::makeFlex(pillHit, 0.0, 0.0, pillW, kPillH,
                                    lerp::kit::CornerCurve::Circular);
        pillBg->setCustomBackground(pal.btnOff, kPillR);

        lbl->setParentItem(pillHit);
        lbl->setFixedWidth(std::max<qreal>(20.0, pillW - 16.0));
        lbl->setTextAlign(lerp::kit::TextAlign::Center);
        lbl->setPosition(QPointF(8.0, (kPillH - lbl->implicitHeight()) * 0.5));
        lbl->setZ(1.0);

        pillHit->onHoverChanged = [hoverState, syncHoverChrome, pillBg,
                                   off = pal.btnOff, hov = pal.btnHover](bool h) {
            hoverState->actions = std::max(0, hoverState->actions + (h ? 1 : -1));
            pillBg->setCustomBackground(h ? hov : off, kPillR);
            syncHoverChrome();
        };
        pillHit->onClick = [cb = opt.onActionClick, key = act.key]() {
            if (cb) cb(key);
        };
        ax += pillW + kActionGap;
        ++placed;
    }
    if (placed > 0) curY = rowY + kPillH;

    const qreal cardH = std::max<qreal>(
        opt.padding * 2.0 + kIconSz,
        std::ceil(std::max(opt.padding + kIconSz, curY) + opt.padding));

    root->setImplicitWidth(opt.width);
    root->setImplicitHeight(cardH);
    root->setSize(QSizeF(opt.width, cardH));
    hit->setSize(QSizeF(opt.width, cardH));

    syncGlassSurface(backdrop, fallbackBg, QRectF(0.0, 0.0, opt.width, cardH),
                     opt.radius, QStringLiteral("liquid"),
                     opt.glassEnabled, opt.reduceTransparency, pal);
    if (criticalRim) criticalRim->setSize(QSizeF(opt.width, cardH));

    return {root, backdrop, cardH};
}

} // namespace

NotificationToastWindow::NotificationToastWindow(const ShellContext& ctx, QWindow* parent)
    : ShellLayerWindow(parent)
    , m_ctx(ctx) {
    resize(kToastWidth, 1);
    liveToastWindows().push_back(this);

    if (m_ctx.notif) {
        connect(m_ctx.notif, &NotifDaemon::toastsChanged, this, &NotificationToastWindow::syncToasts);
    }
    if (m_ctx.sessionLock) {
        connect(m_ctx.sessionLock, &SessionLockMonitor::lockedChanged,
                this, &NotificationToastWindow::syncToasts);
    }
    if (m_ctx.settings) {
        auto& notif = m_ctx.settings->notifications();
        notif.notificationsEnabled.observe(this, [this]() { syncToasts(); });
        notif.mutedApps.observe(this, [this]() {
            syncDaemonNotificationPolicy();
            syncToasts();
        });
        notif.lockScreenNotifications.observe(this, [this]() {
            syncDaemonNotificationPolicy();
            syncToasts();
        });
        auto& bar = m_ctx.settings->bar();
        bar.darkMode.observe(this, [this]() { syncScreenAndTheme(); });
        bar.accent.observe(this, [this]() { syncScreenAndTheme(); });
        auto& glass = m_ctx.settings->glass();
        glass.enabled.observe(this, [this]() { syncScreenAndTheme(); });
        glass.reduceTransparency.observe(this, [this]() { syncScreenAndTheme(); });
    }
    if (m_ctx.panels) {
        connect(&m_ctx.panels->store(), &PanelLayoutStore::layoutChanged,
                this, &NotificationToastWindow::syncScreenAndTheme);
    }
    connect(&lerp::kit::Theme::instance(), &lerp::kit::Theme::changed,
            this, &NotificationToastWindow::syncScreenAndTheme);

    syncDaemonNotificationPolicy();

    if (m_ctx.notif && !m_ctx.notif->activeToasts().isEmpty()) syncToasts();
}

NotificationToastWindow::~NotificationToastWindow() {
    liveToastWindows().removeAll(this);
    clearCards();
}

void NotificationToastWindow::syncDaemonNotificationPolicy() {
    if (!m_ctx.notif || !m_ctx.settings) return;
    const auto& notif = m_ctx.settings->notifications();
    m_ctx.notif->setMutedApps(notif.mutedApps.get());
    m_ctx.notif->setLockScreenNotifications(notif.lockScreenNotifications.get());
}

bool NotificationToastWindow::isSessionLocked() const {
    return m_ctx.sessionLock ? m_ctx.sessionLock->probeLockedNow() : false;
}

void NotificationToastWindow::setSuppressed(bool suppressed) {
    if (m_suppressed == suppressed) return;
    m_suppressed = suppressed;
    syncToasts();
}

void NotificationToastWindow::clearCards() {
    for (lerp::kit::BackdropBlur* shape : m_cardBackdrops) {
        if (shape) {
            shape->setActive(false);
            shape->setVisible(false);
        }
    }
    m_cardBackdrops.clear();
    for (QQuickItem* item : m_cardRoots) {
        disposeQuickItem(item);
    }
    m_cardRoots.clear();
}

void NotificationToastWindow::hideToastsAndTrim() {
    clearCards();
    clearInputMaskRegion();
    (void)lerp::kit::setWindowInputRegion(this, QRegion());
    if (isVisible()) {
        ShellLayerWindow::hideAndTrim();
    }
}

void NotificationToastWindow::applyLayerConfig(QScreen* screen, int totalHeight) {
    configureNotifOverlay(this, m_ctx, screen, kToastWidth, totalHeight,
                          kToastMarginTopExtra, kToastMarginRight,
                          lerp::kit::LayerSurfaceConfig::KeyboardMode::None);
}

void NotificationToastWindow::syncScreenAndTheme() {
    if (isVisible() || (m_ctx.notif && !m_ctx.notif->activeToasts().isEmpty())) syncToasts();
}

void NotificationToastWindow::syncToasts() {
    if (m_suppressed || openCenterCount() > 0 || !resolvedNotificationsEnabled(m_ctx)
        || (!resolvedLockScreenNotifications(m_ctx) && isSessionLocked())
        || !m_ctx.notif || m_ctx.notif->activeToasts().isEmpty()) {
        hideToastsAndTrim();
        return;
    }

    const QStringList mutedApps = m_ctx.settings
        ? m_ctx.settings->notifications().mutedApps.get()
        : QStringList{};
    QVector<NotificationItem> visibleToasts;
    visibleToasts.reserve(std::min<qsizetype>(m_ctx.notif->activeToasts().size(), NotifDaemon::kMaxActiveToasts));
    for (const NotificationItem& item : m_ctx.notif->activeToasts()) {
        if (NotifDaemon::isAppMuted(item.appName, item.desktopEntry, mutedApps)) continue;
        visibleToasts.push_back(item);
        if (visibleToasts.size() >= NotifDaemon::kMaxActiveToasts) break;
    }
    if (visibleToasts.isEmpty()) {
        hideToastsAndTrim();
        return;
    }

    clearCards();

    QScreen* target = sys::focusedScreen(m_ctx.hypr);
    const qreal dpr = target ? std::max<qreal>(1.0, target->devicePixelRatio())
                             : std::max<qreal>(1.0, displayDpr());
    const int iconPhysPx = std::max(38, static_cast<int>(std::ceil(kIconSz * dpr)));
    const OverlayPalette pal = policy::palette(m_ctx);
    const bool glassOn = policy::isGlassEnabled(m_ctx);
    const bool reduceTrans = policy::isReduceTransparency(m_ctx);

    const qsizetype count = visibleToasts.size();
    QPointer<NotifDaemon> daemon(m_ctx.notif);

    qreal curY = 0.0;
    QRegion inputRegion;
    for (qsizetype i = 0; i < count; ++i) {
        const NotificationItem& item = visibleToasts[i];
        const quint32 id = item.id;
        const bool defaultAct = hasDefaultAction(item);

        CardOptions opt{
            .width = static_cast<qreal>(kToastWidth),
            .yPos = curY,
            .radius = kCardRadius,
            .padding = kCardPadding,
            .showTime = false,
            .glassEnabled = glassOn,
            .reduceTransparency = reduceTrans,
            .iconPhysPx = iconPhysPx,
            .nowMs = 0,
            .iconCache = m_ctx.iconCache,
            .onCardClick = [daemon, id, defaultAct]() {
                if (auto* d = daemon.data()) {
                    if (defaultAct) d->invokeAction(id, QStringLiteral("default"));
                    else d->dismissToast(id);
                }
            },
            .onCardRightClick = [daemon, id]() {
                if (auto* d = daemon.data()) d->dismissToast(id);
            },
            .onCloseClick = [daemon, id]() {
                if (auto* d = daemon.data()) d->dismissToast(id);
            },
            .onActionClick = [daemon, id](const QString& key) {
                if (auto* d = daemon.data()) d->invokeAction(id, key);
            },
        };

        BuiltCard built = buildNotificationCard(contentItem(), item, pal, opt);
        m_cardRoots.push_back(built.root);
        if (built.backdrop) m_cardBackdrops.push_back(built.backdrop);

        inputRegion += QRect(0, static_cast<int>(std::floor(curY)),
                             kToastWidth, static_cast<int>(std::ceil(built.height)));
        curY += built.height + static_cast<qreal>(kToastGap);
    }

    const int totalH = std::max(1, static_cast<int>(std::ceil(curY - static_cast<qreal>(kToastGap))));
    if (width() != kToastWidth || height() != totalH) resize(kToastWidth, totalH);
    applyLayerConfig(target, totalH);
    if (!isVisible()) show();
    setInputMaskRegion(inputRegion);
}

NotificationCenterWindow::NotificationCenterWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, true, parent) {
    resize(kCenterWidth, m_windowHeight);

    m_ageTimer.setInterval(kAgeRefreshMs);
    connect(&m_ageTimer, &QTimer::timeout, this, [this]() {
        if (m_open) rebuild();
    });

    buildUi();

    m_transition->setOpenTiming(kCenterOpenMs, QEasingCurve::OutExpo);
    m_transition->setCloseTiming(kCenterCloseMs, QEasingCurve::OutQuint);
    m_transition->onStep = [this](qreal t, bool /*closing*/) {
        applySlideProgress(t);
    };

    bindAppearanceSignals();
    if (m_ctx.panels) {
        connect(&m_ctx.panels->store(), &PanelLayoutStore::layoutChanged,
                this, &NotificationCenterWindow::onAppearanceChanged);
    }
    if (m_ctx.notif) {
        connect(m_ctx.notif, &NotifDaemon::historyChanged, this, [this]() {
            if (m_open) rebuild();
        });
    }
}

NotificationCenterWindow::~NotificationCenterWindow() {
    m_transition->stop();
    m_ageTimer.stop();
    deactivateAllBackdrops();
    clearHistoryCards();
    if (m_open) {
        m_open = false;
        openCenterCount() = std::max(0, openCenterCount() - 1);
        notifyToastWindowsOfCenterState();
    }
    closeDismissLayer();
}

void NotificationCenterWindow::onAppearanceChanged() {
    if (m_open) rebuild();
}

void NotificationCenterWindow::onBeforeClose() {
    closeOverlay();
}

void NotificationCenterWindow::onFinishClose() {
    finishClose();
}

void NotificationCenterWindow::buildUi() {
    // Transparent window with zero outer container box; each card floats independently.
    m_stage = new QQuickItem(contentItem());
    ui::place(m_stage, 0.0, 0.0, static_cast<qreal>(kCenterWidth), static_cast<qreal>(m_windowHeight));

    m_header = new QQuickItem(m_stage);
    ui::place(m_header, 0.0, 0.0, static_cast<qreal>(kCenterWidth), kCenterHeaderH);
    m_header->setZ(3.0);

    m_titleLabel = makeAutoLabel(m_header, 17, QFont::DemiBold, {}, QStringLiteral("Notification Centre"));

    auto initGlassCloseCircle = [this](QQuickItem* parent, qreal x, qreal y, qreal sz, qreal radius,
                                       qreal glyphSz, qreal z, GlassSurface* glass,
                                       lerp::kit::SystemGlyph** glyphOut, bool* hoverFlag,
                                       std::function<void()> onClick) -> lerp::kit::InteractiveArea* {
        auto* btn = ui::makeHit(parent, x, y, sz, sz, z);
        glass->attach(btn, QRectF(0.0, 0.0, sz, sz), radius, QStringLiteral("liquid"), false, true);
        glass->deactivate();
        auto* glyph = ui::makeGlyph(btn, QStringLiteral("close"),
                                    (sz - glyphSz) * 0.5, (sz - glyphSz) * 0.5, glyphSz, 2.0);
        *glyphOut = glyph;
        btn->onHoverChanged = [this, glass, glyph, hoverFlag](bool h) {
            *hoverFlag = h;
            const OverlayPalette pal = currentPalette();
            glass->setHovered(h);
            glass->sync(isGlassEnabled(), isReduceTransparency(), pal);
            glyph->setColor(h ? pal.fg : pal.fg2);
        };
        btn->onClick = std::move(onClick);
        return btn;
    };

    m_closeBtn = initGlassCloseCircle(
        m_header,
        static_cast<qreal>(kCenterWidth) - kHeaderCloseSz - kHeaderCloseInsetRight,
        (kCenterHeaderH - kHeaderCloseSz) * 0.5,
        kHeaderCloseSz, kHeaderCloseR, kHeaderCloseGlyphSz, 1.0,
        &m_closeGlass, &m_closeGlyph, &m_closeHovered,
        [this]() { closeOverlay(); });

    m_emptyPill = new QQuickItem(m_stage);
    ui::place(m_emptyPill, 0.0, kCenterCardsTopY, static_cast<qreal>(kCenterWidth), kCenterEmptyPillH);
    m_emptyPill->setZ(2.0);
    m_emptyPill->setVisible(false);

    m_emptyGlass.attach(m_emptyPill,
                        QRectF(0.0, 0.0, static_cast<qreal>(kCenterWidth), kCenterEmptyPillH),
                        kCardRadius, QStringLiteral("liquid"), false, false);
    m_emptyGlass.deactivate();
    m_emptyLabel = makeAutoLabel(m_emptyPill, 13, QFont::Medium, {}, QStringLiteral("No Notifications"));
    m_emptyLabel->setZ(1.0);

    m_cardsViewport = new QQuickItem(m_stage);
    m_cardsViewport->setPosition(QPointF(0.0, kCenterCardsTopY));
    m_cardsViewport->setWidth(static_cast<qreal>(kCenterWidth));
    m_cardsViewport->setZ(2.0);
    m_cardsViewport->setVisible(false);

    m_cardsStack = new QQuickItem(m_cardsViewport);
    m_cardsStack->setPosition(QPointF(0.0, 0.0));
    m_cardsStack->setWidth(static_cast<qreal>(kCenterWidth));

    m_clearBtn = initGlassCloseCircle(
        m_stage, 0.0, 0.0, kClearBtnSz, kClearBtnR, kClearBtnGlyphSz, 3.0,
        &m_clearGlass, &m_clearGlyph, &m_clearHovered,
        [this]() {
            if (m_ctx.notif) m_ctx.notif->clearHistory();
        });
    m_clearBtn->setVisible(false);
}

void NotificationCenterWindow::clearHistoryCards() {
    for (const CardEntry& entry : m_cardEntries) {
        if (entry.backdrop) {
            entry.backdrop->setActive(false);
            entry.backdrop->setVisible(false);
        }
        disposeQuickItem(entry.root);
    }
    m_cardEntries.clear();
}

void NotificationCenterWindow::deactivateAllBackdrops() {
    m_closeGlass.deactivate();
    m_emptyGlass.deactivate();
    m_clearGlass.deactivate();
    for (const CardEntry& entry : m_cardEntries) {
        if (entry.backdrop) {
            entry.backdrop->setActive(false);
            entry.backdrop->setVisible(false);
        }
    }
}

void NotificationCenterWindow::syncChromeGeometry() {
    const OverlayPalette pal = currentPalette();
    const bool glassOn = isGlassEnabled();
    const bool reduceTrans = isReduceTransparency();

    // Header title + floating top-right Liquid Glass close circle.
    m_titleLabel->setCustomColor(pal.fg);
    m_titleLabel->setPosition(QPointF(kHeaderTitleX, (kCenterHeaderH - m_titleLabel->implicitHeight()) * 0.5));

    m_closeGlass.setHovered(m_closeHovered);
    m_closeGlass.sync(glassOn, reduceTrans, pal);
    m_closeGlyph->setColor(m_closeHovered ? pal.fg : pal.fg2);

    if (!m_hasHistory) {
        ui::place(m_emptyPill, 0.0, kCenterCardsTopY, static_cast<qreal>(kCenterWidth), kCenterEmptyPillH);
        m_emptyLabel->setCustomColor(pal.fg2);
        m_emptyLabel->setPosition(QPointF(
            (static_cast<qreal>(kCenterWidth) - m_emptyLabel->implicitWidth()) * 0.5,
            (kCenterEmptyPillH - m_emptyLabel->implicitHeight()) * 0.5));
        m_emptyGlass.sync(glassOn, reduceTrans, pal);
        m_clearGlass.deactivate();
    } else {
        m_emptyGlass.deactivate();

        ui::place(m_cardsViewport, 0.0, kCenterCardsTopY, static_cast<qreal>(kCenterWidth), m_viewportHeight);
        m_cardsViewport->setClip(m_maxScroll > 0.0);
        m_cardsStack->setSize(QSizeF(static_cast<qreal>(kCenterWidth), m_stackHeight));

        const qreal clearX = (static_cast<qreal>(kCenterWidth) - kClearBtnSz) * 0.5;
        m_clearBtn->setPosition(QPointF(clearX, m_clearY));
        m_clearGlass.setHovered(m_clearHovered);
        m_clearGlass.sync(glassOn, reduceTrans, pal);
        m_clearGlyph->setColor(m_clearHovered ? pal.fg : pal.fg2);

        syncScrollState();
    }
}

void NotificationCenterWindow::syncScrollState() {
    if (!m_hasHistory) return;
    m_cardsStack->setPosition(QPointF(0.0, -m_scrollY));

    const bool analytical = isGlassEnabled()
        && !isReduceTransparency()
        && lerp::kit::BackdropBlur::protocolAvailable();

    for (const CardEntry& entry : m_cardEntries) {
        const qreal top = entry.y - m_scrollY;
        const qreal bot = top + entry.height;
        const bool visibleInViewport = (bot > 0.0 && top < m_viewportHeight);
        if (entry.root) entry.root->setVisible(visibleInViewport);
        if (entry.backdrop) {
            const bool active = visibleInViewport && analytical;
            entry.backdrop->setVisible(active);
            entry.backdrop->setActive(active);
        }
    }
}

void NotificationCenterWindow::updateInputRegion() {
    if (!m_open) {
        clearInputMaskRegion();
        (void)lerp::kit::setWindowInputRegion(this, QRegion());
        return;
    }

    QRegion region;

    // Header title + top-right close circle (gap between them passes through to DismissLayer).
    const int titleW = std::max(120, static_cast<int>(std::ceil(m_titleLabel->implicitWidth())));
    const int titleH = std::max(22, static_cast<int>(std::ceil(m_titleLabel->implicitHeight())));
    const int titleY = std::max(0, static_cast<int>(std::floor((kCenterHeaderH - static_cast<qreal>(titleH)) * 0.5)));
    region += QRect(static_cast<int>(kHeaderTitleX), titleY, titleW, titleH);

    // Exact match to m_closeBtn position (kCenterWidth - kHeaderCloseSz - kHeaderCloseInsetRight).
    const int closeX = static_cast<int>(
        std::lround(static_cast<qreal>(kCenterWidth) - kHeaderCloseSz - kHeaderCloseInsetRight));
    const int closeY = static_cast<int>(std::lround((kCenterHeaderH - kHeaderCloseSz) * 0.5));
    region += QRect(closeX, closeY, static_cast<int>(kHeaderCloseSz), static_cast<int>(kHeaderCloseSz));

    if (!m_hasHistory) {
        region += QRect(0, static_cast<int>(kCenterCardsTopY),
                        kCenterWidth, static_cast<int>(kCenterEmptyPillH));
    } else {
        const QRectF clipRect(0.0, kCenterCardsTopY,
                              static_cast<qreal>(kCenterWidth), m_viewportHeight);
        for (const CardEntry& entry : m_cardEntries) {
            const QRectF cardRect(0.0, kCenterCardsTopY + entry.y - m_scrollY,
                                  static_cast<qreal>(kCenterWidth), entry.height);
            const QRectF vis = cardRect.intersected(clipRect);
            if (!vis.isEmpty()) {
                region += QRect(0,
                                static_cast<int>(std::floor(vis.top())),
                                kCenterWidth,
                                std::max(1, static_cast<int>(std::ceil(vis.height()))));
            }
        }

        const int clearX = static_cast<int>((static_cast<qreal>(kCenterWidth) - kClearBtnSz) * 0.5);
        region += QRect(clearX,
                        static_cast<int>(std::floor(m_clearY)),
                        static_cast<int>(kClearBtnSz),
                        static_cast<int>(kClearBtnSz));
    }

    setInputMaskRegion(region);
}

void NotificationCenterWindow::applyLayerConfig(QScreen* screen, int windowHeight) {
    configureNotifOverlay(this, m_ctx, screen, kCenterWidth, windowHeight,
                          kCenterMarginTopExtra, kCenterMarginRight,
                          lerp::kit::LayerSurfaceConfig::KeyboardMode::Exclusive);
}

void NotificationCenterWindow::rebuild() {
    clearHistoryCards();

    const QVector<NotificationItem> history = m_ctx.notif
        ? m_ctx.notif->history()
        : QVector<NotificationItem>{};
    m_hasHistory = !history.isEmpty();

    const EdgeMargins edges = overlayEdgeMargins(m_ctx, m_screen);
    const int reservedVert = edges.top + edges.bottom;
    const int screenH = m_screen ? m_screen->size().height() : 900;
    const qreal footerReserve = kClearBtnGapTop + kClearBtnSz;
    const qreal maxStackH = std::max<qreal>(
        kCenterMinViewportH,
        std::min<qreal>(static_cast<qreal>(screenH - reservedVert - kCenterMarginTopExtra - 16)
                            - kCenterCardsTopY - footerReserve,
                        kCenterMaxStackCap));

    if (!m_hasHistory) {
        m_cardsViewport->setVisible(false);
        m_clearBtn->setVisible(false);
        m_emptyPill->setVisible(true);

        m_stackHeight = 0.0;
        m_viewportHeight = 0.0;
        m_scrollY = 0.0;
        m_maxScroll = 0.0;
        m_clearY = 0.0;
        m_windowHeight = static_cast<int>(std::ceil(kCenterCardsTopY + kCenterEmptyPillH));
    } else {
        m_emptyPill->setVisible(false);
        m_cardsViewport->setVisible(true);
        m_clearBtn->setVisible(true);

        const OverlayPalette pal = currentPalette();
        const bool glassOn = isGlassEnabled();
        const bool reduceTrans = isReduceTransparency();
        const qreal dpr = m_screen ? std::max<qreal>(1.0, m_screen->devicePixelRatio())
                                   : std::max<qreal>(1.0, displayDpr());
        const int iconPhysPx = std::max(38, static_cast<int>(std::ceil(kIconSz * dpr)));
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

        QPointer<NotifDaemon> daemon(m_ctx.notif);
        QPointer<NotificationCenterWindow> self(this);

        qreal curY = 0.0;
        m_cardEntries.reserve(history.size());
        for (qsizetype i = 0; i < history.size(); ++i) {
            const NotificationItem& item = history[i];
            const quint32 id = item.id;
            const bool defaultAct = hasDefaultAction(item);

            CardOptions opt{
                .width = static_cast<qreal>(kCenterWidth),
                .yPos = curY,
                .radius = kCardRadius,
                .padding = kCardPadding,
                .showTime = true,
                .glassEnabled = glassOn,
                .reduceTransparency = reduceTrans,
                .iconPhysPx = iconPhysPx,
                .nowMs = nowMs,
                .iconCache = m_ctx.iconCache,
                .onCardClick = [daemon, self, id, defaultAct]() {
                    if (!defaultAct) return;
                    if (auto* d = daemon.data()) {
                        d->invokeAction(id, QStringLiteral("default"));
                        if (auto* s = self.data()) s->closeOverlay();
                    }
                },
                .onCardRightClick = {},
                .onCloseClick = [daemon, id]() {
                    if (auto* d = daemon.data()) d->removeHistory(id);
                },
                .onActionClick = [daemon, self, id](const QString& key) {
                    if (auto* d = daemon.data()) d->invokeAction(id, key);
                    if (auto* s = self.data()) s->closeOverlay();
                },
            };

            BuiltCard built = buildNotificationCard(m_cardsStack, item, pal, opt);
            m_cardEntries.push_back({built.root, built.backdrop, curY, built.height});
            curY += built.height + kCenterCardGap;
        }

        m_stackHeight = std::max<qreal>(0.0, curY - kCenterCardGap);
        m_viewportHeight = std::min(m_stackHeight, maxStackH);
        m_maxScroll = std::max<qreal>(0.0, m_stackHeight - m_viewportHeight);
        m_scrollY = std::clamp(m_scrollY, 0.0, m_maxScroll);
        m_clearY = kCenterCardsTopY + m_viewportHeight + kClearBtnGapTop;
        m_windowHeight = static_cast<int>(std::ceil(m_clearY + kClearBtnSz));
    }

    if (width() != kCenterWidth || height() != m_windowHeight) {
        resize(kCenterWidth, m_windowHeight);
    }
    if (m_open) applyLayerConfig(m_screen, m_windowHeight);
    syncChromeGeometry();
    if (m_open) updateInputRegion();
}

void NotificationCenterWindow::applySlideProgress(qreal t) {
    const qreal clamped = motion::clamp01(t);
    if (m_stage) {
        const OverlayAnchor anchor = m_ctx.panels
            ? m_ctx.panels->overlayLayout().notificationsAnchor
            : OverlayAnchor::TopEnd;
        const qreal offset = 1.0 - clamped;
        qreal sx = 0.0;
        qreal sy = 0.0;
        if (anchor == OverlayAnchor::TopCenter || anchor == OverlayAnchor::Center) {
            sy = -static_cast<qreal>(std::min(m_windowHeight, 96)) * offset;
        } else if (anchor == OverlayAnchor::BottomCenter) {
            sy = static_cast<qreal>(std::min(m_windowHeight, 96)) * offset;
        } else if (anchor == OverlayAnchor::TopStart || anchor == OverlayAnchor::BottomStart) {
            sx = -(static_cast<qreal>(kCenterWidth) + 16.0) * offset;
        } else {
            sx = (static_cast<qreal>(kCenterWidth) + 16.0) * offset;
        }
        m_stage->setPosition(QPointF(sx, sy));
        m_stage->setOpacity(std::min<qreal>(1.0, clamped * 2.5));
        m_stage->setSize(QSizeF(static_cast<qreal>(kCenterWidth), static_cast<qreal>(m_windowHeight)));
    }
    update();
}

void NotificationCenterWindow::finishClose() {
    m_ageTimer.stop();
    closeDismissLayer();
    deactivateAllBackdrops();
    clearInputMaskRegion();
    (void)lerp::kit::setWindowInputRegion(this, QRegion());
    if (isVisible()) {
        ShellLayerWindow::hideAndTrim();
    }
    emit closed();
}

void NotificationCenterWindow::openOn(QScreen* screen) {
    QScreen* target = resolveTargetScreen(screen);
    m_screen = target;

    if (!m_open) {
        m_open = true;
        ++openCenterCount();
        notifyToastWindowsOfCenterState();
    }

    m_scrollY = 0.0;
    m_closeHovered = false;
    m_clearHovered = false;
    rebuild();

    openDismissLayer(target, QStringLiteral("lerp-bar-dismiss"));
    applyLayerConfig(target, m_windowHeight);
    m_transition->open(isReduceMotion(), true);
    show();
    requestActivate();
    updateInputRegion();
    if (!m_ageTimer.isActive()) m_ageTimer.start();
}

void NotificationCenterWindow::closeOverlay() {
    if (!m_open) return;
    m_open = false;
    openCenterCount() = std::max(0, openCenterCount() - 1);
    notifyToastWindowsOfCenterState();

    closeDismissLayer();
    clearInputMaskRegion();
    (void)lerp::kit::setWindowInputRegion(this, QRegion());

    if (!isVisible()) {
        finishClose();
        return;
    }
    m_transition->close(isReduceMotion());
}

void NotificationCenterWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    if (m_open) {
        syncChromeGeometry();
        updateInputRegion();
    }
}

void NotificationCenterWindow::wheelEvent(QWheelEvent* ev) {
    if (!ev || !m_open || !m_hasHistory || m_maxScroll <= 0.0) {
        if (ev) ev->ignore();
        return;
    }
    const qreal delta = !ev->pixelDelta().isNull()
        ? static_cast<qreal>(ev->pixelDelta().y())
        : static_cast<qreal>(ev->angleDelta().y()) * 0.45;
    if (std::abs(delta) < 0.01) {
        ev->ignore();
        return;
    }
    const qreal next = std::clamp(m_scrollY - delta, 0.0, m_maxScroll);
    if (std::abs(next - m_scrollY) > 0.25) {
        m_scrollY = next;
        syncScrollState();
        updateInputRegion();
        update();
    }
    ev->accept();
}

} // namespace lerp::shell

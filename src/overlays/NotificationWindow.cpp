#include "overlays/NotificationWindow.hpp"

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
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QRegion>
#include <QResizeEvent>
#include <QScreen>
#include <QUrl>
#include <QVariantAnimation>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <utility>

namespace lerp::shell {

namespace {

constexpr int kToastWidth = 364;
constexpr int kToastBadgePad = 6;
constexpr int kToastGap = 10;
constexpr int kToastMarginTopExtra = 8;
constexpr int kToastMarginRight = 10;
constexpr qreal kToastCardRadius = 18.0;

constexpr int kCenterWidth = 380;
constexpr int kCenterMarginTopExtra = 6;
constexpr int kCenterMarginRight = 8;
constexpr qreal kCenterEmptyH = 64.0;
constexpr qreal kCenterEmptyLabelY = 18.0;
constexpr qreal kCenterEmptyLabelH = 28.0;

constexpr qreal kHeaderX = 14.0;
constexpr qreal kHeaderY = 8.0;
constexpr qreal kHeaderH = 32.0;
constexpr qreal kHeaderClearSz = 24.0;
constexpr qreal kHeaderClearR = 12.0;
constexpr qreal kHeaderClearGlyphSz = 11.0;

constexpr qreal kViewportX = 4.0;
constexpr qreal kViewportY = 46.0;
constexpr qreal kViewportW = static_cast<qreal>(kCenterWidth) - 8.0;
constexpr qreal kCardsColX = 8.0;
constexpr qreal kCardsColW = kViewportW - 16.0;
constexpr qreal kCardsPadY = 6.0;
constexpr qreal kCenterCardGap = 10.0;
constexpr qreal kCenterMinViewportH = 240.0;
constexpr qreal kCenterBottomChromeReserve = 160.0;

constexpr qreal kGroupHeaderH = 28.0;
constexpr qreal kGroupPillH = 24.0;
constexpr qreal kGroupPillR = 12.0;
constexpr qreal kGroupPillGap = 6.0;
constexpr qreal kGroupPillPadX = 26.0;
constexpr qreal kGroupCloseGlyphSz = 11.0;

constexpr qreal kClearBotGapTop = 12.0;
constexpr qreal kClearBotSz = 28.0;
constexpr qreal kClearBotR = 14.0;
constexpr qreal kClearBotGlyphSz = 12.0;
constexpr qreal kClearBotPadBottom = 14.0;

constexpr qreal kCardRadius = 20.0;
constexpr qreal kCardMinH = 74.0;
constexpr qreal kCardPadX = 14.0;
constexpr qreal kCardPadTop = 14.0;
constexpr qreal kCardPadBottom = 16.0;
constexpr qreal kIconX = 14.0;
constexpr qreal kIconY = 15.0;
constexpr qreal kIconSz = 44.0;
constexpr qreal kIconR = 10.0;
constexpr qreal kIconBellSz = 24.0;
constexpr qreal kBodyX = 70.0;
constexpr qreal kBodyRightReserve = 44.0;
constexpr qreal kBodySpacing = 2.0;

constexpr qreal kCardCloseOffset = -6.0;
constexpr qreal kCardCloseSz = 22.0;
constexpr qreal kCardCloseR = 11.0;
constexpr qreal kCardCloseGlyphSz = 10.0;

constexpr qreal kActionPillH = 24.0;
constexpr qreal kActionPillR = 12.0;
constexpr qreal kActionGap = 6.0;

constexpr int kBackdropFeatherL = 44;
constexpr int kBackdropFeatherB = 48;
constexpr int kBackdropNotifW = kCenterWidth + kCenterMarginRight;
constexpr qreal kBackdropMaxOpacity = 0.78;
constexpr qreal kBackdropSlidePx = 72.0;

constexpr int kCenterOpenMs = 460;
constexpr int kCenterCloseMs = 280;
constexpr int kCenterHeightAnimMs = 560;
constexpr int kAgeRefreshMs = 30000;

struct BackdropAnchorLayout {
    bool isBottom = false;
    bool isStart = false;
    bool isCenterH = false;
    bool isCenterAll = false;
    BackdropMaskEdges feathered;
};

BackdropAnchorLayout resolveBackdropAnchor(OverlayAnchor anchor) noexcept {
    BackdropAnchorLayout a;
    a.isBottom = (anchor == OverlayAnchor::BottomStart
                  || anchor == OverlayAnchor::BottomCenter
                  || anchor == OverlayAnchor::BottomEnd);
    a.isStart = (anchor == OverlayAnchor::TopStart || anchor == OverlayAnchor::BottomStart);
    a.isCenterH = (anchor == OverlayAnchor::TopCenter
                   || anchor == OverlayAnchor::BottomCenter
                   || anchor == OverlayAnchor::Center);
    a.isCenterAll = (anchor == OverlayAnchor::Center);
    a.feathered = {
        .left = a.isCenterH || !a.isStart,
        .right = a.isCenterH || a.isStart,
        .top = a.isCenterAll || a.isBottom,
        .bottom = a.isCenterAll || !a.isBottom,
    };
    return a;
}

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

bool resolvedGamingActive(const ShellContext& ctx) {
    if (ctx.gamingActive) return ctx.gamingActive();
    return ctx.settings && ctx.settings->system().gamingMode.get();
}

OverlayAnchor resolvedNotifAnchor(const ShellContext& ctx) {
    return ctx.panels
        ? ctx.panels->overlayLayout().notificationsAnchor
        : OverlayAnchor::TopEnd;
}

void configureNotifOverlay(ShellLayerWindow* win, const ShellContext& ctx, QScreen* screen,
                           int w, int h, int marginVertExtra, int marginHoriz,
                           lerp::kit::LayerSurfaceConfig::KeyboardMode kb) {
    if (screen && win->screen() != screen) win->setScreen(screen);
    const OverlayAnchor anchor = resolvedNotifAnchor(ctx);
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

bool isRtlText(const QString& text) noexcept {
    for (const QChar ch : text) {
        const char16_t u = ch.unicode();
        if (u >= 0x0590 && u <= 0x08FF) return true;
    }
    return false;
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

// Peeking stacked layers beneath a collapsed group, with upper silhouettes cut out via
// DestinationOut so nothing overlaps behind the front card's compositor glass.
class StackPeekItem final : public QQuickPaintedItem {
public:
    StackPeekItem(QQuickItem* parent, qreal cardW, qreal baseH, qreal cardR,
                  int layers, bool dark)
        : QQuickPaintedItem(parent)
        , m_cardW(cardW)
        , m_baseH(baseH)
        , m_cardR(cardR)
        , m_layers(std::clamp(layers, 0, 2))
        , m_dark(dark) {
        const qreal stackH = stackPeekHeightForLayers(m_layers);
        m_stripTop = std::max<qreal>(0.0, m_baseH - 38.0);
        setPosition(QPointF(0.0, m_stripTop));
        setSize(QSizeF(m_cardW, std::max<qreal>(1.0, (m_baseH + stackH) - m_stripTop)));
        setAntialiasing(true);
        setMipmap(false);
        setOpaquePainting(false);
    }

    void paint(QPainter* painter) override {
        if (!painter || m_layers <= 0 || width() <= 0.0 || height() <= 0.0) return;

        const qreal dpr = window() ? std::max<qreal>(1.0, window()->effectiveDevicePixelRatio()) : 1.0;
        const int physW = std::max(1, static_cast<int>(std::ceil(width() * dpr)));
        const int physH = std::max(1, static_cast<int>(std::ceil(height() * dpr)));

        auto drawMaskedLayer = [&](qreal inset, qreal peekH, qreal layerR,
                                   const QColor& topCol, const QColor& botCol,
                                   const QColor& borderCol, bool clipFirstPeek) {
            QImage buf(physW, physH, QImage::Format_ARGB32_Premultiplied);
            buf.setDevicePixelRatio(dpr);
            buf.fill(Qt::transparent);

            QPainter p(&buf);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.translate(0.0, -m_stripTop);

            const QRectF rect(inset, m_baseH + peekH - 38.0,
                              std::max<qreal>(0.0, m_cardW - inset * 2.0), 38.0);
            QLinearGradient grad(rect.topLeft(), rect.bottomLeft());
            grad.setColorAt(0.0, topCol);
            grad.setColorAt(1.0, botCol);

            p.setPen(Qt::NoPen);
            p.setBrush(grad);
            p.drawRoundedRect(rect, layerR, layerR);

            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(borderCol, 1.0));
            const qreal strokeR = std::max<qreal>(0.0, layerR - 0.5);
            p.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), strokeR, strokeR);

            p.setCompositionMode(QPainter::CompositionMode_DestinationOut);
            p.setPen(Qt::NoPen);
            p.setBrush(Qt::black);
            p.drawRoundedRect(QRectF(0.0, 0.0, m_cardW, m_baseH), m_cardR, m_cardR);
            if (clipFirstPeek) {
                p.drawRoundedRect(
                    QRectF(12.0, m_baseH - 28.0, std::max<qreal>(0.0, m_cardW - 24.0), 38.0),
                    18.0, 18.0);
            }
            p.end();

            painter->drawImage(QPointF(0.0, 0.0), buf);
        };

        if (m_layers >= 2) {
            drawMaskedLayer(
                24.0, 19.0, 16.0,
                m_dark ? QColor::fromRgbF(0.020, 0.024, 0.055, 0.58) : QColor::fromRgbF(0.90, 0.91, 0.97, 0.66),
                m_dark ? QColor::fromRgbF(0.038, 0.042, 0.076, 0.50) : QColor::fromRgbF(0.92, 0.93, 0.99, 0.64),
                m_dark ? QColor::fromRgbF(0.65, 0.72, 0.88, 0.08) : QColor::fromRgbF(0.10, 0.12, 0.18, 0.07),
                true);
        }
        if (m_layers >= 1) {
            drawMaskedLayer(
                12.0, 10.0, 18.0,
                m_dark ? QColor::fromRgbF(0.030, 0.035, 0.070, 0.72) : QColor::fromRgbF(0.92, 0.93, 0.98, 0.86),
                m_dark ? QColor::fromRgbF(0.055, 0.060, 0.098, 0.66) : QColor::fromRgbF(0.95, 0.96, 1.00, 0.86),
                m_dark ? QColor::fromRgbF(0.65, 0.72, 0.88, 0.13) : QColor::fromRgbF(0.10, 0.12, 0.18, 0.10),
                false);
        }
    }

private:
    qreal m_cardW = 0.0;
    qreal m_baseH = 0.0;
    qreal m_cardR = kCardRadius;
    qreal m_stripTop = 0.0;
    int m_layers = 0;
    bool m_dark = true;
};

struct CardOptions {
    qreal xPos = 0.0;
    qreal yPos = 0.0;
    qreal width = kCardsColW;
    qreal radius = kCardRadius;
    int stackLayers = 0;
    bool showTime = false;
    bool showActions = true;
    bool glassEnabled = true;
    bool reduceTransparency = false;
    int iconPhysPx = 88;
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
    qreal totalHeight = 0.0;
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
    root->setPosition(QPointF(opt.xPos, opt.yPos));
    root->setWidth(opt.width);
    root->setClip(false);

    auto* card = new QQuickItem(root);
    card->setWidth(opt.width);
    card->setZ(10.0);
    card->setClip(false);

    auto* backdrop = new lerp::kit::BackdropBlur(card);
    backdrop->setZ(0.0);

    auto* fallbackBg = ui::makeFlex(card, 0.0, 0.0, opt.width, 0.0);
    fallbackBg->setZ(0.0);

    lerp::kit::FlexItem* criticalRim = nullptr;
    if (item.urgency == 2) {
        criticalRim = ui::makeFlex(card, 0.0, 0.0, opt.width, 0.0);
        criticalRim->setCustomBackground(Qt::transparent, opt.radius);
        criticalRim->setCustomBorder(pal.danger, 1.0);
        criticalRim->setZ(5.0);
    }

    auto* hit = ui::makeHit(card, 0.0, 0.0, opt.width, 0.0, 1.0);
    hit->onClick = opt.onCardClick;
    hit->onRightClick = opt.onCardRightClick;

    bool isThumb = false;
    if (const QImage img = resolveNotifIconImage(item, opt.iconPhysPx, opt.iconCache, &isThumb);
        !img.isNull()) {
        auto* iv = new lerp::kit::ImageView(card);
        iv->setFixedSize(kIconSz, kIconSz);
        ui::place(iv, kIconX, kIconY, kIconSz, kIconSz);
        iv->setFit(isThumb ? lerp::kit::ImageFit::Cover : lerp::kit::ImageFit::Contain);
        iv->setRadius(kIconR);
        iv->setImage(img);
        iv->setZ(2.0);
    } else {
        const QColor badgeBg = item.urgency == 2 ? pal.danger : pal.accent;
        auto* tile = ui::makeFlex(card, kIconX, kIconY, kIconSz, kIconSz);
        tile->setCustomBackground(badgeBg, kIconR);
        tile->setZ(2.0);

        auto* bell = ui::makeGlyph(tile, QStringLiteral("bell"),
                                   (kIconSz - kIconBellSz) * 0.5,
                                   (kIconSz - kIconBellSz) * 0.5,
                                   kIconBellSz, 1.0);
        bell->setColor(lerp::kit::Theme::readableOn(badgeBg));
    }

    qreal timeW = 0.0;
    if (opt.showTime) {
        if (const QString rel = formatRelativeTime(item.timestampMs, opt.nowMs); !rel.isEmpty()) {
            auto* tsLabel = makeAutoLabel(card, 12, QFont::Normal, pal.fg2, rel);
            tsLabel->setZ(3.0);
            timeW = std::ceil(tsLabel->implicitWidth());
            ui::place(tsLabel, opt.width - kCardPadX - timeW, kCardPadTop,
                      timeW, tsLabel->implicitHeight());
        }
    }

    const qreal rightClearance = timeW > 0.0
        ? std::max<qreal>(kBodyRightReserve, timeW + kCardPadX + 8.0)
        : kBodyRightReserve;
    const qreal textW = std::max<qreal>(80.0, opt.width - kBodyX - rightClearance);

    qreal curY = kCardPadTop;
    bool hasText = false;
    auto addTextLine = [&](const QString& text, int px, QFont::Weight weight,
                           const QColor& color, int maxLines, bool wrap) {
        if (text.isEmpty()) return;
        if (hasText) curY += kBodySpacing;
        auto* lbl = makeAutoLabel(card, px, weight, color);
        lbl->setWrap(wrap);
        lbl->setMaxLines(maxLines);
        lbl->setElide(lerp::kit::TextElide::Right);
        lbl->setFixedWidth(textW);
        if (isRtlText(text)) lbl->setTextAlign(lerp::kit::TextAlign::End);
        lbl->setText(text);
        lbl->setZ(2.0);
        lbl->setPosition(QPointF(kBodyX, curY));
        curY += lbl->implicitHeight();
        hasText = true;
    };

    const QString summary = item.summary.trimmed();
    const QString eyebrow = item.urgency == 2 ? QStringLiteral("TIME SENSITIVE") : item.appName.trimmed();
    if (!eyebrow.isEmpty() && (item.urgency == 2 || eyebrow != summary)) {
        addTextLine(eyebrow, 11, item.urgency == 2 ? QFont::Bold : QFont::DemiBold,
                    item.urgency == 2 ? pal.accent : pal.fg2, 1, false);
    }
    addTextLine(summary, 14, QFont::Bold, pal.fg, 2, true);
    addTextLine(stripNotifMarkup(item.body), 13, QFont::Normal, withAlphaF(pal.fg, 0.85), 3, true);

    auto hoverState = std::make_shared<CardHoverState>();

    // Overhanging top-left (-6, -6) close badge revealed on hover.
    auto* closeBtn = ui::makeHit(card, kCardCloseOffset, kCardCloseOffset,
                                 kCardCloseSz, kCardCloseSz, 12.0);
    closeBtn->setOpacity(0.0);
    closeBtn->setEnabled(false);

    const QColor closeIdleBg = pal.dark ? QColor::fromRgbF(0.24, 0.24, 0.26, 0.88)
                                        : QColor::fromRgbF(0.96, 0.96, 0.98, 0.92);
    const QColor closeHovBg = pal.dark ? QColor::fromRgbF(0.34, 0.34, 0.38, 0.94)
                                       : QColor::fromRgbF(0.88, 0.88, 0.92, 0.96);
    const QColor closeBorder = pal.dark ? QColor::fromRgbF(1.0, 1.0, 1.0, 0.22)
                                        : QColor::fromRgbF(0.0, 0.0, 0.0, 0.14);

    auto* closePill = ui::makeFlex(closeBtn, 0.0, 0.0, kCardCloseSz, kCardCloseSz,
                                   lerp::kit::CornerCurve::Circular);
    closePill->setCustomBackground(closeIdleBg, kCardCloseR);
    closePill->setCustomBorder(closeBorder, 1.0);

    auto* closeGlyph = ui::makeGlyph(closeBtn, QStringLiteral("close"),
                                     (kCardCloseSz - kCardCloseGlyphSz) * 0.5,
                                     (kCardCloseSz - kCardCloseGlyphSz) * 0.5,
                                     kCardCloseGlyphSz, 1.0);
    closeGlyph->setColor(pal.fg);

    auto syncHoverChrome = [hoverState, closeBtn]() {
        const bool showClose = hoverState->any();
        closeBtn->setOpacity(showClose ? 1.0 : 0.0);
        closeBtn->setEnabled(showClose);
    };

    hit->onHoverChanged = [hoverState, syncHoverChrome](bool h) {
        hoverState->card = h;
        syncHoverChrome();
    };
    closeBtn->onHoverChanged = [hoverState, syncHoverChrome, closePill,
                                closeIdleBg, closeHovBg, closeBorder](bool h) {
        hoverState->close = h;
        closePill->setCustomBackground(h ? closeHovBg : closeIdleBg, kCardCloseR);
        closePill->setCustomBorder(closeBorder, 1.0);
        syncHoverChrome();
    };
    closeBtn->onClick = opt.onCloseClick;

    if (opt.showActions) {
        qreal ax = kBodyX;
        const qreal rowY = curY + 8.0;
        const qreal actionMaxX = opt.width - kCardPadX;
        int placed = 0;
        for (const NotifAction& act : item.actions) {
            if (act.key.isEmpty() || act.key == QLatin1String("default")) continue;
            const QString text = act.label.trimmed();
            if (text.isEmpty()) continue;

            auto* lbl = makeAutoLabel(card, 11, QFont::Medium, pal.fg, text);
            lbl->setMaxLines(1);
            lbl->setElide(lerp::kit::TextElide::Right);
            const qreal desiredW = std::ceil(lbl->implicitWidth()) + 20.0;
            const qreal remainW = actionMaxX - ax;
            if (placed > 0 && desiredW > remainW) {
                disposeQuickItem(lbl);
                break;
            }
            const qreal pillW = std::min(desiredW, std::max<qreal>(44.0, remainW));

            auto* pillHit = ui::makeHit(card, ax, rowY, pillW, kActionPillH, 3.0);
            auto* pillBg = ui::makeFlex(pillHit, 0.0, 0.0, pillW, kActionPillH,
                                        lerp::kit::CornerCurve::Circular);
            pillBg->setCustomBackground(pal.btnOff, kActionPillR);

            lbl->setParentItem(pillHit);
            lbl->setFixedWidth(std::max<qreal>(20.0, pillW - 16.0));
            lbl->setTextAlign(lerp::kit::TextAlign::Center);
            lbl->setPosition(QPointF(8.0, (kActionPillH - lbl->implicitHeight()) * 0.5));
            lbl->setZ(1.0);

            pillHit->onHoverChanged = [hoverState, syncHoverChrome, pillBg,
                                       off = pal.btnOff, hov = pal.btnHover](bool h) {
                hoverState->actions = std::max(0, hoverState->actions + (h ? 1 : -1));
                pillBg->setCustomBackground(h ? hov : off, kActionPillR);
                syncHoverChrome();
            };
            pillHit->onClick = [cb = opt.onActionClick, key = act.key]() {
                if (cb) cb(key);
            };
            ax += pillW + kActionGap;
            ++placed;
        }
        if (placed > 0) curY = rowY + kActionPillH;
    }

    const qreal bodyH = std::max<qreal>(0.0, curY - kCardPadTop);
    const qreal cardH = std::max<qreal>(kCardMinH, std::ceil(bodyH + kCardPadTop + kCardPadBottom));
    const qreal stackH = stackPeekHeightForLayers(opt.stackLayers);
    const qreal totalH = cardH + stackH;

    card->setImplicitWidth(opt.width);
    card->setImplicitHeight(cardH);
    card->setSize(QSizeF(opt.width, cardH));
    hit->setSize(QSizeF(opt.width, cardH));

    syncGlassSurface(backdrop, fallbackBg, QRectF(0.0, 0.0, opt.width, cardH),
                     opt.radius, QStringLiteral("liquid"),
                     opt.glassEnabled, opt.reduceTransparency, pal);
    if (criticalRim) criticalRim->setSize(QSizeF(opt.width, cardH));

    if (opt.stackLayers > 0) {
        auto* peek = new StackPeekItem(root, opt.width, cardH, opt.radius, opt.stackLayers, pal.dark);
        peek->setZ(4.0);

        auto* peekHit = ui::makeHit(root, 0.0, cardH, opt.width, stackH, 5.0);
        peekHit->onClick = opt.onCardClick;
    }

    root->setImplicitWidth(opt.width);
    root->setImplicitHeight(totalH);
    root->setSize(QSizeF(opt.width, totalH));

    return {root, backdrop, totalH};
}

} // namespace

NotifBackdropWindow::NotifBackdropWindow(const ShellContext& ctx, QWindow* parent)
    : ShellLayerWindow(parent)
    , m_ctx(ctx) {
    m_maskView = new lerp::kit::ImageView(contentItem());
    m_maskView->setFit(lerp::kit::ImageFit::Stretch);
    m_maskView->setRadius(0.0);
    m_maskView->setOpacity(0.0);

    m_heightAnim = new QVariantAnimation(this);
    m_heightAnim->setDuration(kCenterHeightAnimMs);
    m_heightAnim->setEasingCurve(QEasingCurve::OutQuint);
    connect(m_heightAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        m_displayedNotifH = v.toReal();
        syncMaskGeometry();
    });
}

NotifBackdropWindow::~NotifBackdropWindow() {
    if (m_heightAnim) m_heightAnim->stop();
}

void NotifBackdropWindow::applyLayerConfig(QScreen* screen) {
    m_screen = screen;
    if (screen && this->screen() != screen) setScreen(screen);

    const BackdropAnchorLayout a = resolveBackdropAnchor(resolvedNotifAnchor(m_ctx));
    const EdgeMargins edges = overlayEdgeMargins(m_ctx, screen);
    const int scrW = (screen && screen->size().width() > 0) ? screen->size().width() : 1920;
    const int scrH = (screen && screen->size().height() > 0) ? screen->size().height() : 1080;

    const int desiredW = a.isCenterH
        ? (kCenterWidth + kBackdropFeatherL * 2)
        : (kBackdropNotifW + kBackdropFeatherL);
    const int winW = std::min(scrW, desiredW);
    const int availH = std::max(1, scrH - edges.top - edges.bottom);
    const int winH = a.isCenterAll
        ? std::min(availH, std::max(1, static_cast<int>(std::ceil(m_displayedNotifH + kBackdropFeatherB * 2))))
        : availH;

    if (width() != winW || height() != winH) resize(winW, winH);

    lerp::kit::LayerSurfaceConfig cfg;
    cfg.layer = lerp::kit::LayerSurfaceConfig::Layer::Top;
    cfg.layerNamespace = QStringLiteral("lerp-notif-bg");
    cfg.screenName = screen ? screen->name() : QString();
    cfg.exclusiveZone = -1;
    cfg.keyboard = lerp::kit::LayerSurfaceConfig::KeyboardMode::None;

    if (a.isCenterAll) {
        cfg.anchorTop = false;
        cfg.anchorBottom = false;
        cfg.anchorLeft = false;
        cfg.anchorRight = false;
        cfg.explicitSize = QSize(winW, winH);
    } else {
        cfg.anchorTop = true;
        cfg.anchorBottom = true;
        cfg.anchorLeft = a.isStart;
        cfg.anchorRight = !a.isStart && !a.isCenterH;
        cfg.marginTop = edges.top;
        cfg.marginBottom = edges.bottom;
        if (cfg.anchorLeft) cfg.marginLeft = edges.left;
        if (cfg.anchorRight) cfg.marginRight = edges.right;
        cfg.explicitSize = QSize(winW, 0);
    }

    setLayerConfig(cfg);
    setInputMaskRegion(QRegion());
}

void NotifBackdropWindow::syncMaskGeometry() {
    if (!m_maskView) return;

    const BackdropAnchorLayout a = resolveBackdropAnchor(resolvedNotifAnchor(m_ctx));
    const int winW = std::max(1, width());
    const int winH = std::max(1, height());
    const int extraV = a.isCenterAll ? (kBackdropFeatherB * 2) : kBackdropFeatherB;
    const int boxH = std::clamp(
        static_cast<int>(std::ceil(m_displayedNotifH + static_cast<qreal>(extraV))),
        1, winH);

    if (!m_hasMask || winW != m_lastMaskW || boxH != m_lastMaskH || a.feathered != m_lastEdges) {
        m_hasMask = true;
        m_lastMaskW = winW;
        m_lastMaskH = boxH;
        m_lastEdges = a.feathered;
        m_maskView->setImage(renderNotifBackdropMask(winW, boxH, a.feathered));
    }

    qreal slideX = 0.0;
    if (!a.isCenterH) {
        const qreal shift = std::round((1.0 - m_progress) * kBackdropSlidePx);
        slideX = a.isStart ? -shift : shift;
    }
    const qreal maskY = a.isBottom ? static_cast<qreal>(winH - boxH) : 0.0;

    m_maskView->setPosition(QPointF(slideX, maskY));
    m_maskView->setSize(QSizeF(static_cast<qreal>(winW), static_cast<qreal>(boxH)));
    m_maskView->setOpacity(m_progress * kBackdropMaxOpacity);
}

void NotifBackdropWindow::openOn(QScreen* screen, qreal targetNotifH) {
    m_heightAnim->stop();
    m_targetNotifH = std::max<qreal>(kCenterEmptyH, targetNotifH);
    m_displayedNotifH = m_targetNotifH;
    applyLayerConfig(screen);
    syncMaskGeometry();
    if (!isVisible()) show();
    setInputMaskRegion(QRegion());
}

void NotifBackdropWindow::setTargetHeight(qreal targetNotifH, bool reduceMotion) {
    const qreal clampedH = std::max<qreal>(kCenterEmptyH, targetNotifH);
    if (std::abs(clampedH - m_targetNotifH) < 0.5) return;
    m_targetNotifH = clampedH;

    if (reduceMotion || !isVisible()) {
        m_heightAnim->stop();
        m_displayedNotifH = m_targetNotifH;
        if (resolvedNotifAnchor(m_ctx) == OverlayAnchor::Center && m_screen) {
            applyLayerConfig(m_screen);
        }
        syncMaskGeometry();
        return;
    }

    m_heightAnim->stop();
    m_heightAnim->setStartValue(m_displayedNotifH);
    m_heightAnim->setEndValue(m_targetNotifH);
    m_heightAnim->start();
}

void NotifBackdropWindow::setProgress(qreal t) {
    m_progress = motion::clamp01(t);
    syncMaskGeometry();
    update();
}

void NotifBackdropWindow::closeAndTrim() {
    if (m_heightAnim) m_heightAnim->stop();
    m_progress = 0.0;
    if (m_maskView) {
        m_maskView->setOpacity(0.0);
        m_maskView->clear();
    }
    m_hasMask = false;
    clearInputMaskRegion();
    (void)lerp::kit::setWindowInputRegion(this, QRegion());
    if (isVisible()) ShellLayerWindow::hideAndTrim();
}

void NotifBackdropWindow::resizeEvent(QResizeEvent* ev) {
    ShellLayerWindow::resizeEvent(ev);
    if (isVisible()) syncMaskGeometry();
}

NotificationToastWindow::NotificationToastWindow(const ShellContext& ctx, QWindow* parent)
    : ShellLayerWindow(parent)
    , m_ctx(ctx) {
    resize(kToastWidth + kToastBadgePad, 1);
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
    if (isVisible()) ShellLayerWindow::hideAndTrim();
}

void NotificationToastWindow::applyLayerConfig(QScreen* screen, int totalWidth, int totalHeight) {
    configureNotifOverlay(this, m_ctx, screen, totalWidth, totalHeight,
                          std::max(0, kToastMarginTopExtra - kToastBadgePad),
                          kToastMarginRight,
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
    const int iconPhysPx = std::max(44, static_cast<int>(std::ceil(kIconSz * dpr)));
    const OverlayPalette pal = policy::palette(m_ctx);
    const bool glassOn = policy::isGlassEnabled(m_ctx);
    const bool reduceTrans = policy::isReduceTransparency(m_ctx);

    QPointer<NotifDaemon> daemon(m_ctx.notif);
    const int winW = kToastWidth + kToastBadgePad;
    qreal curY = static_cast<qreal>(kToastBadgePad);
    QRegion inputRegion;

    for (const NotificationItem& item : visibleToasts) {
        const quint32 id = item.id;
        const bool defaultAct = hasDefaultAction(item);

        CardOptions opt{
            .xPos = static_cast<qreal>(kToastBadgePad),
            .yPos = curY,
            .width = static_cast<qreal>(kToastWidth),
            .radius = kToastCardRadius,
            .stackLayers = 0,
            .showTime = false,
            .showActions = true,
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

        inputRegion += QRect(kToastBadgePad, static_cast<int>(std::floor(curY)),
                             kToastWidth, static_cast<int>(std::ceil(built.totalHeight)));
        inputRegion += QRect(0, std::max(0, static_cast<int>(std::floor(curY - kToastBadgePad))),
                             static_cast<int>(kCardCloseSz), static_cast<int>(kCardCloseSz));
        curY += built.totalHeight + static_cast<qreal>(kToastGap);
    }

    const int totalH = std::max(1, static_cast<int>(std::ceil(curY - static_cast<qreal>(kToastGap))));
    if (width() != winW || height() != totalH) resize(winW, totalH);
    applyLayerConfig(target, winW, totalH);
    if (!isVisible()) show();
    setInputMaskRegion(inputRegion);
}

NotificationCenterWindow::NotificationCenterWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, true, parent)
    , m_backdrop(std::make_unique<NotifBackdropWindow>(ctx)) {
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
    if (m_ctx.settings) {
        m_ctx.settings->system().gamingMode.observe(this, [this]() {
            onAppearanceChanged();
        });
    }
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
    clearHistoryRows();
    if (m_backdrop) m_backdrop->closeAndTrim();
    if (m_open) {
        m_open = false;
        openCenterCount() = std::max(0, openCenterCount() - 1);
        notifyToastWindowsOfCenterState();
    }
    closeDismissLayer();
}

bool NotificationCenterWindow::isBackdropBlurAllowed() const {
    return isGlassEnabled() && !isReduceTransparency() && !resolvedGamingActive(m_ctx);
}

void NotificationCenterWindow::onAppearanceChanged() {
    if (!m_open) return;
    if (m_backdrop) {
        if (isBackdropBlurAllowed()) {
            if (!m_backdrop->isVisible()) {
                m_backdrop->openOn(m_screen, static_cast<qreal>(m_windowHeight));
            }
            m_backdrop->setProgress(m_transition->value());
        } else if (m_backdrop->isVisible()) {
            m_backdrop->closeAndTrim();
        }
    }
    rebuild();
}

void NotificationCenterWindow::onBeforeClose() {
    closeOverlay();
}

void NotificationCenterWindow::onFinishClose() {
    finishClose();
}

void NotificationCenterWindow::setGroupExpanded(const QString& groupKey, bool expanded) {
    if (expanded) {
        if (m_expandedApps.contains(groupKey)) return;
        m_expandedApps.insert(groupKey);
    } else if (!m_expandedApps.remove(groupKey)) {
        return;
    }
    if (m_open) rebuild();
}

void NotificationCenterWindow::buildUi() {
    m_stage = new QQuickItem(contentItem());
    ui::place(m_stage, 0.0, 0.0, static_cast<qreal>(kCenterWidth), static_cast<qreal>(m_windowHeight));

    const qreal headerW = static_cast<qreal>(kCenterWidth) - kHeaderX * 2.0;
    m_header = new QQuickItem(m_stage);
    ui::place(m_header, kHeaderX, kHeaderY, headerW, kHeaderH);
    m_header->setZ(3.0);
    m_header->setVisible(false);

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

    auto clearAll = [this]() {
        if (m_ctx.notif) m_ctx.notif->clearHistory();
    };
    initGlassCloseCircle(m_header, headerW - kHeaderClearSz, (kHeaderH - kHeaderClearSz) * 0.5,
                         kHeaderClearSz, kHeaderClearR, kHeaderClearGlyphSz, 1.0,
                         &m_clearTopGlass, &m_clearTopGlyph, &m_clearTopHovered, clearAll);

    m_emptyBox = new QQuickItem(m_stage);
    ui::place(m_emptyBox, 0.0, 0.0, static_cast<qreal>(kCenterWidth), kCenterEmptyH);
    m_emptyBox->setZ(2.0);
    m_emptyBox->setVisible(false);

    m_emptyGlass.attach(m_emptyBox,
                        QRectF(kCardsColX + kViewportX, 0.0, kCardsColW, kCenterEmptyH),
                        kCardRadius, QStringLiteral("liquid"), false, false);
    m_emptyGlass.deactivate();
    m_emptyLabel = makeAutoLabel(m_emptyBox, 13, QFont::DemiBold, {}, QStringLiteral("No recent notifications"));
    m_emptyLabel->setZ(1.0);

    m_cardsViewport = new QQuickItem(m_stage);
    m_cardsViewport->setPosition(QPointF(kViewportX, kViewportY));
    m_cardsViewport->setWidth(kViewportW);
    m_cardsViewport->setZ(2.0);
    m_cardsViewport->setVisible(false);

    m_cardsStack = new QQuickItem(m_cardsViewport);
    m_cardsStack->setPosition(QPointF(kCardsColX, 0.0));
    m_cardsStack->setWidth(kCardsColW);
    m_cardsStack->setClip(false);

    m_clearBotBtn = initGlassCloseCircle(
        m_stage, 0.0, 0.0, kClearBotSz, kClearBotR, kClearBotGlyphSz, 3.0,
        &m_clearBotGlass, &m_clearBotGlyph, &m_clearBotHovered, clearAll);
    m_clearBotBtn->setVisible(false);
}

void NotificationCenterWindow::deactivateRow(const RowEntry& entry) {
    if (entry.backdrop) {
        entry.backdrop->setActive(false);
        entry.backdrop->setVisible(false);
    }
    for (const auto& pill : entry.headerPills) {
        if (pill) pill->deactivate();
    }
}

void NotificationCenterWindow::clearHistoryRows() {
    for (const RowEntry& entry : m_rowEntries) {
        deactivateRow(entry);
        disposeQuickItem(entry.root);
    }
    m_rowEntries.clear();
}

void NotificationCenterWindow::deactivateAllBackdrops() {
    m_clearTopGlass.deactivate();
    m_emptyGlass.deactivate();
    m_clearBotGlass.deactivate();
    for (const RowEntry& entry : m_rowEntries) {
        deactivateRow(entry);
    }
}

void NotificationCenterWindow::syncChromeGeometry() {
    const OverlayPalette pal = currentPalette();
    const bool glassOn = isGlassEnabled();
    const bool reduceTrans = isReduceTransparency();

    if (!m_hasHistory) {
        m_header->setVisible(false);
        m_clearTopGlass.deactivate();
        m_clearBotGlass.deactivate();

        ui::place(m_emptyBox, 0.0, 0.0, static_cast<qreal>(kCenterWidth), kCenterEmptyH);
        m_emptyLabel->setCustomColor(pal.fg);
        m_emptyLabel->setPosition(QPointF(
            (static_cast<qreal>(kCenterWidth) - m_emptyLabel->implicitWidth()) * 0.5,
            kCenterEmptyLabelY + (kCenterEmptyLabelH - m_emptyLabel->implicitHeight()) * 0.5));

        if (isBackdropBlurAllowed()) {
            m_emptyGlass.deactivate();
            if (auto* fb = m_emptyGlass.fallbackBg()) fb->setVisible(false);
        } else {
            m_emptyGlass.sync(glassOn, reduceTrans, pal);
        }
        return;
    }

    m_emptyGlass.deactivate();
    if (auto* fb = m_emptyGlass.fallbackBg()) fb->setVisible(false);

    m_header->setVisible(true);
    m_titleLabel->setCustomColor(pal.fg);
    m_titleLabel->setPosition(QPointF(0.0, (kHeaderH - m_titleLabel->implicitHeight()) * 0.5));

    m_clearTopGlass.setHovered(m_clearTopHovered);
    m_clearTopGlass.sync(glassOn, reduceTrans, pal);
    m_clearTopGlyph->setColor(m_clearTopHovered ? pal.fg : pal.fg2);

    ui::place(m_cardsViewport, kViewportX, kViewportY, kViewportW, m_viewportHeight);
    m_cardsViewport->setClip(m_maxScroll > 0.0);
    m_cardsStack->setSize(QSizeF(kCardsColW, m_stackHeight));

    const qreal clearX = (static_cast<qreal>(kCenterWidth) - kClearBotSz) * 0.5;
    m_clearBotBtn->setPosition(QPointF(clearX, m_clearY));
    m_clearBotGlass.setHovered(m_clearBotHovered);
    m_clearBotGlass.sync(glassOn, reduceTrans, pal);
    m_clearBotGlyph->setColor(m_clearBotHovered ? pal.fg : pal.fg2);

    syncScrollState();
}

void NotificationCenterWindow::syncScrollState() {
    if (!m_hasHistory) return;
    m_cardsStack->setPosition(QPointF(kCardsColX, -m_scrollY));

    const OverlayPalette pal = currentPalette();
    const bool glassOn = isGlassEnabled();
    const bool reduceTrans = isReduceTransparency();
    const bool analytical = glassOn
        && !reduceTrans
        && lerp::kit::BackdropBlur::protocolAvailable();

    for (const RowEntry& entry : m_rowEntries) {
        const qreal top = entry.y - m_scrollY;
        const qreal bot = top + entry.height;
        const bool visibleInViewport = (bot > 0.0 && top < m_viewportHeight);
        if (entry.root) entry.root->setVisible(visibleInViewport);
        if (entry.backdrop) {
            const bool active = visibleInViewport && analytical;
            entry.backdrop->setVisible(active);
            entry.backdrop->setActive(active);
        }
        for (const auto& pill : entry.headerPills) {
            if (!pill) continue;
            if (visibleInViewport) pill->sync(glassOn, reduceTrans, pal);
            else pill->deactivate();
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
    if (!m_hasHistory) {
        region += QRect(0, 0, kCenterWidth, static_cast<int>(kCenterEmptyH));
        setInputMaskRegion(region);
        return;
    }

    const int titleW = std::max(120, static_cast<int>(std::ceil(m_titleLabel->implicitWidth())));
    const int titleH = std::max(22, static_cast<int>(std::ceil(m_titleLabel->implicitHeight())));
    const int titleY = static_cast<int>(std::floor(kHeaderY + (kHeaderH - static_cast<qreal>(titleH)) * 0.5));
    region += QRect(static_cast<int>(kHeaderX), titleY, titleW, titleH);

    const int closeX = static_cast<int>(std::lround(static_cast<qreal>(kCenterWidth) - kHeaderX - kHeaderClearSz));
    const int closeY = static_cast<int>(std::lround(kHeaderY + (kHeaderH - kHeaderClearSz) * 0.5));
    region += QRect(closeX, closeY, static_cast<int>(kHeaderClearSz), static_cast<int>(kHeaderClearSz));

    const QRectF clipRect(kViewportX, kViewportY, kViewportW, m_viewportHeight);
    const qreal colLeft = kViewportX + kCardsColX;
    for (const RowEntry& entry : m_rowEntries) {
        const qreal rowTop = kViewportY + entry.y - m_scrollY;
        const QRectF rowRect = entry.isHeader
            ? QRectF(colLeft, rowTop, kCardsColW, entry.height)
            : QRectF(colLeft + kCardCloseOffset, rowTop + kCardCloseOffset,
                     kCardsColW - kCardCloseOffset, entry.height - kCardCloseOffset);
        const QRectF vis = rowRect.intersected(clipRect);
        if (!vis.isEmpty()) {
            region += QRect(static_cast<int>(std::floor(vis.left())),
                            static_cast<int>(std::floor(vis.top())),
                            std::max(1, static_cast<int>(std::ceil(vis.width()))),
                            std::max(1, static_cast<int>(std::ceil(vis.height()))));
        }
    }

    const int clearX = static_cast<int>(std::lround((static_cast<qreal>(kCenterWidth) - kClearBotSz) * 0.5));
    region += QRect(clearX,
                    static_cast<int>(std::floor(m_clearY)),
                    static_cast<int>(kClearBotSz),
                    static_cast<int>(kClearBotSz));

    setInputMaskRegion(region);
}

void NotificationCenterWindow::applyLayerConfig(QScreen* screen, int windowHeight) {
    configureNotifOverlay(this, m_ctx, screen, kCenterWidth, windowHeight,
                          kCenterMarginTopExtra, kCenterMarginRight,
                          lerp::kit::LayerSurfaceConfig::KeyboardMode::Exclusive);
}

NotificationCenterWindow::RowEntry NotificationCenterWindow::buildGroupHeaderRow(
    const NotificationDisplayRow& row,
    qreal yPos,
    const OverlayPalette& pal,
    bool glassOn,
    bool reduceTrans) {
    auto* hdrRoot = new QQuickItem(m_cardsStack);
    ui::place(hdrRoot, 0.0, yPos, kCardsColW, kGroupHeaderH);

    auto* showLessLbl = makeAutoLabel(hdrRoot, 12, QFont::Medium, pal.fg2, QStringLiteral("Show less"));
    const qreal showLessW = std::ceil(showLessLbl->implicitWidth()) + kGroupPillPadX;
    const qreal btnsW = showLessW + kGroupPillGap + kGroupPillH;
    const qreal pillY = (kGroupHeaderH - kGroupPillH) * 0.5;

    auto* appLbl = makeAutoLabel(hdrRoot, 13, QFont::DemiBold, pal.fg);
    appLbl->setMaxLines(1);
    appLbl->setElide(lerp::kit::TextElide::Right);
    appLbl->setFixedWidth(std::max<qreal>(40.0, kCardsColW - btnsW - 14.0));
    appLbl->setText(row.groupKey);
    appLbl->setPosition(QPointF(6.0, (kGroupHeaderH - appLbl->implicitHeight()) * 0.5));

    QPointer<NotificationCenterWindow> self(this);
    QPointer<NotifDaemon> daemon(m_ctx.notif);

    auto makeHeaderPill = [&](qreal x, qreal w, std::function<void()> onClick)
        -> std::pair<lerp::kit::InteractiveArea*, std::shared_ptr<GlassSurface>> {
        auto* btn = ui::makeHit(hdrRoot, x, pillY, w, kGroupPillH, 1.0);
        auto glass = std::make_shared<GlassSurface>();
        glass->attach(btn, QRectF(0.0, 0.0, w, kGroupPillH),
                      kGroupPillR, QStringLiteral("liquid"), false, true);
        glass->sync(glassOn, reduceTrans, pal);
        btn->onClick = std::move(onClick);
        return {btn, glass};
    };

    auto wirePillHover = [self](lerp::kit::InteractiveArea* btn,
                                std::shared_ptr<GlassSurface> glass,
                                std::function<void(const QColor&)> setFg) {
        btn->onHoverChanged = [self, glass = std::move(glass), setFg = std::move(setFg)](bool h) {
            auto* s = self.data();
            if (!s) return;
            const OverlayPalette p = s->currentPalette();
            glass->setHovered(h);
            glass->sync(s->isGlassEnabled(), s->isReduceTransparency(), p);
            setFg(h ? p.fg : p.fg2);
        };
    };

    auto [showLessBtn, showLessGlass] = makeHeaderPill(
        kCardsColW - btnsW, showLessW,
        [self, key = row.groupKey]() {
            if (auto* s = self.data()) s->setGroupExpanded(key, false);
        });
    showLessLbl->setParentItem(showLessBtn);
    showLessLbl->setPosition(QPointF(
        (showLessW - showLessLbl->implicitWidth()) * 0.5,
        (kGroupPillH - showLessLbl->implicitHeight()) * 0.5));
    showLessLbl->setZ(2.0);
    wirePillHover(showLessBtn, showLessGlass,
                  [showLessLbl](const QColor& c) { showLessLbl->setCustomColor(c); });

    auto [grpCloseBtn, grpCloseGlass] = makeHeaderPill(
        kCardsColW - kGroupPillH, kGroupPillH,
        [daemon, self, key = row.groupKey, nids = row.nids]() {
            if (auto* s = self.data()) s->m_expandedApps.remove(key);
            if (auto* d = daemon.data()) d->removeHistoryIds(nids);
        });
    auto* grpCloseGlyph = ui::makeGlyph(
        grpCloseBtn, QStringLiteral("close"),
        (kGroupPillH - kGroupCloseGlyphSz) * 0.5,
        (kGroupPillH - kGroupCloseGlyphSz) * 0.5,
        kGroupCloseGlyphSz, 2.0);
    grpCloseGlyph->setColor(pal.fg2);
    wirePillHover(grpCloseBtn, grpCloseGlass,
                  [grpCloseGlyph](const QColor& c) { grpCloseGlyph->setColor(c); });

    return RowEntry{
        .root = hdrRoot,
        .backdrop = nullptr,
        .headerPills = {showLessGlass, grpCloseGlass},
        .y = yPos,
        .height = kGroupHeaderH,
        .isHeader = true,
    };
}

void NotificationCenterWindow::rebuild() {
    clearHistoryRows();

    const QVector<NotificationItem> history = m_ctx.notif
        ? m_ctx.notif->history()
        : QVector<NotificationItem>{};
    m_hasHistory = !history.isEmpty();

    const EdgeMargins edges = overlayEdgeMargins(m_ctx, m_screen);
    const int screenH = (m_screen && m_screen->size().height() > 0) ? m_screen->size().height() : 900;
    const qreal availScreenH = std::max<qreal>(
        kCenterMinViewportH,
        static_cast<qreal>(screenH - edges.top - edges.bottom) - kCenterBottomChromeReserve);

    if (!m_hasHistory) {
        m_expandedApps.clear();
        m_cardsViewport->setVisible(false);
        m_clearBotBtn->setVisible(false);
        m_emptyBox->setVisible(true);

        m_stackHeight = 0.0;
        m_viewportHeight = 0.0;
        m_scrollY = 0.0;
        m_maxScroll = 0.0;
        m_clearY = 0.0;
        m_windowHeight = static_cast<int>(kCenterEmptyH);
    } else {
        m_emptyBox->setVisible(false);
        m_cardsViewport->setVisible(true);
        m_clearBotBtn->setVisible(true);

        const OverlayPalette pal = currentPalette();
        const bool glassOn = isGlassEnabled();
        const bool reduceTrans = isReduceTransparency();
        const qreal dpr = m_screen ? std::max<qreal>(1.0, m_screen->devicePixelRatio())
                                   : std::max<qreal>(1.0, displayDpr());
        const int iconPhysPx = std::max(44, static_cast<int>(std::ceil(kIconSz * dpr)));
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

        const QVector<NotificationDisplayRow> rows = buildNotificationDisplayRows(history, m_expandedApps);
        QPointer<NotifDaemon> daemon(m_ctx.notif);
        QPointer<NotificationCenterWindow> self(this);

        qreal curY = kCardsPadY;
        m_rowEntries.reserve(rows.size());
        for (const NotificationDisplayRow& row : rows) {
            if (row.isHeader) {
                m_rowEntries.push_back(buildGroupHeaderRow(row, curY, pal, glassOn, reduceTrans));
                curY += kGroupHeaderH + kCenterCardGap;
                continue;
            }

            const NotificationItem& item = row.item;
            const quint32 id = item.id;
            const bool isCollapsedGroup = row.stackCount > 1;
            const bool defaultAct = hasDefaultAction(item);

            CardOptions opt{
                .xPos = 0.0,
                .yPos = curY,
                .width = kCardsColW,
                .radius = kCardRadius,
                .stackLayers = row.stackLayers(),
                .showTime = true,
                .showActions = !isCollapsedGroup,
                .glassEnabled = glassOn,
                .reduceTransparency = reduceTrans,
                .iconPhysPx = iconPhysPx,
                .nowMs = nowMs,
                .iconCache = m_ctx.iconCache,
                .onCardClick = [daemon, self, id, defaultAct, isCollapsedGroup,
                                key = row.groupKey]() {
                    auto* s = self.data();
                    if (isCollapsedGroup) {
                        if (s) s->setGroupExpanded(key, true);
                        return;
                    }
                    if (auto* d = daemon.data(); d && defaultAct) {
                        d->invokeAction(id, QStringLiteral("default"));
                    }
                    if (s) s->closeOverlay();
                },
                .onCardRightClick = {},
                .onCloseClick = [daemon, nids = row.nids]() {
                    if (auto* d = daemon.data()) d->removeHistoryIds(nids);
                },
                .onActionClick = [daemon, self, id](const QString& key) {
                    if (auto* d = daemon.data()) d->invokeAction(id, key);
                    if (auto* s = self.data()) s->closeOverlay();
                },
            };

            BuiltCard built = buildNotificationCard(m_cardsStack, item, pal, opt);
            m_rowEntries.push_back(RowEntry{
                .root = built.root,
                .backdrop = built.backdrop,
                .headerPills = {},
                .y = curY,
                .height = built.totalHeight,
                .isHeader = false,
            });
            curY += built.totalHeight + kCenterCardGap;
        }

        m_stackHeight = std::max<qreal>(0.0, curY - kCenterCardGap + kCardsPadY);
        m_viewportHeight = std::min(m_stackHeight, availScreenH);
        m_maxScroll = std::max<qreal>(0.0, m_stackHeight - m_viewportHeight);
        m_scrollY = std::clamp(m_scrollY, 0.0, m_maxScroll);
        m_clearY = kViewportY + m_viewportHeight + kClearBotGapTop;
        m_windowHeight = static_cast<int>(std::ceil(m_clearY + kClearBotSz + kClearBotPadBottom));
    }

    if (width() != kCenterWidth || height() != m_windowHeight) {
        resize(kCenterWidth, m_windowHeight);
    }
    if (m_open) {
        applyLayerConfig(m_screen, m_windowHeight);
        if (m_backdrop && m_backdrop->isVisible()) {
            m_backdrop->setTargetHeight(static_cast<qreal>(m_windowHeight), isReduceMotion());
        }
    }
    syncChromeGeometry();
    if (m_open) updateInputRegion();
}

void NotificationCenterWindow::applySlideProgress(qreal t) {
    const qreal clamped = motion::clamp01(t);
    if (m_stage) {
        const OverlayAnchor anchor = resolvedNotifAnchor(m_ctx);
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
    if (m_backdrop && m_backdrop->isVisible()) {
        m_backdrop->setProgress(clamped);
    }
    update();
}

void NotificationCenterWindow::finishClose() {
    m_ageTimer.stop();
    closeDismissLayer();
    deactivateAllBackdrops();
    if (m_backdrop) m_backdrop->closeAndTrim();
    clearInputMaskRegion();
    (void)lerp::kit::setWindowInputRegion(this, QRegion());
    if (isVisible()) ShellLayerWindow::hideAndTrim();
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
    m_clearTopHovered = false;
    m_clearBotHovered = false;
    rebuild();

    openDismissLayer(target, QStringLiteral("lerp-bar-dismiss"));
    if (m_backdrop) {
        if (isBackdropBlurAllowed()) {
            m_backdrop->openOn(target, static_cast<qreal>(m_windowHeight));
        } else {
            m_backdrop->closeAndTrim();
        }
    }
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
    m_expandedApps.clear();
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

#include "surfaces/BarItems.hpp"

#include "platform/HyprClient.hpp"
#include "ui/ShellGlass.hpp"

#include <lerp/kit/Glyphs.hpp>
#include <lerp/kit/LerpKit.hpp>

#include <QCursor>
#include <QHoverEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QQuickWindow>
#include <QScreen>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace lerp::shell {

namespace {

constexpr qreal kWsMargin = 5.0;
constexpr qreal kWsDotW = 11.0;
constexpr qreal kWsActiveW = 23.0;
constexpr qreal kWsGap = 5.0;
constexpr qreal kWsPillH = 11.0;

} // namespace

BarPalette paletteFor(bool dark) {
    const lerp::kit::Palette base = policy::themePalette(dark);
    const OverlayPalette ov = overlayPalette(dark);
    return {
        ov.fg,
        withAlpha(ov.fg, dark ? 158 : 140),
        withAlpha(ov.fg, dark ? 36 : 23),
        withAlpha(ov.fg, dark ? 46 : 31),
        withAlpha(ov.fg, dark ? 148 : 115),
        ov.fg,
        withAlpha(ov.fg, 31),
        withAlpha(ov.fg, dark ? 82 : 56),
        withAlpha(ov.fg, dark ? 115 : 89),
        base.windowBg,
    };
}

QPoint globalPosOf(const QQuickItem* item, const QPointF& localPos) {
    const QPointF p = item->mapToScene(localPos);
    if (const QQuickWindow* w = item->window()) {
        return w->screen() ? (w->screen()->geometry().topLeft() + p.toPoint()) : w->mapToGlobal(p.toPoint());
    }
    return p.toPoint();
}

void centerIn(QQuickItem* child, qreal pw, qreal ph, qreal cw, qreal ch, qreal dy) {
    child->setPosition(QPointF((pw - cw) * 0.5, (ph - ch) * 0.5 + dy));
    child->setSize(QSizeF(cw, ch));
}

QString formatActiveAppName(const WindowState& win) {
    QString raw = !win.appClass.trimmed().isEmpty() ? win.appClass.trimmed() : win.initialClass.trimmed();
    const bool fromClass = !raw.isEmpty();
    if (!fromClass) raw = win.title.trimmed();
    if (raw.isEmpty()) return QStringLiteral("Desktop");
    if (fromClass) {
        if (const qsizetype dot = raw.lastIndexOf(QLatin1Char('.')); dot >= 0 && dot + 1 < raw.size()) {
            if (const QString tail = raw.mid(dot + 1).trimmed(); !tail.isEmpty()) raw = tail;
        }
        if (raw == raw.toLower() && !raw.isEmpty()) raw[0] = raw[0].toUpper();
    }
    return raw;
}

QString shortKeymapCode(const QString& keymap) {
    const QString s = keymap.trimmed();
    if (s.isEmpty()) return QStringLiteral("US");
    const QString low = s.toLower();
    static constexpr std::pair<QLatin1StringView, QLatin1StringView> kMap[] = {
        {QLatin1StringView("english (uk)"), QLatin1StringView("GB")}, {QLatin1StringView("british"), QLatin1StringView("GB")},
        {QLatin1StringView("english"), QLatin1StringView("US")}, {QLatin1StringView("french"), QLatin1StringView("FR")},
        {QLatin1StringView("german"), QLatin1StringView("DE")}, {QLatin1StringView("arabic"), QLatin1StringView("AR")},
        {QLatin1StringView("spanish"), QLatin1StringView("ES")}, {QLatin1StringView("russian"), QLatin1StringView("RU")},
        {QLatin1StringView("italian"), QLatin1StringView("IT")}, {QLatin1StringView("portuguese"), QLatin1StringView("PT")},
        {QLatin1StringView("japanese"), QLatin1StringView("JA")}, {QLatin1StringView("korean"), QLatin1StringView("KO")},
        {QLatin1StringView("chinese"), QLatin1StringView("ZH")}, {QLatin1StringView("polish"), QLatin1StringView("PL")},
        {QLatin1StringView("dutch"), QLatin1StringView("NL")}, {QLatin1StringView("swedish"), QLatin1StringView("SV")},
        {QLatin1StringView("turkish"), QLatin1StringView("TR")}, {QLatin1StringView("ukrainian"), QLatin1StringView("UK")},
    };
    for (const auto& [needle, code] : kMap) {
        if (low.contains(needle)) return QString(code);
    }
    QString out;
    for (const QChar c : s) {
        if (c.isLetter()) { out.append(c.toUpper()); if (out.size() == 2) return out; }
    }
    return out.isEmpty() ? QStringLiteral("US") : out;
}

QImage tintImage(const QImage& src, const QColor& color) {
    QImage out = src.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    QPainter p(&out);
    p.setCompositionMode(QPainter::CompositionMode_SourceIn);
    p.fillRect(out.rect(), color);
    return out;
}

BarButton::BarButton(QQuickItem* parent) : QQuickItem(parent) {
    setAcceptHoverEvents(true);
    setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton | Qt::MiddleButton);
    m_pill = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, this);
    m_pill->setZ(-1.0);
    m_pill->setVisible(false);
}

void BarButton::setHoverColor(const QColor& c) {
    m_hoverColor = c;
    m_pill->setCustomBackground(c, std::max<qreal>(0.0, (height() - 6.0) * 0.5));
}

void BarButton::geometryChange(const QRectF& n, const QRectF& o) {
    QQuickItem::geometryChange(n, o);
    if (n.size() != o.size()) {
        const qreal ph = std::max<qreal>(0.0, height() - 6.0);
        m_pill->setPosition(QPointF(1.0, 3.0));
        m_pill->setSize(QSizeF(std::max<qreal>(0.0, width() - 2.0), ph));
        m_pill->setCustomBackground(m_hoverColor, ph * 0.5);
    }
}

void BarButton::itemChange(ItemChange c, const ItemChangeData& v) {
    QQuickItem::itemChange(c, v);
    if (c == ItemVisibleHasChanged && !isVisible()) {
        m_pressed = Qt::NoButton;
        m_pill->setVisible(false);
    }
}

void BarButton::hoverEnterEvent(QHoverEvent* ev) { m_pill->setVisible(true); ev->accept(); }
void BarButton::hoverLeaveEvent(QHoverEvent* ev) { m_pill->setVisible(false); ev->accept(); }

void BarButton::mousePressEvent(QMouseEvent* ev) {
    const auto b = ev->button();
    if (b == Qt::LeftButton || b == Qt::RightButton || b == Qt::MiddleButton) {
        m_pressed = b;
        ev->accept();
    } else {
        ev->ignore();
    }
}

void BarButton::mouseReleaseEvent(QMouseEvent* ev) {
    const auto b = ev->button();
    const bool ok = (b == m_pressed);
    m_pressed = Qt::NoButton;
    if (!ok) {
        ev->ignore();
        return;
    }
    if (boundingRect().contains(ev->position())) {
        const QPoint gp = globalPosOf(this, ev->position());
        if (b == Qt::LeftButton && onLeftClick) onLeftClick(gp);
        else if (b == Qt::RightButton && onRightClick) onRightClick(gp);
        else if (b == Qt::MiddleButton && onMiddleClick) onMiddleClick(gp);
    }
    ev->accept();
}

void BarButton::mouseUngrabEvent() {
    m_pressed = Qt::NoButton;
    m_pill->setVisible(false);
    QQuickItem::mouseUngrabEvent();
}

void BarButton::wheelEvent(QWheelEvent* ev) {
    if (!onWheel) {
        ev->ignore();
        return;
    }
    const int dy = ev->angleDelta().y() != 0 ? ev->angleDelta().y() : ev->pixelDelta().y();
    if (dy != 0) {
        onWheel(dy);
        ev->accept();
    } else {
        ev->ignore();
    }
}

WsBoxItem::WsBoxItem(QQuickItem* parent) : QQuickItem(parent) {
    setAcceptHoverEvents(true);
    setAcceptedMouseButtons(Qt::LeftButton);
    setCursor(QCursor(Qt::PointingHandCursor));
    m_halo = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, this);
    m_halo->setZ(-1.0);
    m_halo->setVisible(false);
    m_timer.start();
}

qreal WsBoxItem::sync(int count, int activeIndex, const BarPalette& pal, bool vertical, qreal crossAxisPx) {
    count = std::max(0, count);
    while (static_cast<int>(m_pills.size()) < count) {
        m_pills.push_back(new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, this));
    }
    while (static_cast<int>(m_pills.size()) > count) {
        auto* p = m_pills.back();
        m_pills.pop_back();
        p->setVisible(false);
        p->setParentItem(nullptr);
        p->deleteLater();
    }
    m_halo->setCustomBackground(pal.wsTrack, (kWsPillH + 6.0) * 0.5);
    qreal mainPos = kWsMargin;
    const qreal crossCenter = (crossAxisPx - kWsPillH) * 0.5;
    for (int i = 0; i < count; ++i) {
        const bool active = (i == activeIndex);
        const qreal len = active ? kWsActiveW : kWsDotW;
        auto* pill = m_pills[static_cast<size_t>(i)];
        if (vertical) {
            pill->setPosition(QPointF(crossCenter, mainPos));
            pill->setSize(QSizeF(kWsPillH, len));
        } else {
            pill->setPosition(QPointF(mainPos, crossCenter));
            pill->setSize(QSizeF(len, kWsPillH));
        }
        pill->setCustomBackground(active ? pal.wsActive : pal.wsInactive, kWsPillH * 0.5);
        mainPos += len + kWsGap;
    }
    updateHalo();
    return count > 0 ? (mainPos - kWsGap + kWsMargin) : 0.0;
}

void WsBoxItem::itemChange(ItemChange c, const ItemChangeData& v) {
    QQuickItem::itemChange(c, v);
    if (c == ItemVisibleHasChanged && !isVisible()) {
        m_pressIdx = -1;
        m_hoverIdx = -1;
        m_halo->setVisible(false);
    }
}

void WsBoxItem::hoverMoveEvent(QHoverEvent* ev) {
    m_hoverIdx = hitIndex(ev->position());
    updateHalo();
    ev->accept();
}

void WsBoxItem::hoverLeaveEvent(QHoverEvent* ev) {
    m_hoverIdx = -1;
    m_halo->setVisible(false);
    ev->accept();
}

void WsBoxItem::mousePressEvent(QMouseEvent* ev) {
    if (ev->button() == Qt::LeftButton) {
        m_pressIdx = hitIndex(ev->position());
        ev->accept();
    } else {
        ev->ignore();
    }
}

void WsBoxItem::mouseReleaseEvent(QMouseEvent* ev) {
    const int idx = m_pressIdx;
    m_pressIdx = -1;
    if (ev->button() != Qt::LeftButton || idx < 0) {
        ev->ignore();
        return;
    }
    if (hitIndex(ev->position()) == idx && onSelect) onSelect(idx);
    ev->accept();
}

void WsBoxItem::mouseUngrabEvent() {
    m_pressIdx = -1;
    m_hoverIdx = -1;
    m_halo->setVisible(false);
    QQuickItem::mouseUngrabEvent();
}

void WsBoxItem::wheelEvent(QWheelEvent* ev) {
    if (!onStep) { ev->ignore(); return; }
    const qint64 now = m_timer.elapsed();
    if (now - m_lastStepMs > 400) m_accumY = 0;
    m_accumY += (ev->angleDelta().y() != 0 ? ev->angleDelta().y() : ev->pixelDelta().y());
    if (std::abs(m_accumY) >= 120 && now - m_lastStepMs >= 150) {
        onStep(m_accumY > 0 ? -1 : 1);
        m_accumY = 0;
        m_lastStepMs = now;
    }
    ev->accept();
}

int WsBoxItem::hitIndex(const QPointF& pos) const {
    for (int i = 0; i < static_cast<int>(m_pills.size()); ++i) {
        const auto* p = m_pills[static_cast<size_t>(i)];
        if (pos.x() >= p->x() - 3.0 && pos.x() <= p->x() + p->width() + 3.0
            && pos.y() >= p->y() - 4.0 && pos.y() <= p->y() + p->height() + 4.0) {
            return i;
        }
    }
    return -1;
}

void WsBoxItem::updateHalo() {
    if (m_hoverIdx < 0 || m_hoverIdx >= static_cast<int>(m_pills.size())) { m_halo->setVisible(false); return; }
    const auto* p = m_pills[static_cast<size_t>(m_hoverIdx)];
    m_halo->setPosition(QPointF(p->x() - 3.0, p->y() - 3.0));
    m_halo->setSize(QSizeF(p->width() + 6.0, p->height() + 6.0));
    m_halo->setVisible(true);
}

BatteryBadge::BatteryBadge(QQuickItem* parent) : QQuickItem(parent) {
    m_body = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, this);
    m_body->setClip(true);
    m_body->setSize(QSizeF(25.0, 13.0));
    auto* host = new QQuickItem(m_body);
    host->setSize(QSizeF(25.0, 13.0));
    m_fill = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, host);
    m_cap = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, this);
    m_cap->setPosition(QPointF(26.0, 4.5));
    m_cap->setSize(QSizeF(2.0, 4.0));
    m_pct = new lerp::kit::Label(m_body);
    m_pct->setFontSize(10);
    m_pct->setFontWeight(QFont::Bold);
    m_pct->setMonospace(false);
    m_pct->setElide(lerp::kit::TextElide::None);
    m_innerBolt = new lerp::kit::SystemGlyph(m_body);
    m_innerBolt->setKind(QStringLiteral("bolt"));
    m_outerBolt = new lerp::kit::SystemGlyph(this);
    m_outerBolt->setKind(QStringLiteral("bolt"));
    m_outerBolt->setColor(lerp::kit::Theme::paletteFor(true).success);
    m_outerBolt->setPosition(QPointF(30.0, 1.5));
    m_outerBolt->setSize(QSizeF(10.0, 10.0));
}

qreal BatteryBadge::badgeWidth() const noexcept { return m_outerBolt->isVisible() ? 40.0 : 28.0; }

void BatteryBadge::sync(int pct, bool charging, bool showPct, const BarPalette& pal) {
    const lerp::kit::Palette base = policy::themePalette(true);
    const QColor fillColor = charging ? base.success
                                      : (pct <= 15 ? base.danger : pal.fg);
    m_body->setCustomBackground(pal.batTrack, 4.0);
    m_fill->setCustomBackground(fillColor, 3.0);
    m_fill->setSize(QSizeF(25.0 * static_cast<qreal>(pct) / 100.0, 13.0));
    m_cap->setCustomBackground(pal.batCap, 1.0);
    m_pct->setCustomColor(pal.batText);
    m_pct->setText(QString::number(pct));
    m_pct->setVisible(showPct);
    centerIn(m_pct, 25.0, 13.0, std::ceil(m_pct->implicitWidth()), std::ceil(m_pct->implicitHeight()));
    m_innerBolt->setColor(pal.batText);
    m_innerBolt->setVisible(charging && !showPct);
    centerIn(m_innerBolt, 25.0, 13.0, 9.0, 9.0);
    m_outerBolt->setVisible(charging && showPct);
}

HotCornerSensor::HotCornerSensor(QQuickItem* parent) : QQuickItem(parent) {
    setAcceptHoverEvents(true);
    setAcceptedMouseButtons(Qt::NoButton);
    setSize(QSizeF(kSensorSize, kSensorSize));
}

void HotCornerSensor::itemChange(ItemChange c, const ItemChangeData& v) {
    QQuickItem::itemChange(c, v);
    if (c == ItemVisibleHasChanged && !isVisible()) {
        setActive(false);
    }
}

void HotCornerSensor::hoverEnterEvent(QHoverEvent* ev) {
    setActive(withinCorner(ev->position()));
    ev->ignore();
}

void HotCornerSensor::hoverMoveEvent(QHoverEvent* ev) {
    setActive(withinCorner(ev->position()));
    ev->ignore();
}

void HotCornerSensor::hoverLeaveEvent(QHoverEvent* ev) {
    setActive(false);
    ev->ignore();
}

void HotCornerSensor::setActive(bool active) {
    if (m_active == active) return;
    m_active = active;
    if (onActiveChanged) onActiveChanged(m_active);
}

bool HotCornerSensor::withinCorner(const QPointF& pos) noexcept {
    return pos.x() >= 0.0 && pos.y() >= 0.0
        && pos.x() <= kActiveThreshold && pos.y() <= kActiveThreshold;
}

} // namespace lerp::shell

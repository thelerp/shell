#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QQuickItem>
#include <QString>

#include <functional>
#include <vector>

class QHoverEvent;
class QMouseEvent;
class QWheelEvent;

namespace lerp::kit {
class FlexItem;
class Label;
class SystemGlyph;
} // namespace lerp::kit

namespace lerp::shell {

struct WindowState;

inline constexpr qreal kBarInnerH = 28.0;

struct BarPalette {
    QColor fg, fg2, hover, wsTrack, wsInactive, wsActive, sep, batTrack, batCap, batText;
};

[[nodiscard]] BarPalette paletteFor(bool dark);
[[nodiscard]] QPoint globalPosOf(const QQuickItem* item, const QPointF& localPos);
void centerIn(QQuickItem* child, qreal pw, qreal ph, qreal cw, qreal ch, qreal dy = 0.0);
[[nodiscard]] QString formatActiveAppName(const WindowState& win);
[[nodiscard]] QString shortKeymapCode(const QString& keymap);
[[nodiscard]] QImage tintImage(const QImage& src, const QColor& color);

class BarButton final : public QQuickItem {
public:
    explicit BarButton(QQuickItem* parent = nullptr);
    void setHoverColor(const QColor& c);

    std::function<void(const QPoint&)> onLeftClick, onRightClick, onMiddleClick;
    std::function<void(int)> onWheel;

protected:
    void geometryChange(const QRectF& n, const QRectF& o) override;
    void itemChange(ItemChange c, const ItemChangeData& v) override;
    void hoverEnterEvent(QHoverEvent* ev) override;
    void hoverLeaveEvent(QHoverEvent* ev) override;
    void mousePressEvent(QMouseEvent* ev) override;
    void mouseReleaseEvent(QMouseEvent* ev) override;
    void mouseUngrabEvent() override;
    void wheelEvent(QWheelEvent* ev) override;

private:
    lerp::kit::FlexItem* m_pill = nullptr;
    QColor m_hoverColor;
    Qt::MouseButton m_pressed = Qt::NoButton;
};

class WsBoxItem final : public QQuickItem {
public:
    explicit WsBoxItem(QQuickItem* parent = nullptr);

    [[nodiscard]] qreal sync(int count, int activeIndex, const BarPalette& pal,
                             bool vertical = false, qreal crossAxisPx = kBarInnerH);

    // onSelect receives the 0-based pill index; onStep receives -1 or +1.
    std::function<void(int)> onSelect, onStep;

protected:
    void itemChange(ItemChange c, const ItemChangeData& v) override;
    void hoverMoveEvent(QHoverEvent* ev) override;
    void hoverLeaveEvent(QHoverEvent* ev) override;
    void mousePressEvent(QMouseEvent* ev) override;
    void mouseReleaseEvent(QMouseEvent* ev) override;
    void mouseUngrabEvent() override;
    void wheelEvent(QWheelEvent* ev) override;

private:
    [[nodiscard]] int hitIndex(const QPointF& pos) const;
    void updateHalo();

    lerp::kit::FlexItem* m_halo = nullptr;
    std::vector<lerp::kit::FlexItem*> m_pills;
    QElapsedTimer m_timer;
    qint64 m_lastStepMs = -1000;
    int m_accumY = 0;
    int m_hoverIdx = -1;
    int m_pressIdx = -1;
};

class BatteryBadge final : public QQuickItem {
public:
    explicit BatteryBadge(QQuickItem* parent = nullptr);

    [[nodiscard]] qreal badgeWidth() const noexcept;
    void sync(int pct, bool charging, bool showPct, const BarPalette& pal);

private:
    lerp::kit::FlexItem *m_body = nullptr, *m_fill = nullptr, *m_cap = nullptr;
    lerp::kit::Label* m_pct = nullptr;
    lerp::kit::SystemGlyph *m_innerBolt = nullptr, *m_outerBolt = nullptr;
};

class HotCornerSensor final : public QQuickItem {
public:
    static constexpr qreal kSensorSize = 6.0;
    static constexpr qreal kActiveThreshold = 4.0;

    explicit HotCornerSensor(QQuickItem* parent = nullptr);

    [[nodiscard]] bool isCornerActive() const noexcept { return m_active; }

    std::function<void(bool)> onActiveChanged;

protected:
    void itemChange(ItemChange c, const ItemChangeData& v) override;
    void hoverEnterEvent(QHoverEvent* ev) override;
    void hoverMoveEvent(QHoverEvent* ev) override;
    void hoverLeaveEvent(QHoverEvent* ev) override;

private:
    void setActive(bool active);
    [[nodiscard]] static bool withinCorner(const QPointF& pos) noexcept;

    bool m_active = false;
};

} // namespace lerp::shell

#pragma once

#include "ui/ShellWindow.hpp"

#include <lerp/kit/LerpKit.hpp>

#include <QPointF>
#include <QString>
#include <QVector>

#include <functional>
#include <vector>

class QKeyEvent;
class QQuickItem;
class QResizeEvent;
class QScreen;

namespace lerp::kit {
class FlexItem;
class Icon;
class Label;
class SystemGlyph;
} // namespace lerp::kit

namespace lerp::shell {

// Canonical shell menu styling matching the left-of-menu-bar SystemMenu
// (BarPopoverWindow::buildSystemMenu) across Dock, Desktop, and Plugin menus.
namespace menu_style {
inline constexpr qreal kRadius = lerp::kit::Tokens::Radius::Card; // 14.0
inline constexpr qreal kPadX = 6.0;
inline constexpr qreal kPadY = 7.0;
inline constexpr qreal kRowH = 26.0;
inline constexpr qreal kSepH = 11.0;
inline constexpr qreal kGlyphSize = 15.0;
inline constexpr qreal kGlyphGap = 5.0;
inline constexpr qreal kRowPadLeft = 10.0;
inline constexpr qreal kRowPadRight = lerp::kit::Tokens::Space::Sm;
inline constexpr qreal kMinWidth = 180.0;
inline constexpr qreal kMaxWidth = 360.0;
inline constexpr int kEdgeMargin = 8;
inline constexpr int kDockGapPx = 10;
inline constexpr int kOpenMs = 220;
inline constexpr int kCloseMs = 130;
inline constexpr qreal kClosedScale = 0.95;
inline constexpr qreal kDisabledOpacity = 0.35;
} // namespace menu_style

struct ContextMenuSwatch {
    QString name;
    QString label;
    QColor color;
    bool active = false;
};

struct ContextMenuEntry {
    bool isSep = false;
    bool isSwatches = false;
    bool disabled = false;
    bool confirm = false;
    QString label;
    QString glyphKind;
    lerp::kit::IconId icon = lerp::kit::IconId::None;
    QVector<ContextMenuSwatch> swatches;
    std::function<void(const QString& name)> onSwatch;
    std::function<void()> run;

    static ContextMenuEntry separator() {
        ContextMenuEntry e;
        e.isSep = true;
        return e;
    }

    static ContextMenuEntry swatchRow(QVector<ContextMenuSwatch> list,
                                      std::function<void(const QString& name)> cb) {
        ContextMenuEntry e;
        e.isSwatches = true;
        e.swatches = std::move(list);
        e.onSwatch = std::move(cb);
        return e;
    }

    static ContextMenuEntry glyph(QString label, QString glyphKind, std::function<void()> run,
                                  bool confirm = false, bool disabled = false) {
        ContextMenuEntry e;
        e.label = std::move(label);
        e.glyphKind = std::move(glyphKind);
        e.run = std::move(run);
        e.confirm = confirm;
        e.disabled = disabled;
        return e;
    }

    static ContextMenuEntry lucide(QString label, lerp::kit::IconId icon, std::function<void()> run,
                                   bool confirm = false, bool disabled = false) {
        ContextMenuEntry e;
        e.label = std::move(label);
        e.icon = icon;
        e.run = std::move(run);
        e.confirm = confirm;
        e.disabled = disabled;
        return e;
    }

    static ContextMenuEntry plain(QString label, std::function<void()> run,
                                  bool confirm = false, bool disabled = false) {
        ContextMenuEntry e;
        e.label = std::move(label);
        e.run = std::move(run);
        e.confirm = confirm;
        e.disabled = disabled;
        return e;
    }
};

class ContextMenuWindow final : public OverlayWindowBase {
    Q_OBJECT

public:
    explicit ContextMenuWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~ContextMenuWindow() override;

    void openAbove(QScreen* screen,
                   qreal anchorCenterX,
                   qreal anchorTopFromBottomPx,
                   QVector<ContextMenuEntry> entries,
                   const QString& layerNs = QStringLiteral("lerp-dock-menu"),
                   const QString& dismissNs = QStringLiteral("lerp-dock-dismiss"));

    void openAt(QScreen* screen,
                const QPointF& pos,
                QVector<ContextMenuEntry> entries,
                const QString& layerNs = QStringLiteral("lerp-desktop-menu"),
                const QString& dismissNs = QStringLiteral("lerp-desktop-dismiss"));

    void closeOverlay();

protected:
    void onAppearanceChanged() override;
    void onBeforeClose() override;
    void onFinishClose() override;
    void keyPressEvent(QKeyEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    enum class AnchorMode : std::uint8_t { AboveBottom, AtPoint };

    struct RowUi {
        bool isSep = false;
        bool disabled = false;
        bool confirm = false;
        QString label;
        lerp::kit::FlexItem* pill = nullptr;
        lerp::kit::SystemGlyph* glyph = nullptr;
        lerp::kit::Icon* icon = nullptr;
        lerp::kit::Label* text = nullptr;
    };

    void showInternal(QScreen* screen, QVector<ContextMenuEntry> entries,
                      const QString& layerNs, const QString& dismissNs);
    void clearBody();
    void rebuildContent();
    void updateRowVisuals();
    void activateRow(int index);
    void stepSelection(int delta);
    void applyGeometryAndSurface(int widthPx, int heightPx);
    void applyStageAnim(qreal t);
    void syncGlass();

    QQuickItem* m_stage = nullptr;
    GlassSurface m_glass;
    QQuickItem* m_body = nullptr;

    AnchorMode m_anchorMode = AnchorMode::AtPoint;
    QPointF m_anchorPos;
    qreal m_anchorCenterX = 0.0;
    qreal m_anchorTopFromBottomPx = 0.0;
    QString m_layerNs;

    QVector<ContextMenuEntry> m_entries;
    std::vector<RowUi> m_rows;
    int m_selectedIndex = -1;
    int m_armedIndex = -1;
};

} // namespace lerp::shell

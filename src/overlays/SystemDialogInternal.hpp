#pragma once

#include "ShellContext.hpp"

#include <lerp/kit/LerpKit.hpp>

#include <QColor>
#include <QFont>
#include <QImage>
#include <QString>

#include <cstdint>
#include <functional>

class QQuickItem;

namespace lerp::shell::dialog_detail {

inline constexpr int kConfirmW = 360;
inline constexpr int kConfirmH = 186;
inline constexpr int kForceQuitW = 440;
inline constexpr int kForceQuitMinH = 290;
inline constexpr int kForceQuitMaxH = 440;
inline constexpr int kAppChooserW = 460;
inline constexpr int kAppChooserMinH = 390;
inline constexpr int kAppChooserMaxH = 460;
inline constexpr int kScreenShareW = 480;
inline constexpr int kScreenShareH = 412;
inline constexpr int kVolumeUnlockW = 400;
inline constexpr int kVolumeUnlockH = 232;

inline constexpr qreal kRowIconSz = 32.0;
inline constexpr qreal kListRowH = 54.0;
inline constexpr qreal kRowRadius = lerp::kit::Tokens::Radius::Xl;
inline constexpr qreal kCardRadius = lerp::kit::Tokens::Radius::Card;
inline constexpr qreal kPreviewRadius = 9.0;
inline constexpr qreal kButtonH = lerp::kit::Tokens::ControlSize::Lg;
inline constexpr qreal kFooterH = 64.0;
inline constexpr QColor kWhite(0xFF, 0xFF, 0xFF);

struct ModalPalette {
    bool dark = true;
    QColor sheetBg;
    QColor sheetRim;
    QColor fg;
    QColor fg2;
    QColor fg3;
    QColor sep;
    QColor accent;
    QColor accentBorder;
    QColor accentTint;
    QColor danger;
    QColor secondaryFill;
    QColor cardBg;
    QColor cardBorder;
    QColor previewBg;
    QColor previewBorder;
    QColor segTrack;
    QColor segTrackBorder;
    QColor segPill;
    QColor segDivider;
    QColor segInactiveFg;
    QColor checkOffBg;
    QColor checkOffBorder;
    QColor tagBg;
    QColor tagFg;
};

enum class PillRole : std::uint8_t {
    Secondary,
    Primary,
    Destructive,
};

[[nodiscard]] ModalPalette resolveModalPalette(const ShellContext& ctx);
[[nodiscard]] int rowIconPhysPx(qreal dpr) noexcept;

lerp::kit::Label* makeCustomLabel(const QString& text,
                                  int fontSize,
                                  QFont::Weight weight,
                                  const QColor& color,
                                  lerp::kit::TextElide elide = lerp::kit::TextElide::Right);
lerp::kit::FlexItem* makeModalHairline(const QColor& color);
lerp::kit::FlexItem* makeSpacerBand(qreal heightPx);
lerp::kit::TextField* makeFilterSearchField(const QString& placeholder,
                                            std::function<void(const QString&)> onTextChanged,
                                            std::function<void()> onAccepted);
lerp::kit::FlexItem* makeHeaderBadge(lerp::kit::IconId iconId, const QColor& bgColor);
QQuickItem* makeAppIconItem(const QImage& img,
                            lerp::kit::IconId fallbackIcon,
                            qreal sizePx,
                            const ModalPalette& pal);
lerp::kit::FlexItem* makeBadgeHeader(lerp::kit::IconId iconId,
                                     const QColor& badgeColor,
                                     const QString& title,
                                     const QString& subtitle,
                                     const ModalPalette& pal);
lerp::kit::FlexItem* makeEmptyPlaceholder(const QString& text, const ModalPalette& pal);
lerp::kit::Button* makePillButton(const QString& text,
                                  PillRole role,
                                  const ModalPalette& pal,
                                  std::function<void()> onClick);
lerp::kit::FlexItem* makeGhostTextButton(const QString& text,
                                         const ModalPalette& pal,
                                         std::function<void()> onClick);
void styleSelectableItem(lerp::kit::FlexItem* item,
                         bool selected,
                         bool isCard,
                         const ModalPalette& pal);

} // namespace lerp::shell::dialog_detail

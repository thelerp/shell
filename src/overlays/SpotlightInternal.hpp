#pragma once

#include "overlays/SpotlightSearch.hpp"

#include <lerp/kit/Declarative.hpp>
#include <lerp/kit/Glass.hpp>
#include <lerp/kit/LerpKit.hpp>

#include <QQuickItem>
#include <QStringView>

#include <algorithm>
#include <initializer_list>

namespace lerp::shell::spotlight_detail {

// Home split pill + 4 floating circles (exact SpotlightMorph geometry:
// headerH = 58, navGap = 10, navPitch = 68, homeW = 680, restPillW = 680 - 4*68 = 408)
inline constexpr int kHomeTotalWidth = 680;
inline constexpr qreal kHeaderH = 58.0;
inline constexpr qreal kHomeRadius = kHeaderH * 0.5; // 29.0
inline constexpr qreal kNavGap = 10.0;
inline constexpr qreal kNavPitch = kHeaderH + kNavGap; // 68.0
inline constexpr int kSurfacePadX = 64; // constant winW = appsGridW + 64 = 856

// Apps Grid window dimensions
inline constexpr int kAppsWindowWidth = 792;
inline constexpr int kAppsWindowHeight = 560;
inline constexpr qreal kAppsCardRadius = 24.0;
inline constexpr qreal kAppsHeaderH = kHeaderH;
inline constexpr qreal kAppsCatRowH = 42.0;
inline constexpr qreal kCatPillH = lerp::kit::Tokens::ControlSize::Sm; // 28
inline constexpr qreal kCatPillRadius = 14.0;
inline constexpr qreal kAppTileW = 104.0;
inline constexpr qreal kAppTileH = 96.0;
inline constexpr qreal kAppTileGap = lerp::kit::Tokens::Space::Xs;     // 4
inline constexpr qreal kAppTileRadius = lerp::kit::Tokens::Radius::Card; // 14
inline constexpr qreal kAppTileTopPad = 10.0;
inline constexpr qreal kAppTileIconGap = 6.0;
inline constexpr qreal kAppIconSize = 56.0;
inline constexpr qreal kSuggestedSepH = 14.0;
inline constexpr int kMinSuggestedFallback = 5;
inline constexpr qreal kAppListRowH = 44.0;
inline constexpr qreal kAppListIconSize = 26.0;
inline constexpr qreal kAppListRowRadius = lerp::kit::Tokens::Radius::Xl; // 12

// Results / Files / Actions / Clipboard / Emoji dimensions
inline constexpr int kMaxResultsHeight = 520;
inline constexpr int kMaxVisibleRows = 8;
inline constexpr int kMaxAllApps = 8;
inline constexpr int kMaxAllFiles = 5;
inline constexpr int kMaxModeResults = 40;
inline constexpr int kMaxScannedFiles = 600;
inline constexpr qreal kResultsHeaderH = kHeaderH;
inline constexpr qreal kResultsCardRadius = lerp::kit::Tokens::Radius::Window;       // 22
inline constexpr qreal kRowHeight = lerp::kit::Tokens::ControlSize::Header;          // 46
inline constexpr qreal kRowRadius = lerp::kit::Tokens::Radius::Xl;                   // 12
inline constexpr qreal kRowGap = lerp::kit::Tokens::Space::Xxs;                      // 2
inline constexpr qreal kIconBoxSize = lerp::kit::Tokens::ControlSize::Md;            // 32
inline constexpr qreal kHeaderGlyphSize = 18.0;
inline constexpr qreal kCircleGlyphSize = lerp::kit::Tokens::ControlSize::Xs; // 24 (matches CCBtn.qml circleBtn)
inline constexpr qint64 kAppsCacheTtlMs = 30'000;

struct WeightedField {
    QStringView text;
    int num = 1;
    int den = 1;
};

[[nodiscard]] inline int scoreWeightedFields(QStringView query,
                                             std::initializer_list<WeightedField> fields) noexcept {
    if (query.isEmpty()) return 0;
    int best = -1;
    for (const WeightedField& f : fields) {
        if (f.text.isEmpty()) continue;
        const int s = fuzzyScore(query, f.text);
        if (s >= 0) best = std::max(best, (s * f.num) / f.den);
    }
    return best;
}

inline void deactivateGlass(lerp::kit::BackdropBlur* backdrop, lerp::kit::FlexItem* fallback) {
    if (backdrop) {
        backdrop->setBlendPrimaryK(0.0);
        backdrop->setBlendGroupK(0.0);
        backdrop->setActive(false);
        backdrop->setVisible(false);
    }
    if (fallback) {
        fallback->setVisible(false);
    }
}

inline void setVisibleInLayout(QQuickItem* item, bool visible) {
    lerp::kit::ui::detail::setItemVisible(item, visible);
}

} // namespace lerp::shell::spotlight_detail

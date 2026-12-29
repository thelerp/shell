#pragma once

#include "platform/NotifDaemon.hpp"

#include <QImage>
#include <QSet>
#include <QString>
#include <QVector>

namespace lerp::shell {

[[nodiscard]] constexpr qreal stackPeekHeightForLayers(int layers) noexcept {
    if (layers <= 0) return 0.0;
    return layers == 1 ? 10.0 : 19.0;
}

struct NotificationDisplayRow {
    bool isHeader = false;
    QString groupKey;
    NotificationItem item;
    int stackCount = 1;
    QVector<quint32> nids;

    [[nodiscard]] int stackLayers() const noexcept {
        if (isHeader || stackCount <= 1) return 0;
        return stackCount >= 3 ? 2 : 1;
    }

    [[nodiscard]] qreal stackPeekHeight() const noexcept {
        return stackPeekHeightForLayers(stackLayers());
    }
};

struct BackdropMaskEdges {
    bool left = false;
    bool right = false;
    bool top = false;
    bool bottom = false;

    bool operator==(const BackdropMaskEdges&) const = default;
};

// Groups history newest-first by trimmed app name (falling back to "#<id>").
// Expanded multi-item groups emit a header row followed by individual cards;
// collapsed groups emit the newest item with stackCount > 1 and all group IDs.
[[nodiscard]] QVector<NotificationDisplayRow> buildNotificationDisplayRows(
    const QVector<NotificationItem>& history,
    const QSet<QString>& expandedApps);

// Renders a 1/4-resolution Gaussian-feathered alpha mask for the compositor's
// `lerp-notif-bg` blur_mask layer rule. Non-feathered edges stay opaque up to
// the screen/bar boundary; feathered edges taper strictly to zero alpha.
[[nodiscard]] QImage renderNotifBackdropMask(int logicalW,
                                             int logicalH,
                                             BackdropMaskEdges feathered);

} // namespace lerp::shell

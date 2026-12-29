#include "overlays/NotificationGrouping.hpp"

#include <QHash>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <vector>

namespace lerp::shell {

namespace {

constexpr qreal kMaskDownscale = 4.0;
constexpr qreal kFeatherInsetH = 30.0;
constexpr qreal kFeatherInsetV = 32.0;
constexpr qreal kSolidExtend = 48.0;
constexpr qreal kFeatherCornerR = 28.0;
constexpr double kBlurSigmaLogical = 13.0;
constexpr int kBoundaryTaperTexels = 2;

std::vector<float> makeGaussianKernel(double sigma, int& radiusOut) {
    const int radius = std::max(1, static_cast<int>(std::ceil(sigma * 3.0)));
    radiusOut = radius;
    std::vector<float> kernel(static_cast<std::size_t>(radius * 2 + 1));
    double sum = 0.0;
    const double invTwoSigmaSq = 1.0 / (2.0 * sigma * sigma);
    for (int i = -radius; i <= radius; ++i) {
        const double w = std::exp(-static_cast<double>(i * i) * invTwoSigmaSq);
        kernel[static_cast<std::size_t>(i + radius)] = static_cast<float>(w);
        sum += w;
    }
    const float invSum = static_cast<float>(1.0 / sum);
    for (float& v : kernel) v *= invSum;
    return kernel;
}

float boundaryTaper(int idx, int len, bool featherStart, bool featherEnd) noexcept {
    float f = 1.0f;
    if (featherStart && idx < kBoundaryTaperTexels) {
        f = std::min(f, static_cast<float>(idx) / static_cast<float>(kBoundaryTaperTexels));
    }
    if (featherEnd && (len - 1 - idx) < kBoundaryTaperTexels) {
        f = std::min(f, static_cast<float>(len - 1 - idx) / static_cast<float>(kBoundaryTaperTexels));
    }
    return f;
}

} // namespace

QVector<NotificationDisplayRow> buildNotificationDisplayRows(
    const QVector<NotificationItem>& history,
    const QSet<QString>& expandedApps) {
    struct Group {
        QString key;
        QVector<NotificationItem> items;
    };

    QVector<Group> groups;
    groups.reserve(history.size());
    QHash<QString, qsizetype> indexByKey;
    indexByKey.reserve(history.size());

    for (const NotificationItem& item : history) {
        QString key = item.appName.trimmed();
        if (key.isEmpty()) key = QStringLiteral("#%1").arg(item.id);
        const auto it = indexByKey.constFind(key);
        if (it == indexByKey.constEnd()) {
            indexByKey.insert(key, groups.size());
            groups.push_back(Group{key, {item}});
        } else {
            groups[*it].items.push_back(item);
        }
    }

    QVector<NotificationDisplayRow> out;
    out.reserve(history.size() + groups.size());

    for (const Group& grp : groups) {
        QVector<quint32> allNids;
        allNids.reserve(grp.items.size());
        for (const NotificationItem& it : grp.items) allNids.push_back(it.id);

        const int count = static_cast<int>(grp.items.size());
        if (count > 1 && expandedApps.contains(grp.key)) {
            out.push_back(NotificationDisplayRow{
                .isHeader = true,
                .groupKey = grp.key,
                .item = grp.items.front(),
                .stackCount = count,
                .nids = allNids,
            });
            for (const NotificationItem& it : grp.items) {
                out.push_back(NotificationDisplayRow{
                    .isHeader = false,
                    .groupKey = grp.key,
                    .item = it,
                    .stackCount = 1,
                    .nids = {it.id},
                });
            }
        } else {
            out.push_back(NotificationDisplayRow{
                .isHeader = false,
                .groupKey = grp.key,
                .item = grp.items.front(),
                .stackCount = count,
                .nids = std::move(allNids),
            });
        }
    }

    return out;
}

QImage renderNotifBackdropMask(int logicalW, int logicalH, BackdropMaskEdges feathered) {
    if (logicalW <= 0 || logicalH <= 0) return {};

    const int texW = std::max(1, static_cast<int>(std::ceil(static_cast<qreal>(logicalW) / kMaskDownscale)));
    const int texH = std::max(1, static_cast<int>(std::ceil(static_cast<qreal>(logicalH) / kMaskDownscale)));
    const qreal sx = static_cast<qreal>(texW) / static_cast<qreal>(logicalW);
    const qreal sy = static_cast<qreal>(texH) / static_cast<qreal>(logicalH);

    const qreal left = feathered.left ? kFeatherInsetH : -kSolidExtend;
    const qreal right = feathered.right ? (static_cast<qreal>(logicalW) - kFeatherInsetH)
                                        : (static_cast<qreal>(logicalW) + kSolidExtend);
    const qreal top = feathered.top ? kFeatherInsetV : -kSolidExtend;
    const qreal bottom = feathered.bottom ? (static_cast<qreal>(logicalH) - kFeatherInsetV)
                                          : (static_cast<qreal>(logicalH) + kSolidExtend);

    QImage maskImg(texW, texH, QImage::Format_Alpha8);
    maskImg.fill(0);
    {
        QPainter p(&maskImg);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::white);

        QPainterPath path;
        path.addRoundedRect(
            QRectF(left * sx, top * sy, std::max<qreal>(1.0, right - left) * sx,
                   std::max<qreal>(1.0, bottom - top) * sy),
            kFeatherCornerR * sx, kFeatherCornerR * sy);
        p.drawPath(path);
    }

    const std::size_t stride = static_cast<std::size_t>(texW);
    const std::size_t total = stride * static_cast<std::size_t>(texH);
    std::vector<float> src(total);
    std::vector<float> tmp(total);
    std::vector<float> dst(total);

    for (int y = 0; y < texH; ++y) {
        const uchar* row = maskImg.constScanLine(y);
        float* outRow = src.data() + static_cast<std::size_t>(y) * stride;
        for (int x = 0; x < texW; ++x) {
            outRow[x] = static_cast<float>(row[x]) * (1.0f / 255.0f);
        }
    }

    int radX = 1;
    int radY = 1;
    const std::vector<float> kerX = makeGaussianKernel(kBlurSigmaLogical * sx, radX);
    const std::vector<float> kerY = makeGaussianKernel(kBlurSigmaLogical * sy, radY);

    // Clamp-to-edge separable blur keeps non-feathered edges opaque up to the border.
    for (int y = 0; y < texH; ++y) {
        const float* inRow = src.data() + static_cast<std::size_t>(y) * stride;
        float* midRow = tmp.data() + static_cast<std::size_t>(y) * stride;
        for (int x = 0; x < texW; ++x) {
            float acc = 0.0f;
            for (int k = -radX; k <= radX; ++k) {
                acc += inRow[std::clamp(x + k, 0, texW - 1)]
                    * kerX[static_cast<std::size_t>(k + radX)];
            }
            midRow[x] = acc;
        }
    }
    for (int y = 0; y < texH; ++y) {
        float* outRow = dst.data() + static_cast<std::size_t>(y) * stride;
        for (int x = 0; x < texW; ++x) {
            float acc = 0.0f;
            for (int k = -radY; k <= radY; ++k) {
                const int cy = std::clamp(y + k, 0, texH - 1);
                acc += tmp[static_cast<std::size_t>(cy) * stride + static_cast<std::size_t>(x)]
                    * kerY[static_cast<std::size_t>(k + radY)];
            }
            outRow[x] = acc;
        }
    }

    QImage out(texW, texH, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < texH; ++y) {
        const float fy = boundaryTaper(y, texH, feathered.top, feathered.bottom);
        const float* inRow = dst.data() + static_cast<std::size_t>(y) * stride;
        auto* outRow = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < texW; ++x) {
            const float fx = boundaryTaper(x, texW, feathered.left, feathered.right);
            const int alphaByte = static_cast<int>(
                std::lround(std::clamp(inRow[x] * fx * fy, 0.0f, 1.0f) * 255.0f));
            outRow[x] = qRgba(0, 0, 0, alphaByte);
        }
    }

    return out;
}

} // namespace lerp::shell

#pragma once

#include <QString>
#include <QStringList>
#include <QStringView>

#include <algorithm>
#include <optional>

namespace lerp::shell {

// Case-insensitive O(N) fuzzy subsequence scorer; returns < 0 on no match.
[[nodiscard]] int fuzzyScore(QStringView query, QStringView target) noexcept;

// Recursive-descent math evaluator (+, -, *, /, %, ^, parens, pi/e, trig/log/abs/sqrt/round).
// Returns std::nullopt on syntax/domain errors, plain text, or bare numbers.
[[nodiscard]] std::optional<double> evaluateMath(QStringView expr) noexcept;

// Formats a finite math result without "-0" or trailing fractional zeros.
[[nodiscard]] QString formatMathResult(double value);

// Expands, validates, and deduplicates Spotlight file search directories (falls back to home).
[[nodiscard]] QStringList normalizeSearchLocations(const QStringList& configured,
                                                   const QString& homePath = {});

// Canonical default Spotlight provider order matching defaults.json.
[[nodiscard]] const QStringList& defaultSpotlightProviderOrder();

// Normalizes providerOrder (lowercases, resolves aliases, drops unknowns/dups, appends defaults).
[[nodiscard]] QStringList normalizeProviderOrder(const QStringList& configured);

// Returns 0-based section rank of providerId in a normalized order (unknown sorts last).
[[nodiscard]] int providerOrderRank(QStringView providerId,
                                    const QStringList& normalizedOrder) noexcept;

// Stably reorders items by configured providerOrder, preserving intra-provider order.
template <typename Container, typename ProviderIdFn>
void orderByProvider(Container& items,
                     const QStringList& configuredOrder,
                     ProviderIdFn&& providerIdOf) {
    const QStringList order = normalizeProviderOrder(configuredOrder);
    std::stable_sort(items.begin(), items.end(), [&](const auto& a, const auto& b) {
        return providerOrderRank(providerIdOf(a), order)
             < providerOrderRank(providerIdOf(b), order);
    });
}

} // namespace lerp::shell

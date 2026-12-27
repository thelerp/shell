#include "overlays/SpotlightSearch.hpp"

#include "platform/ShellSystemUtils.hpp"

#include <QDir>
#include <QFileInfo>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace lerp::shell {

namespace {

[[nodiscard]] inline bool isSeparator(QChar ch) noexcept {
    return ch.isSpace() || ch == u'-' || ch == u'_' || ch == u'.' || ch == u'/' || ch == u':';
}

[[nodiscard]] inline bool isWordBoundary(QStringView target, qsizetype idx) noexcept {
    if (idx <= 0) return true;
    const QChar prev = target[idx - 1];
    const QChar cur = target[idx];
    if (isSeparator(prev) && !isSeparator(cur)) return true;
    return !prev.isUpper() && cur.isUpper();
}

[[nodiscard]] bool equalsInsensitive(QStringView a, QStringView b) noexcept {
    if (a.size() != b.size()) return false;
    for (qsizetype i = 0; i < a.size(); ++i) {
        if (a[i].toLower() != b[i].toLower()) return false;
    }
    return true;
}

[[nodiscard]] bool startsWithInsensitive(QStringView target, QStringView prefix) noexcept {
    if (prefix.size() > target.size()) return false;
    for (qsizetype i = 0; i < prefix.size(); ++i) {
        if (target[i].toLower() != prefix[i].toLower()) return false;
    }
    return true;
}

[[nodiscard]] qsizetype findInsensitive(QStringView hay, QStringView needle, qsizetype from) noexcept {
    const qsizetype nLen = needle.size();
    const qsizetype hLen = hay.size();
    if (nLen <= 0 || from < 0 || from + nLen > hLen) return -1;
    const QChar first = needle[0].toLower();
    const qsizetype limit = hLen - nLen;
    for (qsizetype i = from; i <= limit; ++i) {
        if (hay[i].toLower() != first) continue;
        bool ok = true;
        for (qsizetype j = 1; j < nLen; ++j) {
            if (hay[i + j].toLower() != needle[j].toLower()) {
                ok = false;
                break;
            }
        }
        if (ok) return i;
    }
    return -1;
}

[[nodiscard]] int matchAcronymScore(QStringView query, QStringView target) noexcept {
    const qsizetype qLen = query.size();
    const qsizetype tLen = target.size();
    qsizetype qi = 0;
    int skippedWords = 0;
    for (qsizetype ti = 0; ti < tLen && qi < qLen; ++ti) {
        if (!isWordBoundary(target, ti) || isSeparator(target[ti])) continue;
        if (target[ti].toLower() == query[qi].toLower()) {
            ++qi;
        } else if (qi > 0) {
            ++skippedWords;
        }
    }
    if (qi < qLen) return -1;
    const int lenDiff = static_cast<int>(std::min<qsizetype>(tLen - qLen, 400));
    return std::max(2200, 3200 - skippedWords * 40 - lenDiff);
}

class MathParser final {
public:
    explicit MathParser(QStringView src) noexcept
        : m_src(src) {}

    [[nodiscard]] std::optional<double> parse() noexcept {
        skipSpaces();
        if (atEnd()) return std::nullopt;

        const double val = parseAddSub(0);
        skipSpaces();
        if (m_error || !atEnd() || !m_hasConstruct || !std::isfinite(val)) {
            return std::nullopt;
        }
        return val;
    }

private:
    static constexpr int kMaxDepth = 64;

    [[nodiscard]] bool atEnd() const noexcept { return m_pos >= m_src.size(); }

    [[nodiscard]] QChar peek() const noexcept { return atEnd() ? QChar() : m_src[m_pos]; }

    void skipSpaces() noexcept {
        while (!atEnd() && m_src[m_pos].isSpace()) ++m_pos;
    }

    double parseAddSub(int depth) noexcept {
        if (depth > kMaxDepth) { m_error = true; return 0.0; }
        double lhs = parseMulDiv(depth + 1);
        while (!m_error) {
            skipSpaces();
            const QChar ch = peek();
            if (ch == u'+' || ch == u'-' || ch == QChar(0x2212)) {
                ++m_pos;
                m_hasConstruct = true;
                const double rhs = parseMulDiv(depth + 1);
                lhs = (ch == u'+') ? (lhs + rhs) : (lhs - rhs);
            } else {
                break;
            }
        }
        return lhs;
    }

    double parseMulDiv(int depth) noexcept {
        if (depth > kMaxDepth) { m_error = true; return 0.0; }
        double lhs = parseUnary(depth + 1);
        while (!m_error) {
            skipSpaces();
            const QChar ch = peek();
            if (ch == u'*' || ch == QChar(0x00D7) || ch == u'/' || ch == QChar(0x00F7) || ch == u'%') {
                ++m_pos;
                m_hasConstruct = true;
                const double rhs = parseUnary(depth + 1);
                if (m_error) return 0.0;
                if (ch == u'*' || ch == QChar(0x00D7)) {
                    lhs *= rhs;
                } else if (ch == u'/' || ch == QChar(0x00F7)) {
                    if (rhs == 0.0) { m_error = true; return 0.0; }
                    lhs /= rhs;
                } else {
                    if (rhs == 0.0) { m_error = true; return 0.0; }
                    lhs = std::fmod(lhs, rhs);
                }
            } else {
                break;
            }
        }
        return lhs;
    }

    double parseUnary(int depth) noexcept {
        if (depth > kMaxDepth) { m_error = true; return 0.0; }
        skipSpaces();
        const QChar ch = peek();
        if (ch == u'+' || ch == u'-' || ch == QChar(0x2212)) {
            ++m_pos;
            const double val = parseUnary(depth + 1);
            return (ch == u'+') ? val : -val;
        }
        return parsePower(depth + 1);
    }

    double parsePower(int depth) noexcept {
        if (depth > kMaxDepth) { m_error = true; return 0.0; }
        const double base = parsePrimary(depth + 1);
        if (m_error) return 0.0;
        skipSpaces();
        if (peek() == u'^') {
            ++m_pos;
            m_hasConstruct = true;
            const double exp = parseUnary(depth + 1);
            if (m_error) return 0.0;
            const double res = std::pow(base, exp);
            if (!std::isfinite(res)) { m_error = true; return 0.0; }
            return res;
        }
        return base;
    }

    double parsePrimary(int depth) noexcept {
        if (depth > kMaxDepth) { m_error = true; return 0.0; }
        skipSpaces();
        if (atEnd()) { m_error = true; return 0.0; }

        const QChar ch = peek();
        if (ch == u'(') {
            ++m_pos;
            const double val = parseAddSub(depth + 1);
            skipSpaces();
            if (peek() != u')') { m_error = true; return 0.0; }
            ++m_pos;
            return val;
        }
        if (ch.isDigit() || ch == u'.') {
            return parseNumber();
        }
        if (ch.isLetter()) {
            return parseIdentifier(depth + 1);
        }
        m_error = true;
        return 0.0;
    }

    double parseNumber() noexcept {
        const qsizetype start = m_pos;
        bool hasDigits = false;
        while (!atEnd() && m_src[m_pos].isDigit()) {
            hasDigits = true;
            ++m_pos;
        }
        if (!atEnd() && m_src[m_pos] == u'.') {
            ++m_pos;
            while (!atEnd() && m_src[m_pos].isDigit()) {
                hasDigits = true;
                ++m_pos;
            }
        }
        if (!hasDigits) { m_error = true; return 0.0; }

        if (!atEnd() && (m_src[m_pos] == u'e' || m_src[m_pos] == u'E')) {
            const qsizetype saved = m_pos;
            ++m_pos;
            if (!atEnd() && (m_src[m_pos] == u'+' || m_src[m_pos] == u'-')) ++m_pos;
            bool expDigits = false;
            while (!atEnd() && m_src[m_pos].isDigit()) {
                expDigits = true;
                ++m_pos;
            }
            if (!expDigits) m_pos = saved;
        }

        bool ok = false;
        const double val = m_src.mid(start, m_pos - start).toDouble(&ok);
        if (!ok || !std::isfinite(val)) { m_error = true; return 0.0; }
        return val;
    }

    double parseIdentifier(int depth) noexcept {
        const qsizetype start = m_pos;
        while (!atEnd() && m_src[m_pos].isLetter()) ++m_pos;
        const QStringView ident = m_src.mid(start, m_pos - start);

        if (equalsInsensitive(ident, u"pi")) {
            m_hasConstruct = true;
            return std::numbers::pi;
        }
        if (equalsInsensitive(ident, u"e")) {
            return std::numbers::e;
        }

        skipSpaces();
        if (peek() != u'(') { m_error = true; return 0.0; }
        ++m_pos;
        const double arg = parseAddSub(depth + 1);
        skipSpaces();
        if (m_error || peek() != u')') { m_error = true; return 0.0; }
        ++m_pos;
        m_hasConstruct = true;

        double res = 0.0;
        if (equalsInsensitive(ident, u"sqrt")) {
            if (arg < 0.0) { m_error = true; return 0.0; }
            res = std::sqrt(arg);
        } else if (equalsInsensitive(ident, u"sin")) {
            res = std::sin(arg);
        } else if (equalsInsensitive(ident, u"cos")) {
            res = std::cos(arg);
        } else if (equalsInsensitive(ident, u"tan")) {
            res = std::tan(arg);
        } else if (equalsInsensitive(ident, u"abs")) {
            res = std::abs(arg);
        } else if (equalsInsensitive(ident, u"log")) {
            if (arg <= 0.0) { m_error = true; return 0.0; }
            res = std::log10(arg);
        } else if (equalsInsensitive(ident, u"ln")) {
            if (arg <= 0.0) { m_error = true; return 0.0; }
            res = std::log(arg);
        } else if (equalsInsensitive(ident, u"floor")) {
            res = std::floor(arg);
        } else if (equalsInsensitive(ident, u"ceil")) {
            res = std::ceil(arg);
        } else if (equalsInsensitive(ident, u"round")) {
            res = std::round(arg);
        } else {
            m_error = true;
            return 0.0;
        }

        if (!std::isfinite(res)) { m_error = true; return 0.0; }
        return res;
    }

    QStringView m_src;
    qsizetype m_pos = 0;
    bool m_hasConstruct = false;
    bool m_error = false;
};

} // namespace

int fuzzyScore(QStringView query, QStringView target) noexcept {
    query = query.trimmed();
    if (query.isEmpty()) return 0;
    if (target.isEmpty() || query.size() > target.size()) return -1;

    if (equalsInsensitive(query, target)) return 10000;

    const int lenDiff = static_cast<int>(std::min<qsizetype>(target.size() - query.size(), 1500));
    if (startsWithInsensitive(target, query)) {
        return std::max(6000, 8000 - lenDiff);
    }

    qsizetype pos = findInsensitive(target, query, 0);
    if (pos >= 0) {
        qsizetype boundaryPos = -1;
        for (qsizetype p = pos; p >= 0; p = findInsensitive(target, query, p + 1)) {
            if (isWordBoundary(target, p)) {
                boundaryPos = p;
                break;
            }
        }
        if (boundaryPos >= 0) {
            return std::max(3600, 6000 - static_cast<int>(boundaryPos) * 2 - lenDiff);
        }
        return std::max(2400, 4000 - static_cast<int>(pos) * 2 - lenDiff);
    }

    if (const int acronym = matchAcronymScore(query, target); acronym > 0) {
        return acronym;
    }

    // General O(N) subsequence match with word-boundary and consecutive run bonuses.
    const qsizetype qLen = query.size();
    const qsizetype tLen = target.size();
    qsizetype qi = 0;
    qsizetype prevMatch = -1;
    int consecutive = 0;
    int score = 1000;

    for (qsizetype ti = 0; ti < tLen && qi < qLen; ++ti) {
        if (target[ti].toLower() != query[qi].toLower()) continue;

        if (ti == 0) {
            score += 120;
        } else if (isWordBoundary(target, ti)) {
            score += 100;
        }

        if (prevMatch >= 0) {
            if (ti == prevMatch + 1) {
                ++consecutive;
                score += 80 + consecutive * 15;
            } else {
                consecutive = 0;
                score -= static_cast<int>(std::min<qsizetype>(ti - prevMatch - 1, 60)) * 2;
            }
        } else {
            score -= static_cast<int>(std::min<qsizetype>(ti, 120));
        }

        prevMatch = ti;
        ++qi;
    }

    if (qi < qLen) return -1;
    return std::max(1, score - lenDiff / 2);
}

std::optional<double> evaluateMath(QStringView expr) noexcept {
    MathParser parser(expr);
    return parser.parse();
}

QString formatMathResult(double value) {
    if (!std::isfinite(value)) return {};
    if (value == 0.0) value = 0.0; // Eliminate -0.0

    const double rounded = std::round(value);
    if (std::abs(value) < 1e12 && std::abs(value - rounded) < 1e-9) {
        const qint64 iv = static_cast<qint64>(std::llround(rounded));
        return QString::number(iv == 0 ? 0 : iv);
    }

    QString out = QString::number(value, 'g', 10);
    if (out == QLatin1String("-0")) return QStringLiteral("0");
    return out;
}

namespace {

[[nodiscard]] QStringView canonicalizeKnownProvider(QStringView raw) noexcept {
    const QStringView trimmed = raw.trimmed();
    if (equalsInsensitive(trimmed, u"apps")) return u"apps";
    if (equalsInsensitive(trimmed, u"files")) return u"files";
    if (equalsInsensitive(trimmed, u"windows")) return u"windows";
    if (equalsInsensitive(trimmed, u"calc") || equalsInsensitive(trimmed, u"calculator")) {
        return u"calc";
    }
    if (equalsInsensitive(trimmed, u"actions")) return u"actions";
    if (equalsInsensitive(trimmed, u"web")) return u"web";
    return {};
}

} // namespace

QStringList normalizeSearchLocations(const QStringList& configured, const QString& homePath) {
    const QString rawHome = homePath.trimmed().isEmpty() ? QDir::homePath() : homePath.trimmed();
    const QString cleanHome = QDir::cleanPath(rawHome);

    auto resolveExistingDir = [](const QString& candidate) -> QString {
        if (candidate.isEmpty() || candidate.contains(u'\0') || candidate.startsWith(u'-')) {
            return {};
        }
        if (!QDir::isAbsolutePath(candidate)) {
            return {};
        }
        const QString cleaned = QDir::cleanPath(candidate);
        if (cleaned.isEmpty() || cleaned.startsWith(u'-')) {
            return {};
        }
        const QFileInfo fi(cleaned);
        if (!fi.exists() || !fi.isDir()) {
            return {};
        }
        const QString canonical = fi.canonicalFilePath();
        const QString resolved = canonical.isEmpty()
            ? QDir::cleanPath(fi.absoluteFilePath())
            : canonical;
        if (resolved.isEmpty() || resolved.startsWith(u'-')) {
            return {};
        }
        return resolved;
    };

    const bool hasConfiguredEntry = std::any_of(
        configured.cbegin(), configured.cend(),
        [](const QString& entry) { return !entry.trimmed().isEmpty(); });
    if (!hasConfiguredEntry) {
        const QString resolvedHome = resolveExistingDir(cleanHome);
        if (resolvedHome.isEmpty()) return {};
        return {resolvedHome};
    }

    QStringList out;
    out.reserve(configured.size());
    QSet<QString> seen;
    seen.reserve(configured.size());

    for (const QString& raw : configured) {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty() || trimmed.contains(u'\0') || trimmed.startsWith(u'-')) {
            continue;
        }
        const QString entry = sys::expandHomePath(trimmed, cleanHome);
        const QString resolved = resolveExistingDir(entry);
        if (!resolved.isEmpty() && !seen.contains(resolved)) {
            seen.insert(resolved);
            out.push_back(resolved);
        }
    }

    return out;
}

const QStringList& defaultSpotlightProviderOrder() {
    static const QStringList kDefault = {
        QStringLiteral("apps"),
        QStringLiteral("files"),
        QStringLiteral("windows"),
        QStringLiteral("calc"),
        QStringLiteral("actions"),
        QStringLiteral("web"),
    };
    return kDefault;
}

QStringList normalizeProviderOrder(const QStringList& configured) {
    const QStringList& defaults = defaultSpotlightProviderOrder();
    QStringList out;
    out.reserve(defaults.size());

    for (const QString& raw : configured) {
        const QStringView canon = canonicalizeKnownProvider(raw);
        if (canon.isEmpty()) continue;
        const QString key = canon.toString();
        if (!out.contains(key)) {
            out.push_back(key);
        }
    }
    for (const QString& def : defaults) {
        if (!out.contains(def)) {
            out.push_back(def);
        }
    }
    return out;
}

int providerOrderRank(QStringView providerId, const QStringList& normalizedOrder) noexcept {
    const QStringView canon = canonicalizeKnownProvider(providerId);
    if (canon.isEmpty()) return static_cast<int>(normalizedOrder.size());
    for (qsizetype i = 0; i < normalizedOrder.size(); ++i) {
        if (QStringView(normalizedOrder[i]) == canon) {
            return static_cast<int>(i);
        }
    }
    return static_cast<int>(normalizedOrder.size());
}

} // namespace lerp::shell

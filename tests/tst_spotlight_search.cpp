#include "overlays/SpotlightSearch.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

using namespace lerp::shell;

class TestSpotlightSearch final : public QObject {
    Q_OBJECT

private slots:
    void fuzzyExactPrefixAcronymSubsequenceAndNonMatch();
    void fuzzyCaseInsensitiveAndEdgeCases();
    void mathBasicPrecedenceAndParentheses();
    void mathUnaryPowersFunctionsAndConstants();
    void mathRejectsInvalidDivisionByZeroWordsAndBareNumbers();
    void mathFormatting();
    void searchLocationsFallbackExpansionDeduplicationAndValidation();
    void providerOrderNormalizationAndSectionReordering();
};

void TestSpotlightSearch::fuzzyExactPrefixAcronymSubsequenceAndNonMatch() {
    const int exact = fuzzyScore(u"firefox", u"Firefox");
    const int prefix = fuzzyScore(u"fire", u"Firefox");
    const int wordSubstr = fuzzyScore(u"fox", u"Red Fox");
    const int midSubstr = fuzzyScore(u"fox", u"Firefox");
    const int acronym = fuzzyScore(u"mc", u"Mission Control");
    const int subseq = fuzzyScore(u"ffx", u"Firefox");
    const int noMatch = fuzzyScore(u"zzz", u"Firefox");

    QVERIFY(exact > 0);
    QVERIFY(prefix > 0);
    QVERIFY(wordSubstr > 0);
    QVERIFY(midSubstr > 0);
    QVERIFY(acronym > 0);
    QVERIFY(subseq > 0);
    QVERIFY(noMatch < 0);

    // Ranking order: exact > prefix > word-boundary substring > mid-word substring > acronym > subsequence
    QVERIFY(exact > prefix);
    QVERIFY(prefix > wordSubstr);
    QVERIFY(wordSubstr > midSubstr);
    QVERIFY(midSubstr > acronym);
    QVERIFY(acronym > subseq);

    // Shorter prefix match beats longer prefix match
    QVERIFY(fuzzyScore(u"code", u"Code") > fuzzyScore(u"code", u"Code - OSS"));
    QVERIFY(fuzzyScore(u"set", u"Settings") > fuzzyScore(u"set", u"System Settings Panel"));

    // CamelCase / multi-word acronym
    QVERIFY(fuzzyScore(u"vsc", u"Visual Studio Code") > 0);
    QVERIFY(fuzzyScore(u"cc", u"Control Center") > fuzzyScore(u"cc", u"Calculator"));
}

void TestSpotlightSearch::fuzzyCaseInsensitiveAndEdgeCases() {
    QCOMPARE(fuzzyScore(u"FIRE", u"firefox"), fuzzyScore(u"fire", u"Firefox"));
    QCOMPARE(fuzzyScore(u"MiSsIoN", u"mission control"), fuzzyScore(u"mission", u"Mission Control"));

    // Empty query matches neutrally; non-empty query on empty target fails
    QCOMPARE(fuzzyScore(u"", u"Firefox"), 0);
    QCOMPARE(fuzzyScore(u"   ", u"Firefox"), 0);
    QVERIFY(fuzzyScore(u"a", u"") < 0);
    QVERIFY(fuzzyScore(u"longerquery", u"short") < 0);
}

void TestSpotlightSearch::mathBasicPrecedenceAndParentheses() {
    auto r1 = evaluateMath(u"2+2");
    QVERIFY(r1.has_value());
    QCOMPARE(*r1, 4.0);

    auto r2 = evaluateMath(u"2+3*4");
    QVERIFY(r2.has_value());
    QCOMPARE(*r2, 14.0);

    auto r3 = evaluateMath(u"(2+3)*4");
    QVERIFY(r3.has_value());
    QCOMPARE(*r3, 20.0);

    auto r4 = evaluateMath(u"10 / 4 + 0.5");
    QVERIFY(r4.has_value());
    QCOMPARE(*r4, 3.0);

    auto r5 = evaluateMath(u"17 % 5");
    QVERIFY(r5.has_value());
    QCOMPARE(*r5, 2.0);
}

void TestSpotlightSearch::mathUnaryPowersFunctionsAndConstants() {
    auto u1 = evaluateMath(u"-5+2");
    QVERIFY(u1.has_value());
    QCOMPARE(*u1, -3.0);

    auto p1 = evaluateMath(u"2^10");
    QVERIFY(p1.has_value());
    QCOMPARE(*p1, 1024.0);

    // Right-associative exponentiation: 2^(3^2) = 512
    auto p2 = evaluateMath(u"2^3^2");
    QVERIFY(p2.has_value());
    QCOMPARE(*p2, 512.0);

    auto p3 = evaluateMath(u"2^-3");
    QVERIFY(p3.has_value());
    QVERIFY(std::abs(*p3 - 0.125) < 1e-12);

    auto f1 = evaluateMath(u"sqrt(81)");
    QVERIFY(f1.has_value());
    QCOMPARE(*f1, 9.0);

    auto f2 = evaluateMath(u"sin(0)");
    QVERIFY(f2.has_value());
    QVERIFY(std::abs(*f2) < 1e-12);

    auto f3 = evaluateMath(u"cos(0) + tan(0)");
    QVERIFY(f3.has_value());
    QVERIFY(std::abs(*f3 - 1.0) < 1e-12);

    auto f4 = evaluateMath(u"abs(-7.5) + floor(2.9) + ceil(2.1) + round(2.6)");
    QVERIFY(f4.has_value());
    QVERIFY(std::abs(*f4 - 15.5) < 1e-12);

    auto f5 = evaluateMath(u"log(100) + ln(e)");
    QVERIFY(f5.has_value());
    QVERIFY(std::abs(*f5 - 3.0) < 1e-12);

    auto c1 = evaluateMath(u"pi");
    QVERIFY(c1.has_value());
    QVERIFY(std::abs(*c1 - std::numbers::pi) < 1e-12);

    auto c2 = evaluateMath(u"2 * pi");
    QVERIFY(c2.has_value());
    QVERIFY(std::abs(*c2 - 2.0 * std::numbers::pi) < 1e-12);
}

void TestSpotlightSearch::mathRejectsInvalidDivisionByZeroWordsAndBareNumbers() {
    QVERIFY(!evaluateMath(u"1/0").has_value());
    QVERIFY(!evaluateMath(u"10 % 0").has_value());
    QVERIFY(!evaluateMath(u"sqrt(-4)").has_value());
    QVERIFY(!evaluateMath(u"log(0)").has_value());
    QVERIFY(!evaluateMath(u"ln(-1)").has_value());
    QVERIFY(!evaluateMath(u"firefox").has_value());
    QVERIFY(!evaluateMath(u"42").has_value());
    QVERIFY(!evaluateMath(u"3.14").has_value());
    QVERIFY(!evaluateMath(u"").has_value());
    QVERIFY(!evaluateMath(u"   ").has_value());
    QVERIFY(!evaluateMath(u"2+").has_value());
    QVERIFY(!evaluateMath(u"(2+3").has_value());
    QVERIFY(!evaluateMath(u"2+3)").has_value());
    QVERIFY(!evaluateMath(u"unknown(4)").has_value());
}

void TestSpotlightSearch::mathFormatting() {
    QCOMPARE(formatMathResult(42.0), QStringLiteral("42"));
    QCOMPARE(formatMathResult(-0.0), QStringLiteral("0"));
    QCOMPARE(formatMathResult(3.14159), QStringLiteral("3.14159"));
    QCOMPARE(formatMathResult(0.1 + 0.2), QStringLiteral("0.3"));
    QCOMPARE(formatMathResult(2.500000), QStringLiteral("2.5"));
    QCOMPARE(formatMathResult(1024.0), QStringLiteral("1024"));
    QCOMPARE(formatMathResult(std::numeric_limits<double>::quiet_NaN()), QString());
}

void TestSpotlightSearch::searchLocationsFallbackExpansionDeduplicationAndValidation() {
    QTemporaryDir tempHome;
    QVERIFY(tempHome.isValid());
    const QString homePath = QFileInfo(tempHome.path()).canonicalFilePath();
    QVERIFY(!homePath.isEmpty());

    QDir homeDir(homePath);
    QVERIFY(homeDir.mkpath(QStringLiteral("Documents")));
    QVERIFY(homeDir.mkpath(QStringLiteral("Projects/Lerp")));

    const QString docsPath = QFileInfo(homeDir.filePath(QStringLiteral("Documents"))).canonicalFilePath();
    const QString projPath = QFileInfo(homeDir.filePath(QStringLiteral("Projects/Lerp"))).canonicalFilePath();

    // Regular file (must be filtered out because it is not a directory)
    const QString regularFile = homeDir.filePath(QStringLiteral("notes.txt"));
    {
        QFile f(regularFile);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("hello");
    }

    // Symlink pointing to Documents (must deduplicate to canonical docsPath)
    const QString docsLink = homeDir.filePath(QStringLiteral("DocsLink"));
    QVERIFY(QFile::link(docsPath, docsLink));

    // Empty / whitespace-only configured list falls back to home
    QCOMPARE(normalizeSearchLocations({}, homePath), QStringList{homePath});
    QCOMPARE(normalizeSearchLocations({QStringLiteral(""), QStringLiteral("   ")}, homePath),
             QStringList{homePath});

    // Tilde expansion, canonical deduplication, and filtering of nonexistent/file/flag/relative entries
    const QStringList raw = {
        QStringLiteral("  ~/Documents/  "),
        QStringLiteral("~/DocsLink"),
        docsPath,
        QStringLiteral("/nonexistent/spotlight/location/xyz"),
        regularFile,
        QStringLiteral("-rf"),
        QStringLiteral("--hidden"),
        QStringLiteral("relative/path"),
        QStringLiteral("~/Projects/Lerp"),
        QStringLiteral("~"),
    };
    const QStringList expected = {docsPath, projPath, homePath};
    QCOMPARE(normalizeSearchLocations(raw, homePath), expected);

    // Explicit non-empty list containing only invalid/nonexistent entries filters cleanly to empty
    QVERIFY(normalizeSearchLocations({QStringLiteral("/definitely/missing/dir"),
                                      QStringLiteral("-exec"),
                                      regularFile},
                                     homePath)
                .isEmpty());
}

void TestSpotlightSearch::providerOrderNormalizationAndSectionReordering() {
    // Empty input yields canonical default order
    const QStringList def = defaultSpotlightProviderOrder();
    QCOMPARE(def, (QStringList{
                      QStringLiteral("apps"),
                      QStringLiteral("files"),
                      QStringLiteral("windows"),
                      QStringLiteral("calc"),
                      QStringLiteral("actions"),
                      QStringLiteral("web"),
                  }));
    QCOMPARE(normalizeProviderOrder({}), def);

    // Custom order: files before apps, alias "calculator" -> "calc", duplicates & unknown dropped,
    // missing known providers appended in default order
    const QStringList custom = normalizeProviderOrder({
        QStringLiteral("  FILES "),
        QStringLiteral("apps"),
        QStringLiteral("bogus_provider"),
        QStringLiteral("Calculator"),
        QStringLiteral("files"),
    });
    QCOMPARE(custom, (QStringList{
                         QStringLiteral("files"),
                         QStringLiteral("apps"),
                         QStringLiteral("calc"),
                         QStringLiteral("windows"),
                         QStringLiteral("actions"),
                         QStringLiteral("web"),
                     }));

    // Actions first preserves unspecified providers in default order
    const QStringList actionsFirst = normalizeProviderOrder({QStringLiteral("actions")});
    QCOMPARE(actionsFirst, (QStringList{
                               QStringLiteral("actions"),
                               QStringLiteral("apps"),
                               QStringLiteral("files"),
                               QStringLiteral("windows"),
                               QStringLiteral("calc"),
                               QStringLiteral("web"),
                           }));

    // Pure section/item reordering helper preserves intra-provider order and puts unknown last
    struct MockResult {
        QString provider;
        QString label;
    };
    std::vector<MockResult> results = {
        {QStringLiteral("apps"), QStringLiteral("Firefox")},
        {QStringLiteral("apps"), QStringLiteral("FilesApp")},
        {QStringLiteral("files"), QStringLiteral("report.pdf")},
        {QStringLiteral("files"), QStringLiteral("notes.md")},
        {QStringLiteral("actions"), QStringLiteral("Lock")},
        {QStringLiteral("calc"), QStringLiteral("= 4")},
        {QStringLiteral("plugin"), QStringLiteral("PluginHit")},
    };

    orderByProvider(
        results,
        QStringList{QStringLiteral("files"), QStringLiteral("actions")},
        [](const MockResult& r) { return QStringView(r.provider); });

    QStringList orderedLabels;
    for (const MockResult& r : results) orderedLabels.push_back(r.label);
    QCOMPARE(orderedLabels, (QStringList{
                                QStringLiteral("report.pdf"),
                                QStringLiteral("notes.md"),
                                QStringLiteral("Lock"),
                                QStringLiteral("Firefox"),
                                QStringLiteral("FilesApp"),
                                QStringLiteral("= 4"),
                                QStringLiteral("PluginHit"),
                            }));
}

QTEST_MAIN(TestSpotlightSearch)
#include "tst_spotlight_search.moc"

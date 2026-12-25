#include "platform/DesktopPolicyService.hpp"
#include "platform/HyprClient.hpp"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTime>
#include <QTimeZone>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace lerp::shell;

namespace {

bool writeTextFile(const QString& path, const QByteArray& content) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return f.write(content) == content.size();
}

bool setFileMtimeUtc(const QString& path, const QDateTime& mtimeUtc) {
    const qint64 secs = mtimeUtc.toSecsSinceEpoch();
    struct timespec times[2]{};
    times[0].tv_sec = static_cast<time_t>(secs);
    times[0].tv_nsec = 0;
    times[1].tv_sec = static_cast<time_t>(secs);
    times[1].tv_nsec = 0;
    const QByteArray encoded = QFile::encodeName(path);
    return ::utimensat(AT_FDCWD, encoded.constData(), times, AT_SYMLINK_NOFOLLOW) == 0;
}

} // namespace

class TestDesktopPolicy : public QObject {
    Q_OBJECT

private slots:
    void nightWindowSchedule();
    void nightSchedulerTransitionsPreserveOverride();
    void pruneRecentXbelBookmarks();
    void pruneOldTrashEntriesAndSymlinks();
    void pruneOldFilesInDirAndSymlinks();
    void perWindowLayoutTrackerBehavior();
    void resolveLayoutIndexAndHyprSignals();
};

void TestDesktopPolicy::nightWindowSchedule() {
    // Manual schedule is never active.
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(0, QStringLiteral("manual"), 21, 7, 1));
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(22 * 60, QStringLiteral("manual"), 21, 7, 180));

    // Custom non-wrapping window: 09:00 -> 17:00
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(8 * 60 + 59, QStringLiteral("custom"), 9, 17, 100));
    QVERIFY(DesktopPolicyService::isInsideNightWindow(9 * 60, QStringLiteral("custom"), 9, 17, 100));
    QVERIFY(DesktopPolicyService::isInsideNightWindow(16 * 60 + 59, QStringLiteral("custom"), 9, 17, 100));
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(17 * 60, QStringLiteral("custom"), 9, 17, 100));

    // Custom midnight-wrapping window: 21:00 -> 07:00
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(20 * 60 + 59, QStringLiteral("custom"), 21, 7, 100));
    QVERIFY(DesktopPolicyService::isInsideNightWindow(21 * 60, QStringLiteral("custom"), 21, 7, 100));
    QVERIFY(DesktopPolicyService::isInsideNightWindow(23 * 60 + 59, QStringLiteral("custom"), 21, 7, 100));
    QVERIFY(DesktopPolicyService::isInsideNightWindow(0, QStringLiteral("custom"), 21, 7, 100));
    QVERIFY(DesktopPolicyService::isInsideNightWindow(6 * 60 + 59, QStringLiteral("custom"), 21, 7, 100));
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(7 * 60, QStringLiteral("custom"), 21, 7, 100));
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(12 * 60, QStringLiteral("custom"), 21, 7, 100));

    // Custom equal start == end -> false
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(21 * 60, QStringLiteral("custom"), 21, 21, 100));
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(3 * 60, QStringLiteral("custom"), 21, 21, 100));

    // Sunset schedule: summer solstice (day 172) vs winter solstice (day 355)
    // Summer (~20:30 -> 05:30): 19:00 and 06:00 are daytime; 21:00 and 04:00 are night.
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(19 * 60, QStringLiteral("sunset"), 0, 0, 172));
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(6 * 60, QStringLiteral("sunset"), 0, 0, 172));
    QVERIFY(DesktopPolicyService::isInsideNightWindow(21 * 60, QStringLiteral("sunset"), 0, 0, 172));
    QVERIFY(DesktopPolicyService::isInsideNightWindow(4 * 60, QStringLiteral("sunset"), 0, 0, 172));

    // Winter (~17:30 -> 07:30): 19:00 and 06:00 are night; 12:00 is daytime.
    QVERIFY(DesktopPolicyService::isInsideNightWindow(19 * 60, QStringLiteral("sunset"), 0, 0, 355));
    QVERIFY(DesktopPolicyService::isInsideNightWindow(6 * 60, QStringLiteral("sunset"), 0, 0, 355));
    QVERIFY(!DesktopPolicyService::isInsideNightWindow(12 * 60, QStringLiteral("sunset"), 0, 0, 355));
}

void TestDesktopPolicy::nightSchedulerTransitionsPreserveOverride() {
    DesktopPolicyService svc(nullptr);
    QList<bool> appliedStates;
    svc.setNightLightCallback([&appliedStates](bool on) { appliedStates.push_back(on); });

    // Disabled by default -> no timers.
    svc.start();
    QVERIFY(!svc.isNightTimerActive());
    QVERIFY(!svc.isHousekeepingScheduled());
    QVERIFY(appliedStates.isEmpty());

    DesktopPolicyConfig cfg;
    cfg.nightSchedule = QStringLiteral("custom");
    cfg.nightStartHour = 21;
    cfg.nightEndHour = 7;
    svc.setConfig(cfg);
    QVERIFY(svc.isNightTimerActive());

    appliedStates.clear();
    // Force known initial state at 12:00 (daytime) -> transition to 22:00 (night) -> stay at 23:00 (no repeat) -> 08:00 (daytime).
    svc.stop();
    svc.setConfig(cfg);
    svc.evaluateNightLightAt(QDateTime(QDate(2026, 6, 1), QTime(12, 0)));
    QCOMPARE(appliedStates.size(), 1);
    QCOMPARE(appliedStates.last(), false);

    // Same window -> must NOT re-trigger callback (preserves manual user overrides).
    svc.evaluateNightLightAt(QDateTime(QDate(2026, 6, 1), QTime(15, 0)));
    QCOMPARE(appliedStates.size(), 1);

    // Cross into night window -> triggers once.
    svc.evaluateNightLightAt(QDateTime(QDate(2026, 6, 1), QTime(21, 30)));
    QCOMPARE(appliedStates.size(), 2);
    QCOMPARE(appliedStates.last(), true);

    // Stay in night window -> no re-trigger.
    svc.evaluateNightLightAt(QDateTime(QDate(2026, 6, 2), QTime(2, 0)));
    QCOMPARE(appliedStates.size(), 2);

    // Cross into daytime -> triggers once.
    svc.evaluateNightLightAt(QDateTime(QDate(2026, 6, 2), QTime(7, 5)));
    QCOMPARE(appliedStates.size(), 3);
    QCOMPARE(appliedStates.last(), false);
}

void TestDesktopPolicy::pruneRecentXbelBookmarks() {
    const QByteArray sampleXml = R"(<?xml version="1.0" encoding="UTF-8"?>
<xbel version="1.0"
      xmlns:bookmark="http://www.freedesktop.org/standards/desktop-bookmarks"
      xmlns:mime="http://www.freedesktop.org/standards/shared-mime-info">
  <bookmark href="file:///home/user/old.txt" added="2025-01-01T10:00:00Z" modified="2025-01-02T10:00:00Z" visited="2025-01-03T10:00:00Z">
    <info>
      <metadata owner="http://freedesktop.org">
        <mime:mime-type type="text/plain"/>
      </metadata>
    </info>
  </bookmark>
  <bookmark href="file:///home/user/recent.txt" added="2026-05-01T10:00:00Z" modified="2026-05-10T10:00:00Z" visited="2026-05-11T10:00:00Z">
    <info>
      <metadata owner="http://freedesktop.org">
        <mime:mime-type type="text/markdown"/>
      </metadata>
    </info>
  </bookmark>
  <bookmark href="file:///home/user/revisited.txt" added="2024-01-01T10:00:00Z" modified="2024-01-02T10:00:00Z" visited="2026-05-12T08:00:00Z">
    <info>
      <metadata owner="http://freedesktop.org">
        <mime:mime-type type="text/plain"/>
      </metadata>
    </info>
  </bookmark>
</xbel>
)";

    const QDateTime cutoff(QDate(2026, 5, 1), QTime(0, 0), QTimeZone::utc());
    const QByteArray pruned = DesktopPolicyService::pruneRecentXbel(sampleXml, cutoff, false);

    QVERIFY(!pruned.contains("old.txt"));
    QVERIFY(pruned.contains("recent.txt"));
    QVERIFY(pruned.contains("revisited.txt"));
    QVERIFY(pruned.contains("<xbel"));
    QVERIFY(pruned.contains("mime:mime-type"));

    const QByteArray cleared = DesktopPolicyService::pruneRecentXbel(sampleXml, cutoff, true);
    QVERIFY(!cleared.contains("<bookmark "));
    QVERIFY(!cleared.contains("recent.txt"));
    QVERIFY(cleared.contains("<xbel"));

    // When nothing is dropped, original XML is returned byte-for-byte.
    const QDateTime oldCutoff(QDate(2020, 1, 1), QTime(0, 0), QTimeZone::utc());
    QCOMPARE(DesktopPolicyService::pruneRecentXbel(sampleXml, oldCutoff, false), sampleXml);

    // Invalid XML is returned untouched.
    const QByteArray broken = "<xbel><bookmark href=\"x\">";
    QCOMPARE(DesktopPolicyService::pruneRecentXbel(broken, cutoff, false), broken);
}

void TestDesktopPolicy::pruneOldTrashEntriesAndSymlinks() {
    QTemporaryDir trashRoot;
    QTemporaryDir outsideDir;
    QVERIFY(trashRoot.isValid());
    QVERIFY(outsideDir.isValid());

    const QString infoDir = trashRoot.filePath(QStringLiteral("info"));
    const QString filesDir = trashRoot.filePath(QStringLiteral("files"));
    QVERIFY(QDir().mkpath(infoDir));
    QVERIFY(QDir().mkpath(filesDir));

    // 1. Expired regular file
    const QString oldFile = filesDir + QStringLiteral("/expired.txt");
    const QString oldInfo = infoDir + QStringLiteral("/expired.txt.trashinfo");
    QVERIFY(writeTextFile(oldFile, "old"));
    QVERIFY(writeTextFile(oldInfo, "[Trash Info]\nPath=/tmp/expired.txt\nDeletionDate=2025-01-10T12:00:00Z\n"));

    // 2. Expired directory
    const QString oldSubDir = filesDir + QStringLiteral("/expired_dir");
    QVERIFY(QDir().mkpath(oldSubDir));
    QVERIFY(writeTextFile(oldSubDir + QStringLiteral("/nested.txt"), "nested"));
    const QString oldDirInfo = infoDir + QStringLiteral("/expired_dir.trashinfo");
    QVERIFY(writeTextFile(oldDirInfo, "[Trash Info]\nPath=/tmp/expired_dir\nDeletionDate=2025-01-10T12:00:00Z\n"));

    // 3. Fresh regular file
    const QString freshFile = filesDir + QStringLiteral("/fresh.txt");
    const QString freshInfo = infoDir + QStringLiteral("/fresh.txt.trashinfo");
    QVERIFY(writeTextFile(freshFile, "fresh"));
    QVERIFY(writeTextFile(freshInfo, "[Trash Info]\nPath=/tmp/fresh.txt\nDeletionDate=2026-05-10T12:00:00Z\n"));

    // 4. Fallback to mtime when DeletionDate is absent
    const QString mtimeOldFile = filesDir + QStringLiteral("/fallback.txt");
    const QString mtimeOldInfo = infoDir + QStringLiteral("/fallback.txt.trashinfo");
    QVERIFY(writeTextFile(mtimeOldFile, "fallback"));
    QVERIFY(setFileMtimeUtc(mtimeOldFile, QDateTime(QDate(2025, 2, 1), QTime(0, 0), QTimeZone::utc())));
    QVERIFY(writeTextFile(mtimeOldInfo, "[Trash Info]\nPath=/tmp/fallback.txt\n"));

    // 5. Symlink pointing outside trashDir -> must remain untouched (both symlink & external target).
    const QString externalSecret = outsideDir.filePath(QStringLiteral("secret.txt"));
    QVERIFY(writeTextFile(externalSecret, "keep-me"));
    const QString symFile = filesDir + QStringLiteral("/escape_link");
    const QString symInfo = infoDir + QStringLiteral("/escape_link.trashinfo");
    QCOMPARE(::symlink(QFile::encodeName(externalSecret).constData(),
                       QFile::encodeName(symFile).constData()),
             0);
    QVERIFY(writeTextFile(symInfo, "[Trash Info]\nPath=/tmp/escape_link\nDeletionDate=2020-01-01T00:00:00Z\n"));

    const QDateTime cutoff(QDate(2026, 5, 1), QTime(0, 0), QTimeZone::utc());
    const int removed = DesktopPolicyService::pruneOldTrashEntries(trashRoot.path(), cutoff);
    QCOMPARE(removed, 3);

    QVERIFY(!QFile::exists(oldFile));
    QVERIFY(!QFile::exists(oldInfo));
    QVERIFY(!QDir(oldSubDir).exists());
    QVERIFY(!QFile::exists(oldDirInfo));
    QVERIFY(!QFile::exists(mtimeOldFile));
    QVERIFY(!QFile::exists(mtimeOldInfo));

    QVERIFY(QFile::exists(freshFile));
    QVERIFY(QFile::exists(freshInfo));

    struct stat symSt{};
    QCOMPARE(::lstat(QFile::encodeName(symFile).constData(), &symSt), 0);
    QVERIFY(S_ISLNK(symSt.st_mode));
    QVERIFY(QFile::exists(symInfo));
    QVERIFY(QFile::exists(externalSecret));
}

void TestDesktopPolicy::pruneOldFilesInDirAndSymlinks() {
    QTemporaryDir cacheDir;
    QTemporaryDir outsideDir;
    QVERIFY(cacheDir.isValid());
    QVERIFY(outsideDir.isValid());

    const QDateTime oldTs(QDate(2025, 1, 1), QTime(0, 0), QTimeZone::utc());
    const QDateTime freshTs(QDate(2026, 5, 15), QTime(0, 0), QTimeZone::utc());
    const QDateTime cutoff(QDate(2026, 5, 1), QTime(0, 0), QTimeZone::utc());

    const QString oldTop = cacheDir.filePath(QStringLiteral("old.png"));
    const QString freshTop = cacheDir.filePath(QStringLiteral("fresh.png"));
    const QString subDir = cacheDir.filePath(QStringLiteral("normal"));
    QVERIFY(QDir().mkpath(subDir));
    const QString oldNested = subDir + QStringLiteral("/thumb.png");

    QVERIFY(writeTextFile(oldTop, "old"));
    QVERIFY(writeTextFile(freshTop, "fresh"));
    QVERIFY(writeTextFile(oldNested, "nested-old"));
    QVERIFY(setFileMtimeUtc(oldTop, oldTs));
    QVERIFY(setFileMtimeUtc(freshTop, freshTs));
    QVERIFY(setFileMtimeUtc(oldNested, oldTs));

    // Symlink to an old external file must be skipped untouched.
    const QString externalOld = outsideDir.filePath(QStringLiteral("external_old.txt"));
    QVERIFY(writeTextFile(externalOld, "dont-delete"));
    QVERIFY(setFileMtimeUtc(externalOld, oldTs));
    const QString symPath = cacheDir.filePath(QStringLiteral("link_old.txt"));
    QCOMPARE(::symlink(QFile::encodeName(externalOld).constData(),
                       QFile::encodeName(symPath).constData()),
             0);

    const int removed = DesktopPolicyService::pruneOldFilesInDir(cacheDir.path(), cutoff);
    QCOMPARE(removed, 2);

    QVERIFY(!QFile::exists(oldTop));
    QVERIFY(!QFile::exists(oldNested));
    QVERIFY(QFile::exists(freshTop));

    struct stat symSt{};
    QCOMPARE(::lstat(QFile::encodeName(symPath).constData(), &symSt), 0);
    QVERIFY(S_ISLNK(symSt.st_mode));
    QVERIFY(QFile::exists(externalOld));
}

void TestDesktopPolicy::perWindowLayoutTrackerBehavior() {
    PerWindowLayoutTracker tracker;
    QCOMPARE(tracker.currentLayout(), 0);

    // Focus window A (unseen -> inherits layout 0, no switch required).
    QCOMPARE(tracker.onWindowFocused(QStringLiteral("0x100")), std::nullopt);
    // User switches layout in window A to 1.
    tracker.recordWindowLayout(QStringLiteral("0x100"), 1);
    QCOMPARE(tracker.savedLayout(QStringLiteral("0x100")), std::optional<int>(1));

    // Focus window B (unseen -> inherits current layout 1), then user switches B to 0.
    QCOMPARE(tracker.onWindowFocused(QStringLiteral("0x200")), std::nullopt);
    tracker.recordWindowLayout(QStringLiteral("0x200"), 0);

    // Focus back to window A -> must restore saved layout 1.
    QCOMPARE(tracker.onWindowFocused(QStringLiteral("0x100")), std::optional<int>(1));
    // Re-focusing A while already on 1 -> no switch.
    QCOMPARE(tracker.onWindowFocused(QStringLiteral("0x100")), std::nullopt);
    // Focus back to window B -> must restore saved layout 0.
    QCOMPARE(tracker.onWindowFocused(QStringLiteral("0x200")), std::optional<int>(0));

    // Closing window A removes its saved layout.
    tracker.onWindowClosed(QStringLiteral("0x100"));
    QCOMPARE(tracker.savedLayout(QStringLiteral("0x100")), std::nullopt);
    QCOMPARE(tracker.onWindowFocused(QStringLiteral("0x100")), std::nullopt);

    // Bounded max 256 entries via LRU eviction.
    for (int i = 0; i < 300; ++i) {
        tracker.recordWindowLayout(QStringLiteral("0x%1").arg(i + 1000, 0, 16), i % 3);
    }
    QCOMPARE(tracker.size(), PerWindowLayoutTracker::kMaxTrackedWindows);
}

void TestDesktopPolicy::resolveLayoutIndexAndHyprSignals() {
    const QStringList layouts{QStringLiteral("us"), QStringLiteral("de"), QStringLiteral("fr")};
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("us"), layouts), 0);
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("DE"), layouts), 1);
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("English (US)"), layouts), 0);
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("German"), layouts), 1);
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("French (AZERTY)"), layouts), 2);
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("Unknown"), layouts), -1);

    // Longest prefix wins ("br" -> "Portuguese (Brazil)" over "pt" -> "Portuguese",
    // "latam" -> "Spanish (Latin American)" over "es" -> "Spanish").
    const QStringList ptBr{QStringLiteral("pt"), QStringLiteral("br")};
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("Portuguese (Brazil)"), ptBr), 1);
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("Portuguese"), ptBr), 0);

    const QStringList esLatam{QStringLiteral("es"), QStringLiteral("latam")};
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("Spanish (Latin American)"), esLatam), 1);
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("Spanish"), esLatam), 0);

    // Duplicate base codes / ambiguous ties return -1 so j/devices resolves exact index.
    const QStringList dupDe{QStringLiteral("de"), QStringLiteral("de")};
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("German"), dupDe), -1);
    QCOMPARE(DesktopPolicyService::resolveLayoutIndex(QStringLiteral("de"), dupDe), -1);

    HyprClient hypr;
    QSignalSpy addrSpy(&hypr, &HyprClient::activeWindowAddressChanged);
    QSignalSpy closedSpy(&hypr, &HyprClient::windowClosed);
    QSignalSpy layoutSpy(&hypr, &HyprClient::activeLayoutChanged);

    const QJsonArray clients = QJsonDocument::fromJson(R"([
        {
            "address": "0xabc", "class": "kitty", "initialClass": "kitty", "title": "term",
            "pid": 100, "workspace": { "id": 1, "name": "1" }, "monitor": 0,
            "at": [120, 80], "size": [900, 600], "floating": false, "fullscreen": 0
        }
    ])").array();
    hypr.hydrateFromJson({}, {}, clients);

    hypr.parseEventLine("activewindowv2>>abc");
    QCOMPARE(addrSpy.count(), 1);
    QCOMPARE(addrSpy.at(0).at(0).toString(), QStringLiteral("0xabc"));
    QCOMPARE(hypr.queryActiveWindowRect(), QRect(120, 80, 900, 600));

    // Switching to an uncached window address must clear stale geometry instead of reusing 0xabc's rect.
    hypr.parseEventLine("activewindowv2>>def");
    QCOMPARE(addrSpy.count(), 2);
    QCOMPARE(addrSpy.at(1).at(0).toString(), QStringLiteral("0xdef"));
    QCOMPARE(hypr.queryActiveWindowRect(), QRect());

    hypr.parseEventLine("activewindowv2>>abc");
    QCOMPARE(hypr.queryActiveWindowRect(), QRect(120, 80, 900, 600));

    hypr.parseEventLine("activelayout>>at-translated-set-2-keyboard,German");
    QCOMPARE(layoutSpy.count(), 1);
    QCOMPARE(layoutSpy.at(0).at(0).toString(), QStringLiteral("at-translated-set-2-keyboard"));
    QCOMPARE(layoutSpy.at(0).at(1).toString(), QStringLiteral("German"));

    hypr.parseEventLine("closewindow>>abc");
    QCOMPARE(closedSpy.count(), 1);
    QCOMPARE(closedSpy.at(0).at(0).toString(), QStringLiteral("0xabc"));
    QCOMPARE(hypr.queryActiveWindowRect(), QRect());
}

QTEST_MAIN(TestDesktopPolicy)
#include "tst_desktop_policy.moc"

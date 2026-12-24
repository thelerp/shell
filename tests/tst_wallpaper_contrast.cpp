#include "platform/WallpaperContrast.hpp"

#include <QColor>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace lerp::shell::contrast;

class TestWallpaperContrast : public QObject {
    Q_OBJECT

private slots:
    void apcaPickToneMatchesPerceptualCrossover() {
        QCOMPARE(pickTone(Tone::Unknown, 0.20, 0.05, /*darkMode=*/false), Tone::DarkBackdrop);
        QCOMPARE(pickTone(Tone::Unknown, 0.88, 0.04, /*darkMode=*/true), Tone::LightBackdrop);
        QCOMPARE(pickTone(Tone::Unknown, 0.516, 0.191, /*darkMode=*/false), Tone::DarkBackdrop);
        QCOMPARE(prefersDarkForeground(Tone::DarkBackdrop, false, /*darkMode=*/false), false);
    }

    void hysteresisAndTieBreaker() {
        QCOMPARE(pickTone(Tone::Unknown, 0.64, 0.0, /*darkMode=*/true), Tone::DarkBackdrop);
        QCOMPARE(pickTone(Tone::Unknown, 0.64, 0.0, /*darkMode=*/false), Tone::LightBackdrop);

        QCOMPARE(pickTone(Tone::LightBackdrop, 0.61, 0.0, /*darkMode=*/true), Tone::LightBackdrop);
        QCOMPARE(pickTone(Tone::DarkBackdrop, 0.67, 0.0, /*darkMode=*/false), Tone::DarkBackdrop);

        QCOMPARE(pickTone(Tone::LightBackdrop, 0.30, 0.02, /*darkMode=*/false), Tone::DarkBackdrop);
        QCOMPARE(pickTone(Tone::DarkBackdrop, 0.90, 0.02, /*darkMode=*/true), Tone::LightBackdrop);
    }

    void fallbackIgnoresSampledTone() {
        QCOMPARE(prefersDarkForeground(Tone::DarkBackdrop, true, /*darkMode=*/false), true);
        QCOMPARE(prefersDarkForeground(Tone::Unknown, false, /*darkMode=*/true), false);
    }

    void samplesAllFourEdgesAndArbitraryRegions() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // 400x400 image painted with distinct edge bands:
        // Top = white, Bottom = black, Left = white, Right = black, Center = dark gray.
        QImage img(400, 400, QImage::Format_RGB888);
        img.fill(QColor(40, 40, 40));
        for (int y = 0; y < 400; ++y) {
            for (int x = 0; x < 400; ++x) {
                if (x < 40) img.setPixelColor(x, y, Qt::white);
                else if (x >= 360) img.setPixelColor(x, y, Qt::black);
                if (y < 40) img.setPixelColor(x, y, Qt::white);
                else if (y >= 360) img.setPixelColor(x, y, Qt::black);
            }
        }
        const QString path = dir.filePath(QStringLiteral("quad_edges.png"));
        QVERIFY(img.save(path));

        const QSize scr(1000, 1000);
        const RegionSample top = sampleWallpaperRegion(path, scr, edgeStripRect(Edge::Top, scr, 40));
        const RegionSample bottom = sampleWallpaperRegion(path, scr, edgeStripRect(Edge::Bottom, scr, 40));
        const RegionSample left = sampleWallpaperRegion(path, scr, edgeStripRect(Edge::Left, scr, 40));
        const RegionSample right = sampleWallpaperRegion(path, scr, edgeStripRect(Edge::Right, scr, 40));
        const RegionSample center = sampleWallpaperRegion(path, scr, screenRectNormalized(QRectF(300, 300, 400, 400), scr));

        QVERIFY(top.valid && top.luma > 0.90);
        QVERIFY(bottom.valid && bottom.luma < 0.10);
        QVERIFY(left.valid && left.luma > 0.75);
        QVERIFY(right.valid && right.luma < 0.25);
        QVERIFY(center.valid && center.luma < 0.25);

        QCOMPARE(pickTone(Tone::Unknown, top.luma, top.spread, true), Tone::LightBackdrop);
        QCOMPARE(pickTone(Tone::Unknown, bottom.luma, bottom.spread, false), Tone::DarkBackdrop);
        QCOMPARE(pickTone(Tone::Unknown, left.luma, left.spread, true), Tone::LightBackdrop);
        QCOMPARE(pickTone(Tone::Unknown, right.luma, right.spread, false), Tone::DarkBackdrop);
    }

    void aspectFillCropsTallWallpaperBeforeSampling() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // 400x300 (4:3) wallpaper on a 16:9 screen (2560x1440):
        // Center aspect-fill keeps y in [37, 262].
        QImage img(400, 300, QImage::Format_RGB888);
        img.fill(QColor(90, 62, 44));
        for (int y = 0; y < 36; ++y) {
            for (int x = 0; x < 400; ++x) img.setPixelColor(x, y, Qt::white);
        }
        for (int y = 264; y < 300; ++y) {
            for (int x = 0; x < 400; ++x) img.setPixelColor(x, y, Qt::white);
        }
        const QString path = dir.filePath(QStringLiteral("aspect_fill.png"));
        QVERIFY(img.save(path));

        const RegionSample sample = sampleWallpaperRegion(
            path, QSize(2560, 1440), edgeStripRect(Edge::Top, QSize(2560, 1440), 28));
        QVERIFY(sample.valid);
        QVERIFY2(sample.luma < 0.35, qPrintable(QStringLiteral("unexpected luma %1").arg(sample.luma)));
        QCOMPARE(pickTone(Tone::Unknown, sample.luma, sample.spread, /*darkMode=*/false), Tone::DarkBackdrop);
    }

    void glassModeBlendingRespectsSurfaceLuma() {
        const RegionSample darkWall{true, 0.15, 0.05};
        const RegionSample overLightGlass = blendWithSurface(darkWall, 0.95, 158.0 / 255.0);
        QVERIFY(overLightGlass.valid && overLightGlass.luma > 0.64);
        QCOMPARE(pickTone(Tone::Unknown, overLightGlass.luma, overLightGlass.spread, false), Tone::LightBackdrop);

        const RegionSample brightWall{true, 0.85, 0.05};
        const RegionSample overDarkGlass = blendWithSurface(brightWall, 0.08, 138.0 / 255.0);
        QVERIFY(overDarkGlass.valid);
        QCOMPARE(pickTone(Tone::Unknown, overDarkGlass.luma, overDarkGlass.spread, true), Tone::DarkBackdrop);
    }

    void parseAwwwCacheExtractsImagePath() {
        QByteArray blob;
        blob.append('\0');
        blob.append("crop:center");
        blob.append('\0');
        blob.append("Lanczos3");
        blob.append('\0');
        blob.append("/var/wallpapers/sample-light.png");
        QCOMPARE(parseAwwwCachePath(blob), QStringLiteral("/var/wallpapers/sample-light.png"));
        QCOMPARE(parseAwwwCachePath(QByteArray("no-leading-slash")), QString());
        QCOMPARE(parseAwwwCachePath(QByteArray("\0/var/../etc/passwd", 18)), QString());
        QCOMPARE(parseAwwwCachePath(QByteArray("\0/var/wall\npaper.png", 20)), QString());
    }
};

QTEST_MAIN(TestWallpaperContrast)
#include "tst_wallpaper_contrast.moc"

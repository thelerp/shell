#include "ui/ShellMotion.hpp"

#include <QtTest>

using namespace lerp::shell;

class TstShellMotion final : public QObject {
    Q_OBJECT

private slots:
    void easingAndSpringBounds() {
        QCOMPARE(motion::clamp01(-0.5), 0.0);
        QCOMPARE(motion::clamp01(1.5), 1.0);
        QCOMPARE(motion::outExpo(0.0), 0.0);
        QCOMPARE(motion::outExpo(1.0), 1.0);
        QVERIFY(motion::outExpo(0.5) > 0.9);
        QCOMPARE(motion::outCubic(0.0), 0.0);
        QCOMPARE(motion::outCubic(1.0), 1.0);
        QCOMPARE(motion::dampedSpring(0.0), 0.0);
        QCOMPARE(motion::dampedSpring(1.0), 1.0);
        QVERIFY(motion::dampedSpring(0.35, 0.7, 16.0) > 0.5);
    }

    void smoothScalarConverges() {
        motion::SmoothScalar s{0.0, 100.0, 20.0, 0.05};
        int steps = 0;
        while (s.step(0.016, false) && steps < 100) {
            ++steps;
        }
        QVERIFY(steps > 3 && steps < 60);
        QCOMPARE(s.value, 100.0);

        s.target = 0.0;
        QVERIFY(!s.step(0.016, true));
        QCOMPARE(s.value, 0.0);
    }

    void bounceTrackLifecycle() {
        motion::BounceTrack b;
        QVERIFY(!b.isActive());
        b.start(1000, 3, 400, 16.0);
        QVERIFY(b.isActive());
        const qreal peak1 = b.sample(1192);
        QVERIFY(peak1 > 12.0 && peak1 <= 16.0);
        const qreal peak2 = b.sample(1592);
        QVERIFY(peak2 > 6.0 && peak2 < peak1);
        const qreal done = b.sample(2300);
        QCOMPARE(done, 0.0);
        QVERIFY(!b.isActive());
    }

    void overlayTransitionReduceMotion() {
        OverlayTransition tr;
        qreal last = -1.0;
        bool closed = false;
        tr.onStep = [&](qreal t, bool) { last = t; };
        tr.onCloseFinished = [&]() { closed = true; };

        tr.open(true);
        QCOMPARE(last, 1.0);
        QCOMPARE(tr.value(), 1.0);
        QVERIFY(!tr.isClosing());

        tr.close(true);
        QCOMPARE(last, 0.0);
        QVERIFY(closed);
    }
};

QTEST_MAIN(TstShellMotion)
#include "tst_shell_motion.moc"

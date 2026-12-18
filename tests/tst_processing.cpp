// SPDX-FileCopyrightText: 2026 Lukas Dobler
// SPDX-License-Identifier: LGPL-3.0-or-later
#include "auc/Processing.h"

#include <QTest>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <utility>

using namespace auc;
using namespace auc::proc;

namespace {
bool near(double a, double b, double tol = 1e-9) { return std::abs(a - b) <= tol; }

Dataset ramp(int scans, int points)
{
    Dataset d;
    for (int j = 0; j < points; ++j) d.radius.push_back(6.0 + 0.01 * j);
    for (int i = 0; i < scans; ++i) {
        Scan s;
        for (int j = 0; j < points; ++j) s.values.push_back(float(i + 0.1 * j));
        d.scans.push_back(s);
    }
    return d;
}
}  // namespace

class TestProcessing : public QObject {
    Q_OBJECT
private slots:
    void threshold()
    {
        const std::vector<double> x{1.0, 2.0, 4.0, 8.0};
        QVERIFY(near(thresholdIndex(x, 0.5), 0.0));  // below range
        QVERIFY(near(thresholdIndex(x, 1.0), 0.0));
        QVERIFY(near(thresholdIndex(x, 3.0), 1.5));
        QVERIFY(near(thresholdIndex(x, 4.0), 2.0));  // value ≤ x[i+1] picks the left pair
        QVERIFY(near(thresholdIndex(x, 9.0), 3.0));  // above range
        // LabVIEW "To Long Integer" rounds half to even.
        QCOMPARE(nearestIndex(x, 3.0), std::size_t(2));  // 1.5 → 2
        QCOMPARE(nearestIndex(std::vector<double>{0, 1, 2, 3}, 2.5), std::size_t(2));  // 2.5 → 2
    }

    void absorbanceFormula()
    {
        const std::vector<float> sample{1000.f, 100.f, 50.f, 5000.f};
        const std::vector<float> ref{10000.f, 10000.f, 10000.f, 50.f};
        std::vector<float> a(4);
        absorbance(sample, ref, a);
        QVERIFY(near(a[0], 1.0, 1e-6));  // −log10(0.1)
        QVERIFY(near(a[1], 3.0));        // I = 100 is not > 100 → invalid
        QVERIFY(near(a[2], 3.0));
        QVERIFY(near(a[3], 3.0));        // reference too low
    }

    void absorbanceWithReference()
    {
        Dataset sample, ref;
        for (int j = 0; j < 3; ++j) sample.radius.push_back(6.0 + 0.01 * j);
        ref.radius = sample.radius;
        for (int i = 0; i < 3; ++i) {
            Scan s, r;
            s.values = {1000.f, 1000.f, 1000.f};
            r.values = {float(10000 * (i + 1)), 10000.f, 1000.f};
            sample.scans.push_back(s);
            if (i < 2) ref.scans.push_back(r);  // reference has one scan less
        }
        Dataset a = sample;
        QVERIFY(absorbanceScanByScan(a, ref).empty());
        QCOMPARE(a.scanCount(), std::size_t(2));
        QCOMPARE(a.type, DataType::RadialAbsorbance);
        QVERIFY(near(a.scans[1].values[0], std::log10(20.0), 1e-6));  // paired with ref scan 1
        QVERIFY(near(a.scans[0].values[2], 0.0, 1e-6));

        Dataset m = sample;
        QVERIFY(absorbanceMeanReference(m, ref, 0, SIZE_MAX).empty());  // I0 = mean(10000, 20000)
        QCOMPARE(m.scanCount(), std::size_t(3));
        QVERIFY(near(m.scans[2].values[0], std::log10(15.0), 1e-6));

        Dataset bad = sample;
        bad.radius.push_back(6.03);
        QVERIFY(!absorbanceScanByScan(bad, ref).empty());
        QVERIFY(!absorbanceMeanReference(m, ref, 5, 9).empty());
    }

    void absorbanceWithRadialReference()
    {
        Dataset sample;
        for (int j = 0; j < 4; ++j) sample.radius.push_back(6.0 + 0.1 * j);
        for (int i = 0; i < 2; ++i) {
            Scan s;
            s.values = {float(10000 * (i + 1)), float(30000 * (i + 1)), 1000.f, 1000.f};
            sample.scans.push_back(s);
        }
        // Sample itself as reference: I0_i = mean of r ∈ [6.0, 6.15] = 20000·(i+1).
        Dataset a = sample;
        QVERIFY(absorbanceRadialReference(a, sample, 6.15, 5.95).empty());
        QCOMPARE(a.type, DataType::RadialAbsorbance);
        QVERIFY(near(a.scans[0].values[2], std::log10(20.0), 1e-6));
        QVERIFY(near(a.scans[1].values[3], std::log10(40.0), 1e-6));
        QVERIFY(near(a.scans[1].values[0], std::log10(2.0), 1e-6));

        // Separate reference on its own radius grid, one scan → result truncated.
        Dataset ref;
        ref.radius = {5.9, 6.25, 6.4};
        Scan r;
        r.values = {1.f, 5000.f, 1.f};
        ref.scans.push_back(r);
        Dataset b = sample;
        QVERIFY(absorbanceRadialReference(b, ref, 6.2, 6.3).empty());
        QCOMPARE(b.scanCount(), std::size_t(1));
        QVERIFY(near(b.scans[0].values[2], std::log10(5.0), 1e-6));

        Dataset c = sample;
        QVERIFY(!absorbanceRadialReference(c, sample, 7.0, 7.5).empty());  // empty region
    }

    void meanOfSelectedScans()
    {
        const Dataset d = ramp(4, 3);
        const auto all = meanScan(d);
        QVERIFY(near(all[0], 1.5, 1e-6));
        const std::vector<std::size_t> sel{1, 3};
        QVERIFY(near(meanScan(d, sel)[2], 2.0 + 0.2, 1e-6));
    }

    void darkCurrent()
    {
        std::vector<float> v{10.f, 20.f};
        const std::vector<float> dark{1.f, 2.f};
        applyDarkCurrent(v, dark, true);
        QVERIFY(near(v[1], 18.0));
        applyDarkCurrent(v, dark, false);
        QVERIFY(near(v[1], 20.0));
    }

    void offset()
    {
        Dataset d = ramp(2, 11);
        subtractOffsetAt(d, 6.05);  // index 5
        QVERIFY(near(d.scans[0].values[5], 0.0, 1e-6));
        QVERIFY(near(d.scans[1].values[0], -0.5, 1e-6));

        Dataset e = ramp(1, 11);
        subtractBaselineRegion(e, 6.0, 6.02);  // mean of points 0..2 = 0.1
        QVERIFY(near(e.scans[0].values[1], 0.0, 1e-6));
    }

    void medianMatchesNiSemantics()
    {
        // left rank 2, right rank 0; outside elements count as zero.
        const std::vector<float> x{5.f, 1.f, 9.f, 3.f};
        const auto y = medianFilter(x, 2, 0);
        const std::vector<float> expect{0.f, 1.f, 5.f, 3.f};
        for (std::size_t i = 0; i < x.size(); ++i) QCOMPARE(y[i], expect[i]);
        // Even window: mean of the middle pair.
        const auto z = medianFilter(std::vector<float>{4.f, 8.f}, 1, 0);
        QCOMPARE(z[1], 6.f);
        // A single spike is removed.
        const auto w = medianFilter(std::vector<float>{1, 1, 1, 50, 1, 1}, 2, 0);
        QCOMPARE(w[3], 1.f);
    }

    void medianThreePointMatchesSort()
    {
        // The three-point fast path agrees with a sorted window for both rank splits.
        std::vector<float> x(200);
        unsigned seed = 7;
        for (float& v : x) v = float((seed = seed * 1103515245u + 12345u) >> 16 & 0xff) - 100.f;
        for (const auto& [left, right] : {std::pair{2, 0}, std::pair{1, 1}, std::pair{0, 2}}) {
            const auto y = medianFilter(x, left, right);
            for (int i = 0; i < int(x.size()); ++i) {
                std::vector<float> w;
                for (int k = i - left; k <= i + right; ++k) w.push_back(k >= 0 && k < int(x.size()) ? x[std::size_t(k)] : 0.f);
                std::sort(w.begin(), w.end());
                QCOMPARE(y[std::size_t(i)], w[1]);
            }
        }
    }

    void selection()
    {
        const auto idx = selectScans(10, 2, 100, 3);
        const std::vector<std::size_t> expect{2, 5, 8};
        QVERIFY(idx == expect);
        QVERIFY(selectScans(0, 0, 5).empty());
    }

    void acceleration()
    {
        const std::vector<double> v{40000.0, 40000.0};
        const auto e = estimateAcceleration(v);
        QVERIFY(near(e.meanSpeed, 40000.0));
        QVERIFY(near(e.omega2t, 32681000.0 * std::expm1(3.02), 1e-3));
        QVERIFY(near(e.time, 49.49 + 48.4 + 42.29712, 1e-9));
    }

    void omega2tIntegral()
    {
        const std::vector<double> t{0.0, 100.0};
        const std::vector<double> rpm{60000.0, 60000.0};
        const double w = 2.0 * std::numbers::pi * 1000.0;
        QVERIFY(near(integrateOmega2t(t, rpm), w * w * 100.0, 1e-3));
    }

    void wavelengthBins()
    {
        const std::vector<float> wl{250.0f, 250.4f, 250.6f, 251.2f, 252.0f};
        const auto b = binWavelengths(wl);
        const std::vector<std::size_t> start{0, 2, 4}, count{2, 2, 1};
        QVERIFY(b.start == start);
        QVERIFY(b.count == count);
        QVERIFY(near(b.wavelength[0], 250.2, 1e-4));

        // Two points, three wavelengths → bins {0,1},{2}
        const std::vector<float> rows{1, 2, 3, 4, 10, 20};
        const auto bins = binWavelengths(std::vector<float>{300.0f, 300.2f, 301.0f});
        const auto avg = averageOverBins(rows, 2, bins);
        QCOMPARE(avg.size(), std::size_t(4));
        QCOMPARE(avg[0], 2.f);
        QCOMPARE(avg[1], 3.f);
        QCOMPARE(avg[3], 20.f);
    }

    void radialIntegral()
    {
        std::vector<double> r;
        std::vector<float> one, lin;
        for (int j = 0; j <= 100; ++j) {
            r.push_back(6.0 + 0.01 * j);
            one.push_back(1.f);
            lin.push_back(float(r.back()));
        }
        QVERIFY(near(integrateRadial(r, one, 6.0, 7.0), 1.0, 1e-9));
        QVERIFY(near(integrateRadial(r, one, 6.255, 6.505), 0.25, 1e-9));  // limits between points
        QVERIFY(near(integrateRadial(r, lin, 6.0, 7.0), (49.0 - 36.0) / 2.0, 1e-5));  // trapezoid exact for linear
        QVERIFY(near(integrateRadial(r, one, 6.0, 7.0, true), (49.0 - 36.0) / 2.0, 1e-9));
        QVERIFY(near(integrateRadial(r, one, 7.0, 6.0), -1.0, 1e-9));
        QVERIFY(near(integrateRadial(r, one, 8.0, 9.0), 0.0));
    }

    void reverse()
    {
        Dataset d = ramp(1, 3);
        reverseRadius(d);
        QVERIFY(near(d.radius.front(), 6.02));
        QVERIFY(near(d.scans[0].values.front(), 0.2, 1e-6));
    }

    void fringeJumpRemoval()
    {
        // Flat scans at 0, 1.02, 0.98, 3.4 fringes: jumps of +1 and +2 between consecutive scans.
        Dataset d = ramp(4, 20);
        const float level[] = {0.f, 1.02f, 0.98f, 3.4f};
        for (std::size_t i = 0; i < 4; ++i)
            for (float& v : d.scans[i].values) v = level[i];
        const std::vector<int> expected{0, 1, 1, 3};
        QVERIFY(fringeCorrection(d, 10, 0.5) == expected);
        QVERIFY(fringeCorrection(d, 10, 3.0) == std::vector<int>(4, 0));  // below the threshold

        QCOMPARE(removeFringeJumps(d, d.radius[10], {}), std::size_t(2));
        QVERIFY(near(d.scans[1].values[0], 0.02, 1e-6));  // whole scan shifted
        QVERIFY(near(d.scans[2].values[19], -0.02, 1e-6));
        QVERIFY(near(d.scans[3].values[5], 0.4, 1e-6));
    }

    void fringeCrossing()
    {
        const std::vector<double> r{6.0, 6.1, 6.2, 6.3, 6.4};
        const std::vector<float> a{0.f, 1.f, 2.f, 3.f, 4.f}, b{2.f, 2.f, 2.f, 2.f, 2.f}, c{1.f, 1.f, 1.f, 1.f, 1.f};
        QVERIFY(near(crossingRadius(r, a, b, 6.0), 6.2, 1e-9));
        QVERIFY(near(crossingRadius(r, a, std::vector<float>{0.5f, 0.5f, 0.5f, 0.5f, 0.5f}, 6.3), 6.05, 1e-6));
        QVERIFY(std::isnan(crossingRadius(r, a, b, 6.0, 6.3, 6.4)));  // outside the window
        QVERIFY(std::isnan(crossingRadius(r, b, c, 6.2)));            // parallel
    }

    void fringeAlignment()
    {
        // Ten scans through a common point at 6.6 cm (slopes 0 … 45 fringes/cm, 0.001 cm grid):
        // from one scan to the next the profile changes by 5·(r − 6.6) fringes. From scan 3 on
        // all scans are 2 fringes too high, from scan 7 on 1 fringe less.
        Dataset d;
        const int points = 1201;
        for (int j = 0; j < points; ++j) d.radius.push_back(6.0 + 0.001 * j);
        for (int i = 0; i < 10; ++i) {
            Scan s;
            for (int j = 0; j < points; ++j)
                s.values.push_back(float(5.0 * i * (d.radius[std::size_t(j)] - 6.6) + (i >= 3 ? 2 : 0) - (i >= 7 ? 1 : 0)));
            d.scans.push_back(s);
        }
        const FringeAlignment a = analyzeFringeAlignment(d, {});
        QCOMPARE(a.jumps, std::size_t(2));
        QVERIFY(near(a.centre, 6.6, 1e-3));
        // Within ±0.1 cm the scan-to-scan change stays below the threshold: same correction.
        QVERIFY(a.stableValid);
        QVERIFY(near(a.stableLo, 6.5, 2e-3));
        QVERIFY(near(a.stableHi, 6.7, 2e-3));
        QVERIFY(near(a.stableAlign, 6.6, 1e-4));
        QVERIFY(a.selfConsistentValid);
        QVERIFY(near(a.selfConsistent, 6.6, 1e-4));
        QVERIFY(near(a.suggested, a.stableAlign));

        // Aligned there, the jumps are gone and the first and last scans cross at the alignment.
        Dataset c = d;
        QCOMPARE(removeFringeJumps(c, a.suggested, {}), std::size_t(2));
        QVERIFY(near(crossingRadius(c.radius, c.scans.front().values, c.scans.back().values, 6.6), 6.6, 1e-4));
        QVERIFY(near(c.scans[5].values[1000], 25.0 * 0.4, 1e-3));
        QVERIFY(near(c.scans[9].values[1200], 45.0 * 0.6, 1e-3));

        // Aligned far from the isoconcentration point, real changes are taken for jumps.
        QVERIFY(fringeCorrection(d, 1100, 0.5) != fringeCorrection(d, 600, 0.5));
    }

    void meniscusEstimate()
    {
        // Air (a different constant per scan, jitter) up to 6.2 cm, then a solution column
        // whose signal grows with time.
        Dataset d;
        for (int j = 0; j < 200; ++j) d.radius.push_back(5.9 + 0.006 * j);
        for (int i = 0; i < 10; ++i) {
            Scan s;
            for (double r : d.radius)
                s.values.push_back(float(0.3 * i + (r < 6.2 ? 0.0 : 0.4 * i * (r - 6.1)) + 0.001 * ((int(r * 1000) % 7) - 3)));
            d.scans.push_back(std::move(s));
        }
        const double m = estimateMeniscus(d);
        QVERIFY(std::isfinite(m));
        QVERIFY2(m >= 6.19 && m <= 6.25, qPrintable(QString::number(m)));
        // No solution column: no estimate.
        for (Scan& s : d.scans)
            for (float& v : s.values) v = 1.0f;
        QVERIFY(std::isnan(estimateMeniscus(d)));
    }

    void cellBottomEstimate()
    {
        // Smooth column up to 7.1 cm, noise beyond.
        Dataset d;
        for (int j = 0; j < 300; ++j) d.radius.push_back(6.2 + 0.0035 * j);
        std::mt19937 rng(7);
        std::uniform_real_distribution<float> noise(-1.f, 1.f);
        for (int i = 0; i < 8; ++i) {
            Scan s;
            for (double r : d.radius)
                s.values.push_back(float(0.5 * i + 2.0 * (r - 6.2) + 0.002 * noise(rng) + (r > 7.1 ? 2.0 * noise(rng) : 0.0)));
            d.scans.push_back(std::move(s));
        }
        const double b = estimateCellBottom(d, 6.2);
        QVERIFY2(b >= 7.09 && b <= 7.12, qPrintable(QString::number(b)));
        // Smooth to the end: no estimate.
        for (Scan& s : d.scans)
            for (float& v : s.values) v = 1.0f;
        QVERIFY(std::isnan(estimateCellBottom(d, 6.2)));
    }

    void omega2tFit()
    {
        // 50 000 rpm from t0 = 120 s; the first scan is still accelerating (excluded).
        const double w = 50000.0 * 2.0 * std::numbers::pi / 60.0;
        std::vector<double> t{60, 300, 600, 900, 1200}, rpm{30000, 50000, 50010, 49990, 50000}, w2t;
        for (double s : t) w2t.push_back(w * w * (s - 120.0));
        w2t[0] = 1e8;
        const auto f = auc::proc::fitOmega2t(t, w2t, rpm);
        QVERIFY(f.valid);
        QCOMPARE(f.used, std::size_t(4));
        QVERIFY(std::abs(f.rpm - 50000.0) < 0.01);
        QVERIFY(std::abs(f.t0 - 120.0) < 1e-6);
        QVERIFY(f.rms < 1e-12);
        QVERIFY(!auc::proc::fitOmega2t(std::vector<double>{1.0}, std::vector<double>{1.0}, std::vector<double>{1.0}).valid);
    }

    void lineFit()
    {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        // y = 2x + 1 with ±0.1 alternating; one NaN pair skipped.
        std::vector<double> x{0, 1, 2, 3, nan, 5}, y{1.1, 2.9, 5.1, 6.9, 3.0, 11.0};
        const auto f = auc::proc::fitLine(x, y);
        QVERIFY(f.valid);
        QCOMPARE(f.n, std::size_t(5));
        QVERIFY(std::abs(f.slope - 2.0) < 0.05);
        QVERIFY(f.rms > 0.05 && f.rms < 0.15);
        QVERIFY(f.r2 > 0.99 && f.r2 < 1.0);
        QVERIFY(!auc::proc::fitLine(std::vector<double>{1.0, 1.0}, std::vector<double>{1.0, 2.0}).valid);
    }

    void meanProfilesAdditive()
    {
        // x_ij = a_i + b_j
        const std::vector<double> a{1.0, 2.0, 4.0}, b{0.0, 0.5, 1.0, 1.5};
        Dataset d;
        d.radius = {6.0, 6.1, 6.2, 6.3};
        for (double ai : a) {
            Scan s;
            for (double bj : b) s.values.push_back(float(ai + bj));
            d.scans.push_back(s);
        }
        const auto m = meanProfiles(d);
        const double ma = (1.0 + 2.0 + 4.0) / 3.0, mb = 0.75;
        QCOMPARE(m.ri.size(), std::size_t(3));
        QCOMPARE(m.ti.size(), std::size_t(4));
        for (int i = 0; i < 3; ++i) QVERIFY(near(m.ri[i], a[i] + mb));
        for (int j = 0; j < 4; ++j) QVERIFY(near(m.ti[j], ma + b[j]));
        QVERIFY(near(m.grand, ma + mb));

        Dataset r = d;
        subtractMeans(r, m, true, false);
        for (const auto& s : r.scans) {
            double sum = 0;
            for (float v : s.values) sum += v;
            QVERIFY(near(sum, 0.0, 1e-5));
        }
        Dataset t = d;
        subtractMeans(t, m, false, true);
        for (int j = 0; j < 4; ++j) {
            double sum = 0;
            for (const auto& s : t.scans) sum += s.values[j];
            QVERIFY(near(sum, 0.0, 1e-5));
        }
        Dataset both = d;
        subtractMeans(both, m, true, true);
        for (const auto& s : both.scans)
            for (float v : s.values) QVERIFY(near(v, 0.0, 1e-5));
        Dataset none = d;
        subtractMeans(none, m, false, false);
        QVERIFY(none.scans[1].values == d.scans[1].values);
    }

    void meanProfilesWindow()
    {
        const std::vector<double> a{1.0, 2.0, 4.0}, b{0.0, 0.5, 1.0, 1.5, 2.0};
        Dataset d;
        d.radius = {6.0, 6.1, 6.2, 6.3, 6.4};
        for (double ai : a) {
            Scan s;
            for (double bj : b) s.values.push_back(float(ai + bj));
            d.scans.push_back(s);
        }
        // Window over points 1..3 (given in reverse order: normalised).
        const auto m = meanProfiles(d, 6.32, 6.08);
        QVERIFY(near(m.r1, 6.08) && near(m.r2, 6.32));
        const double mb = (0.5 + 1.0 + 1.5) / 3.0, ma = (1.0 + 2.0 + 4.0) / 3.0;
        for (int i = 0; i < 3; ++i) QVERIFY(near(m.ri[i], a[i] + mb));
        QVERIFY(std::isnan(m.ti[0]) && std::isnan(m.ti[4]));
        for (int j = 1; j <= 3; ++j) QVERIFY(near(m.ti[j], ma + b[j]));
        QVERIFY(near(m.grand, ma + mb));

        Dataset both = d;
        subtractMeans(both, m, true, true);
        for (const auto& s : both.scans)
            for (int j = 1; j <= 3; ++j) QVERIFY(near(s.values[j], 0.0, 1e-5));
        // Outside the window only the per-scan window mean is removed.
        QVERIFY(near(both.scans[0].values[0], 1.0 + 0.0 - (1.0 + mb), 1e-5));

        // Unset / equal limits = whole scan, same as the default.
        const auto w = meanProfiles(d), z = meanProfiles(d, 0.0, 0.0), e = meanProfiles(d, 6.2, 6.2);
        QVERIFY(w.ri == z.ri && w.ti == z.ti && w.ri == e.ri);
        QVERIFY(near(w.grand, ma + 1.0));
        QVERIFY(w.r1 == 0.0 && w.r2 == 0.0);
    }

    void meanProfilesNaN()
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        Dataset d;
        d.radius = {6.0, 6.1, 6.2};
        Scan s0, s1, s2;
        s0.values = {1.f, nan, 3.f};
        s1.values = {nan, nan, nan};
        s2.values = {3.f, 5.f, 7.f};
        d.scans = {s0, s1, s2};
        const auto m = meanProfiles(d);
        QVERIFY(near(m.ri[0], 2.0));
        QVERIFY(std::isnan(m.ri[1]));
        QVERIFY(near(m.ri[2], 5.0));
        QVERIFY(near(m.ti[0], 2.0));
        QVERIFY(near(m.ti[1], 5.0));
        QVERIFY(near(m.ti[2], 5.0));
        QVERIFY(near(m.grand, 19.0 / 5.0));

        Dataset r = d;
        subtractMeans(r, m, true, false);
        QVERIFY(near(r.scans[0].values[0], -1.0));
        QVERIFY(std::isnan(r.scans[0].values[1]));  // NaN point stays NaN
        QVERIFY(near(r.scans[0].values[2], 1.0));
        for (float v : r.scans[1].values) QVERIFY(std::isnan(v));  // all-NaN scan stays NaN

        // Mismatched profile sizes: out-of-range terms are skipped, no crash.
        MeanProfiles bad;
        bad.ri = {1.0};
        Dataset e = d;
        subtractMeans(e, bad, true, true);
        QVERIFY(near(e.scans[0].values[0], 0.0));
        QVERIFY(near(e.scans[2].values[0], 3.0));  // unchanged
        QVERIFY(meanProfiles(Dataset{}).ri.empty());
    }
};

QTEST_GUILESS_MAIN(TestProcessing)
#include "tst_processing.moc"

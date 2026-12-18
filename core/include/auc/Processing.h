// SPDX-FileCopyrightText: 2026 Lukas Dobler
// SPDX-License-Identifier: LGPL-3.0-or-later
#pragma once

#include "auc/Dataset.h"

#include <limits>
#include <span>
#include <vector>

/// Numerical processing of AUC scans.
///
/// Functions marked [AUC-Viewer] reproduce the behaviour of the LabVIEW AUC-Viewer 2.2.2
/// (sub-VI named in brackets), recovered from its block diagrams. Edge-case semantics
/// (rounding, out-of-range handling) follow the LabVIEW primitives used there.
namespace auc::proc {

// ---------------------------------------------------------------------------------------
// Index helpers
// ---------------------------------------------------------------------------------------

/// [AUC-Viewer, LabVIEW "Threshold 1D Array"] Fractional index at which ascending `x`
/// reaches `value`: the first pair x[i] < value ≤ x[i+1] gives i + (value−x[i])/(x[i+1]−x[i]).
/// Returns 0 if value ≤ x[0] and n−1 if no pair is found. Requires a non-empty array.
double thresholdIndex(std::span<const double> x, double value);

/// thresholdIndex rounded like LabVIEW "To Long Integer" (round half to even).
std::size_t nearestIndex(std::span<const double> x, double value);

// ---------------------------------------------------------------------------------------
// Intensity → absorbance
// ---------------------------------------------------------------------------------------

struct AbsorbanceParams {
    float minCounts = 100.f;   ///< below this in sample or reference, the point is invalid
    float invalidValue = 3.f;  ///< absorbance assigned to invalid points
};

/// [AUC-Viewer: sub_process_spectra] A = −log10(I / I0) where I > minCounts and
/// I0 > minCounts, otherwise `invalidValue`. `out` must have the size of `sample`.
void absorbance(std::span<const float> sample, std::span<const float> reference, std::span<float> out,
                const AbsorbanceParams& p = {});

/// [AUC-Viewer: cal reference array] Point-wise mean of the selected scans' values.
/// `scanIndices` empty → all scans.
std::vector<float> meanScan(const Dataset& d, std::span<const std::size_t> scanIndices = {});

/// Converts an intensity dataset into absorbance against a reference intensity profile
/// (e.g. meanScan of the reference channel or of reference scans).
Dataset toAbsorbance(const Dataset& intensity, std::span<const float> reference, const AbsorbanceParams& p = {});

/// [AUC-Viewer: cal abs, "reference channel"] Sample scan i against reference scan i. The
/// result has min(sample, reference) scans. Returns an empty string on success, else why
/// the two datasets cannot be paired (radius grids differ).
std::string absorbanceScanByScan(Dataset& sample, const Dataset& reference, const AbsorbanceParams& p = {});

/// [AUC-Viewer: cal abs with "reference scans"] Every sample scan against the mean of
/// reference scans [first, last] (inclusive, clamped; last = SIZE_MAX for all).
std::string absorbanceMeanReference(Dataset& sample, const Dataset& reference, std::size_t first, std::size_t last,
                                    const AbsorbanceParams& p = {});

/// Mean of `values` over the points whose radius lies in [r1, r2] (either order). NaN if
/// the window contains no point.
double windowMean(std::span<const float> values, std::span<const double> radius, double r1, double r2);

/// Scalar reference per scan: sample scan i against I0_i, the mean of reference scan i over
/// r ∈ [r1, r2] on the reference's own radius grid (the sample itself may be passed as
/// reference, e.g. for an air/solvent region). The result has min(sample, reference) scans.
/// Returns an empty string on success, else why no reference could be formed.
std::string absorbanceRadialReference(Dataset& sample, const Dataset& reference, double r1, double r2,
                                      const AbsorbanceParams& p = {});

// ---------------------------------------------------------------------------------------
// Corrections
// ---------------------------------------------------------------------------------------

/// [AUC-Viewer: dark current subtract] Subtracts (subtract=true) or adds back
/// (subtract=false) a dark-current value per point.
void applyDarkCurrent(std::span<float> values, std::span<const float> dark, bool subtract);

/// [AUC-Viewer: cal offset] Shifts every scan so its value at radius `r` becomes zero.
/// The reference point is the radius index nearest to `r` (LabVIEW rounding).
void subtractOffsetAt(Dataset& d, double r);

/// Shifts every scan by the mean of its values in [r1, r2] (baseline region). Not in the
/// LabVIEW program; more robust against noise than a single-point offset.
void subtractBaselineRegion(Dataset& d, double r1, double r2);

/// [AUC-Viewer: Dont Show Spikes → NI "Median Filter"] y_i = median(x_{i−left} … x_{i+right});
/// elements outside the array count as 0 (NI semantics). AUC-Viewer uses left=2, right=0.
std::vector<float> medianFilter(std::span<const float> x, int leftRank, int rightRank);

/// Spike removal as configured in AUC-Viewer (median, left rank 2, right rank 0), in place.
void removeSpikes(Dataset& d);

/// Reverses the radius axis and values of every scan (AUC-Viewer "Reverse Scans").
void reverseRadius(Dataset& d);

// ---------------------------------------------------------------------------------------
// Interference: fringe jumps
// ---------------------------------------------------------------------------------------
//
// Integrated DGE-AUC workflow (S. Xu et al., AUC 2026): after the air–air jitter correction
// (subtractBaselineRegion over the air–air region) the solution column of a Rayleigh scan can
// still be off by whole fringes against the previous scan: the fringe count is lost across the
// steep meniscus. At an alignment radius, where the profile changes slowly from scan to scan,
// a change |ΔF| > threshold between consecutive scans is taken as a jump of n = round(ΔF)
// fringes and the whole scan (and all later ones) is shifted back by n. The alignment is chosen
// inside a stable interval (route A) or self-consistently (route B), see
// analyzeFringeAlignment().

struct FringeJumpParams {
    double threshold = 0.5;   ///< fringes; a larger change between consecutive scans is a jump
    /// Solution column (meniscus … cell bottom) in which alignments are tried and scans
    /// crossed; r2 ≤ r1 = whole scan.
    double r1 = 0.0, r2 = 0.0;
};

/// Integer correction of every scan when aligned at radius point k: c[0] = 0,
/// c[i] = c[i−1] + n_i, where n_i = round(ΔF_i) (at least ±1) if the change
/// ΔF_i = F_i(k) − F_{i−1}(k) exceeds the threshold, else 0. F is the mean over the points
/// k−2 … k+2. Scan i corrected is F_i − c[i].
std::vector<int> fringeCorrection(const Dataset& d, std::size_t k, double threshold);

/// Shifts every scan by its fringeCorrection() at the radius point nearest to `rAlign`.
/// Returns the number of jumps removed.
std::size_t removeFringeJumps(Dataset& d, double rAlign, const FringeJumpParams& p);

/// Radius at which a − b changes sign (linear interpolation) closest to `near`, within the
/// window [r1, r2] (r2 ≤ r1 = whole range). NaN if the curves do not cross there.
double crossingRadius(std::span<const double> radius, std::span<const float> a, std::span<const float> b,
                      double near, double r1 = 0.0, double r2 = 0.0);

struct FringeAlignment {
    /// Route A: centre estimated from the first/last-scan intersections, and around it the
    /// widest radial interval [stableLo, stableHi] in which every alignment gives the same
    /// integer correction of all scans. Valid if the corrected first/last scans then cross
    /// inside the interval; stableAlign is that crossing.
    bool stableValid = false;
    double centre = 0.0;
    double stableLo = 0.0, stableHi = 0.0;
    double stableAlign = 0.0;
    /// Route B: the trial alignment r* whose corrected first/last-scan crossing T(r*) lies
    /// at r* itself (|T − r| within a few points) and stays there for the neighbouring trials.
    bool selfConsistentValid = false;
    double selfConsistent = 0.0;
    /// Route A if valid, else route B, else the centre; 0 if no crossing was found at all.
    double suggested = 0.0;
    std::size_t jumps = 0;    ///< jumps found when aligned at `suggested`
};

/// Alignment suggestions for removeFringeJumps() from jitter-corrected interference scans
/// (before jump removal), using the first and last scan of `d`. Needs ≥ 2 scans.
FringeAlignment analyzeFringeAlignment(const Dataset& d, const FringeJumpParams& p);

/// Estimated meniscus of interference (or absorbance) scans that start in the air above
/// it: with every scan taken relative to its mean over the first points (air: a constant
/// per scan), the scans agree up to the meniscus and spread apart in the solution column.
/// Returns the first radius at which the spread over the scans stays above
/// max(10 × the spread in the air, `minSpread`) for three points; NaN if there is none.
double estimateMeniscus(const Dataset& d, double minSpread = 0.05);

/// Estimated cell bottom: beyond it the scans turn into noise. Per point the median over the
/// scans of |second difference|; searching from halfway between `from` (e.g. the meniscus)
/// and the last point outwards, the first radius at which it stays above 8 × its median
/// over the column for three points. NaN if the scans stay smooth to the end.
double estimateCellBottom(const Dataset& d, double from);

// ---------------------------------------------------------------------------------------
// Mean profiles
// ---------------------------------------------------------------------------------------

struct MeanProfiles {
    std::vector<double> ri;  ///< per scan: mean over the radius points (RI mean)
    std::vector<double> ti;  ///< per radius point: mean over the scans (TI mean)
    double grand = std::numeric_limits<double>::quiet_NaN();  ///< mean of all finite values (in the window)
    double r1 = 0.0, r2 = 0.0;  ///< radius window used (r1 < r2); 0/0 = whole scan
};

/// RI and TI means of `d`; non-finite values are skipped, an entry without any finite value is NaN.
/// With a radius window [min(r1,r2), max(r1,r2)] (r1 == r2, e.g. 0/0, = whole scan) only the
/// points inside it count: ri_i is the mean of scan i over the window, ti_j the mean over the
/// scans for the points inside the window and NaN outside, grand the mean over the window.
/// Subtracting then removes the per-scan window mean everywhere (RI) and the TI mean only
/// inside the window.
MeanProfiles meanProfiles(const Dataset& d, double r1 = 0.0, double r2 = 0.0);

/// Subtracts the means in place: RI only x_ij - ri_i, TI only x_ij - ti_j, both
/// x_ij - ri_i - ti_j + grand (double centring: the same as removing the RI mean and then
/// the TI mean of the RI-corrected data). Entries whose mean is NaN are left unchanged by that term.
/// In the "both" case each term is applied only if finite, and grand only when both ri_i and
/// ti_j are applied (otherwise the single term is a plain mean subtraction). Terms outside
/// the range of m.ri / m.ti are skipped.
void subtractMeans(Dataset& d, const MeanProfiles& m, bool ri, bool ti);

// ---------------------------------------------------------------------------------------
// Scan selection
// ---------------------------------------------------------------------------------------

/// [AUC-Viewer: select scans / cut w2t Calculation] Indices first..last (0-based,
/// inclusive, clamped) taking every `everyNth` scan.
std::vector<std::size_t> selectScans(std::size_t scanCount, std::size_t first, std::size_t last,
                                     std::size_t everyNth = 1);

// ---------------------------------------------------------------------------------------
// Run quantities
// ---------------------------------------------------------------------------------------

struct AccelerationEstimate {
    double meanSpeed = 0.0;  ///< rpm
    double omega2t = 0.0;    ///< rad²/s accumulated during acceleration
    double time = 0.0;       ///< s
};

/// [AUC-Viewer: sub_cal_start_w2t_cal] Empirical ω²t and time accumulated while the
/// rotor accelerates to the mean of the measured speeds v̄:
///   ω²t = 3.2681·10⁷ · (exp(7.55·10⁻⁵ · v̄) − 1)
///   t   = 49.49 + 1.21·10⁻³ · v̄ + 2.64357·10⁻⁸ · v̄²
/// The constants are instrument calibration values from the LabVIEW program.
AccelerationEstimate estimateAcceleration(std::span<const double> measuredSpeeds);

/// ω²t from a speed profile by trapezoidal integration of ω(t)² (ω = 2π·rpm/60).
double integrateOmega2t(std::span<const double> seconds, std::span<const double> rpm);

/// Straight line ω²t = ω²·(t − t₀) fitted to the scans at constant speed.
struct Omega2tFit {
    bool valid = false;
    double slope = 0.0;      ///< ω², rad²/s²
    double intercept = 0.0;  ///< rad²/s
    double rpm = 0.0;        ///< effective speed √slope · 60/(2π)
    double t0 = 0.0;         ///< s, time at which ω²t would be 0 (acceleration offset)
    double rms = 0.0;        ///< rms deviation of the used scans, relative to ω²t at the last one
    std::size_t used = 0;    ///< scans in the fit
};

/// Least-squares straight line y = slope·x + intercept.
struct LineFit {
    bool valid = false;
    double slope = 0.0, intercept = 0.0;
    double r2 = 0.0;      ///< coefficient of determination (1 if y is constant and matched)
    double rms = 0.0;     ///< rms residual, units of y
    std::size_t n = 0;    ///< points used
};

/// Fits a line through the points with finite x and y (pairs with NaN are skipped).
/// Needs ≥ 2 points with distinct x.
LineFit fitLine(std::span<const double> x, std::span<const double> y);

/// Least-squares fit of ω²t against t over the scans whose speed is within 0.5 % of the
/// median speed (scans during acceleration or deceleration are left out). Needs ≥ 2 scans.
Omega2tFit fitOmega2t(std::span<const double> seconds, std::span<const double> omega2t, std::span<const double> rpm);

// ---------------------------------------------------------------------------------------
// Multi-wavelength
// ---------------------------------------------------------------------------------------

struct WavelengthBins {
    std::vector<std::size_t> start;   ///< first wavelength index of each bin
    std::vector<std::size_t> count;   ///< number of wavelengths in each bin
    std::vector<float> wavelength;    ///< mean wavelength of each bin
};

/// [AUC-Viewer: sub_average_wl, "wl schrittweite 1nm"] Groups consecutive wavelengths
/// that round to the same integer nanometre (LabVIEW unsigned conversion, half to even).
WavelengthBins binWavelengths(std::span<const float> wavelengths);

/// Averages wavelength-resolved data (rows = wavelengths, each row `pointCount` values)
/// over the bins. Returns bins.start.size() rows.
std::vector<float> averageOverBins(std::span<const float> rows, std::size_t pointCount,
                                   const WavelengthBins& bins);

// ---------------------------------------------------------------------------------------
// Radial integration
// ---------------------------------------------------------------------------------------

/// ∫ y(r) dr over [r1, r2] by the trapezoidal rule, with linear interpolation at the
/// limits. With `radialWeight`, integrates y(r)·r dr (sector-shaped cell geometry).
double integrateRadial(std::span<const double> r, std::span<const float> y, double r1, double r2,
                       bool radialWeight = false);

/// integrateRadial for every scan of a dataset.
std::vector<double> integrateScans(const Dataset& d, double r1, double r2, bool radialWeight = false);

}  // namespace auc::proc

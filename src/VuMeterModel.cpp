#include "VuMeterModel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace VuMeterModel {
namespace {

constexpr int kCurveSize = 4096;
constexpr double kMaxVolts = 32.0;
constexpr double kLevelMinDb = -60.0;
constexpr double kLevelMaxDb = 24.0;
constexpr double kLevelStepDb = 0.05;
constexpr int kLevelCount =
    static_cast<int>((kLevelMaxDb - kLevelMinDb) / kLevelStepDb) + 1;
constexpr int kQuadraturePoints = 256;
constexpr int kCurrentIterations = 48;

double solveCurrent(double volts) {
    if (!(volts > 0.0))
        return 0.0;
    double lo = 0.0;
    double hi = volts / kSeriesResistance;
    for (int i = 0; i < kCurrentIterations; ++i) {
        const double mid = 0.5 * (lo + hi);
        const double f = mid * kSeriesResistance +
                         2.0 * kCellSlopeVolts * std::log1p(mid / kSaturationCurrent) - volts;
        if (f > 0.0)
            hi = mid;
        else
            lo = mid;
    }
    return 0.5 * (lo + hi);
}

double lookupLine(const double* table, int size, double volts) {
    if (!(volts > 0.0))
        return table[0];
    const double pos = volts * (static_cast<double>(size) / kMaxVolts);
    if (pos >= static_cast<double>(size))
        return table[size];
    const int idx = static_cast<int>(pos);
    const double frac = pos - static_cast<double>(idx);
    return table[idx] + frac * (table[idx + 1] - table[idx]);
}

double meanSineCurrent(const double* normalizedTable, double peakVolts) {
    double sum = 0.0;
    for (int k = 0; k < kQuadraturePoints; ++k) {
        const double theta = (static_cast<double>(k) + 0.5) *
                             (1.57079632679489661923 / kQuadraturePoints);
        const double volts = peakVolts * std::sin(theta);
        sum += lookupLine(normalizedTable, kCurveSize, volts);
    }
    return sum / static_cast<double>(kQuadraturePoints);
}

struct Tables {
    std::array<double, kCurveSize + 1> rawCurrent{};
    std::array<double, kCurveSize + 1> normalizedCurrent{};
    std::array<double, kLevelCount> uByLevel{};
    double currentAtZeroVu = 0.0;
};

Tables buildTables() {
    Tables t;
    for (int i = 0; i <= kCurveSize; ++i) {
        const double volts = kMaxVolts * static_cast<double>(i) / static_cast<double>(kCurveSize);
        t.rawCurrent[static_cast<size_t>(i)] = solveCurrent(volts);
    }

    // Reference current at 0 VU, integrated with the same quadrature used for
    // every other sine level so that r(0 VU) is exactly 1.
    double sum = 0.0;
    for (int k = 0; k < kQuadraturePoints; ++k) {
        const double theta = (static_cast<double>(k) + 0.5) *
                             (1.57079632679489661923 / kQuadraturePoints);
        const double volts = kReferencePeakVolts * std::sin(theta);
        sum += lookupLine(t.rawCurrent.data(), kCurveSize, volts);
    }
    t.currentAtZeroVu = sum / static_cast<double>(kQuadraturePoints);

    for (int i = 0; i <= kCurveSize; ++i) {
        t.normalizedCurrent[static_cast<size_t>(i)] =
            t.rawCurrent[static_cast<size_t>(i)] / t.currentAtZeroVu;
    }

    for (int i = 0; i < kLevelCount; ++i) {
        const double level = kLevelMinDb + static_cast<double>(i) * kLevelStepDb;
        const double peakVolts = kReferencePeakVolts * std::pow(10.0, level / 20.0);
        t.uByLevel[static_cast<size_t>(i)] =
            meanSineCurrent(t.normalizedCurrent.data(), peakVolts);
    }
    return t;
}

const Tables& tables() {
    static const Tables t = buildTables();
    return t;
}

} // namespace

double voltsPerUnitForReference(float referenceDbfs) {
    return kReferenceRmsVolts / std::pow(10.0, static_cast<double>(referenceDbfs) / 20.0);
}

double normalizedCurrentForLevelDb(double levelDb) {
    if (!std::isfinite(levelDb))
        return 0.0;
    const Tables& t = tables();
    const double clamped = std::clamp(levelDb, kLevelMinDb, kLevelMaxDb);
    const double pos = (clamped - kLevelMinDb) / kLevelStepDb;
    const int idx = std::min(static_cast<int>(pos), kLevelCount - 2);
    const double frac = pos - static_cast<double>(idx);
    return t.uByLevel[static_cast<size_t>(idx)] +
           frac * (t.uByLevel[static_cast<size_t>(idx + 1)] - t.uByLevel[static_cast<size_t>(idx)]);
}

double levelDbFromNormalizedCurrent(double normalizedCurrent) {
    const Tables& t = tables();
    if (!std::isfinite(normalizedCurrent) || normalizedCurrent <= t.uByLevel.front())
        return kLevelMinDb;
    if (normalizedCurrent >= t.uByLevel.back())
        return kLevelMaxDb;

    const auto it = std::lower_bound(t.uByLevel.begin(), t.uByLevel.end(), normalizedCurrent);
    const int hi = static_cast<int>(it - t.uByLevel.begin());
    if (hi <= 0)
        return kLevelMinDb;
    const int lo = hi - 1;
    const double u0 = t.uByLevel[static_cast<size_t>(lo)];
    const double u1 = t.uByLevel[static_cast<size_t>(hi)];
    const double frac = (u1 > u0) ? (normalizedCurrent - u0) / (u1 - u0) : 0.0;
    return kLevelMinDb + (static_cast<double>(lo) + frac) * kLevelStepDb;
}

void normalizedCurrentFromBlock(const float* data,
                                unsigned int frames,
                                unsigned int channels,
                                double voltsPerUnit,
                                double& outL,
                                double& outR) {
    outL = 0.0;
    outR = 0.0;
    if (!data || frames == 0 || channels == 0)
        return;

    const Tables& t = tables();
    double sumL = 0.0;
    double sumR = 0.0;
    for (unsigned int i = 0; i < frames; ++i) {
        const float rawL = data[static_cast<size_t>(i) * channels];
        const float rawR = (channels > 1) ? data[static_cast<size_t>(i) * channels + 1] : rawL;
        sumL += lookupLine(t.normalizedCurrent.data(), kCurveSize,
                           std::abs(static_cast<double>(rawL)) * voltsPerUnit);
        sumR += lookupLine(t.normalizedCurrent.data(), kCurveSize,
                           std::abs(static_cast<double>(rawR)) * voltsPerUnit);
    }
    const double invFrames = 1.0 / static_cast<double>(frames);
    outL = sumL * invFrames;
    outR = sumR * invFrames;
}

} // namespace VuMeterModel

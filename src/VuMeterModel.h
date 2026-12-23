#pragma once

// Physical VU meter front end: full-wave copper-oxide bridge + series resistance.
//
// Per conducting half-cycle two cells are in series:
//     i * R + 2 * V0 * ln(1 + i / Is) = |v|
// with V0 = n * kT/q.  The current table is generated from this implicit
// equation at startup; it is not hand-tuned lookup data.
//
// Electrical calibration (n = 2, T = 300 K):
//     Z_in(0 VU) = 7500 ohm, p_eff(0 VU) = 1.20
// The mechanical movement is a separate linear second-order system in current.
// Printed scale geometry stays owned by each skin's VUMeterScaleTable.
namespace VuMeterModel {

// 0 VU: 1 mW in 600 ohm = +4 dBu = 1.228 V RMS sine at 1 kHz.
inline constexpr double kReferenceRmsVolts = 1.228;
inline constexpr double kReferencePeakVolts = kReferenceRmsVolts * 1.4142135623730951;

// Calibrated copper-oxide bridge model (two cells per half-cycle).
inline constexpr double kThermalVoltage = 0.025852; // kT/q at 300 K
inline constexpr double kIdeality = 2.0;
inline constexpr double kCellSlopeVolts = kIdeality * kThermalVoltage; // ~51.70 mV
inline constexpr double kSaturationCurrent = 8.1175e-6;              // A
inline constexpr double kSeriesResistance = 5762.8;                  // ohm

// Virtual volts per unit of normalized digital sample (full-scale amplitude).
double voltsPerUnitForReference(float referenceDbfs);

// Normalized mean rectified current for a sine peak voltage / VU level.
// 1.0 corresponds to the current at 0 VU.
double normalizedCurrentForLevelDb(double levelDb);
double levelDbFromNormalizedCurrent(double normalizedCurrent);

// Mean normalized current over one interleaved block. Averages the physical
// current, not the RMS, so complex waveforms see the rectifier curve.
void normalizedCurrentFromBlock(const float* data,
                                unsigned int frames,
                                unsigned int channels,
                                double voltsPerUnit,
                                double& outL,
                                double& outR);

} // namespace VuMeterModel

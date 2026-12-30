#pragma once

#include <QPair>
#include <QVector>

// Data-driven scale mapping: VU (dB) -> needle angle (degrees).
//
// The default table values represent the built-in calibration shipped with the app.
// External skin packages provide tables through SkinManager.

using VUMeterScaleTable = QVector<QPair<float, float>>;

// Physical/level bounds accepted from untrusted skin input. The rectifier
// lookup table covers this same range; anything outside is rejected.
inline constexpr float kScaleMinLevelDb = -60.0f;
inline constexpr float kScaleMaxLevelDb = 24.0f;
inline constexpr int kMaxScaleTablePoints = 4096;

VUMeterScaleTable builtInDefaultScaleTable();

// Returns a strictly level-sorted, finite, monotonic table inside the
// supported range. Sparse anchor tables (2-4 points) are densified at
// integer dB steps interpolating in voltage. Invalid input falls back to
// the built-in table. Runs in bounded time and memory for any input.
VUMeterScaleTable sanitizeScaleTable(VUMeterScaleTable table);

float vuToAngleDeg(float vuDb, const VUMeterScaleTable& table);

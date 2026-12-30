#pragma once

#include <QtGlobal>
#include <QPixmap>

#include <cmath>

// Skin data types are intentionally lightweight and data-focused.
// Skin packages are loaded from disk by SkinManager.

struct VUMeterCalibration {
    int minAngle;
    int minLevel;
    int zeroAngle;
    int zeroLevel;
    int maxAngle;
    int maxLevel;

    int pivotX;
    int pivotY;

    qreal mobilityNeg;
    qreal mobilityPos;
};

inline VUMeterCalibration defaultVUMeterCalibration() {
    VUMeterCalibration c;
    c.minAngle = -47;
    c.minLevel = -20;
    c.zeroAngle = 20;
    c.zeroLevel = 0;
    c.maxAngle = 47;
    c.maxLevel = 3;
    c.pivotX = 310;
    c.pivotY = 362;
    c.mobilityNeg = 0.05;
    c.mobilityPos = 0.10;
    return c;
}

// Validates calibration fields coming from untrusted skin.json/ini.
inline bool calibrationRangeOk(int v, int lo, int hi) {
    return v >= lo && v <= hi;
}

inline bool calibrationLevelsValid(const VUMeterCalibration& c) {
    constexpr int kMinDb = -60;
    constexpr int kMaxDb = 24;
    if (!calibrationRangeOk(c.minLevel, kMinDb, kMaxDb) ||
        !calibrationRangeOk(c.zeroLevel, kMinDb, kMaxDb) ||
        !calibrationRangeOk(c.maxLevel, kMinDb, kMaxDb)) {
        return false;
    }
    return c.minLevel < c.maxLevel && c.zeroLevel >= c.minLevel && c.zeroLevel <= c.maxLevel;
}

inline bool calibrationAnglesValid(const VUMeterCalibration& c) {
    const auto angleOk = [](int a) { return calibrationRangeOk(a, -180, 180); };
    return angleOk(c.minAngle) && angleOk(c.zeroAngle) && angleOk(c.maxAngle) &&
           c.minAngle != c.maxAngle;
}

inline bool calibrationPivotValid(const VUMeterCalibration& c) {
    return calibrationRangeOk(c.pivotX, -16384, 32768) &&
           calibrationRangeOk(c.pivotY, -16384, 32768);
}

inline bool calibrationMobilityValid(const VUMeterCalibration& c) {
    const auto mobilityOk = [](qreal m) { return std::isfinite(m) && m > 0.0 && m <= 10.0; };
    return mobilityOk(c.mobilityNeg) && mobilityOk(c.mobilityPos);
}

inline bool isValidVUMeterCalibration(const VUMeterCalibration& c) {
    return calibrationLevelsValid(c) && calibrationAnglesValid(c) &&
           calibrationPivotValid(c) && calibrationMobilityValid(c);
}

struct VUMeterSkin {
    QPixmap face;
    QPixmap needle;
    QPixmap cap;

    VUMeterCalibration calib;
};

struct VUSkinPackage {
    bool isStereo = false; // false = single meter, true = double meter

    // Single meter
    VUMeterSkin single;

    // Stereo meters
    VUMeterSkin left;
    VUMeterSkin right;
};

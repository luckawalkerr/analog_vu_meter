#include "SafePath.h"
#include "VUMeterScale.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <cmath>
#include <cstdio>
#include <limits>

namespace {
int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

void checkSanitizeBoundaries() {
    const VUMeterScaleTable def = builtInDefaultScaleTable();
    check(sanitizeScaleTable({{-1e30f, 0.0f}, {1e30f, 90.0f}}).size() >= 2, "huge level span falls back safely");
    check(sanitizeScaleTable({{std::numeric_limits<float>::quiet_NaN(), 0.0f}, {0.0f, 10.0f}}) == def,
          "NaN level falls back to default");
    check(sanitizeScaleTable({{0.0f, std::numeric_limits<float>::infinity()}, {1.0f, 10.0f}}) == def,
          "infinite angle falls back to default");
    check(sanitizeScaleTable({}).size() >= 2, "empty table falls back to default");
    check(sanitizeScaleTable({{-10.0f, 0.0f}, {0.0f, 5.0f}, {5.0f, 1.0f}, {10.0f, 10.0f}}) == def,
          "non-monotonic angles fall back to default");

    VUMeterScaleTable tooMany;
    tooMany.reserve(kMaxScaleTablePoints + 1);
    for (int i = 0; i <= kMaxScaleTablePoints; ++i)
        tooMany.push_back({-60.0f + static_cast<float>(i) * 0.01f, static_cast<float>(i)});
    check(sanitizeScaleTable(tooMany) == def, "table over max points falls back to default");

    const VUMeterScaleTable sparse = sanitizeScaleTable({{-20.0f, -47.0f}, {0.0f, 18.0f}, {3.0f, 47.0f}});
    check(sparse.size() >= 20 && sparse.size() <= 30, "sparse anchors densify in bounded size");
    bool originalKept = false;
    for (const auto& p : sparse)
        originalKept = originalKept || (p.first == 0.0f && p.second == 18.0f);
    check(originalKept, "densify keeps printed anchors");
}

void checkPathContainment() {
    QTemporaryDir root;
    check(root.isValid(), "temp dir for path containment");
    if (!root.isValid())
        return;
    const QString base = root.filePath(QStringLiteral("skin"));
    const QString outside = root.filePath(QStringLiteral("outside"));
    check(QDir().mkpath(base) && QDir().mkpath(outside), "create containment dirs");
    const QString linkPath = base + QStringLiteral("/escape.png");
    check(QFile::link(outside, linkPath), "create escaping symlink");
    check(!resolvePathUnderDir(QDir(base), QStringLiteral("escape.png"), nullptr),
          "symlink escaping skin dir is rejected");
    const QString insideFile = base + QStringLiteral("/inside.png");
    QFile f(insideFile);
    check(f.open(QIODevice::WriteOnly) && f.write("x") == 1, "create inside file");
    f.close();
    check(resolvePathUnderDir(QDir(base), QStringLiteral("inside.png"), nullptr),
          "regular inside file is accepted");
}


} // namespace

int main() {
    const VUMeterScaleTable table = builtInDefaultScaleTable();
    check(table.size() >= 2, "default table has entries");
    check(near(vuToAngleDeg(-20.0f, table), -47.0f), "-20 VU -> -47 deg");
    check(near(vuToAngleDeg(0.0f, table), 18.0f), "0 VU -> 18 deg");
    check(near(vuToAngleDeg(3.0f, table), 47.0f), "+3 VU -> 47 deg");
    check(near(vuToAngleDeg(-1.0f, table), 9.0f), "-1 VU -> 9 deg");
    check(near(vuToAngleDeg(-30.0f, table), -47.0f), "below range clamps left");
    check(near(vuToAngleDeg(5.0f, table), 47.0f), "above range clamps right");
    checkSanitizeBoundaries();
    checkPathContainment();
    return failures == 0 ? 0 : 1;
}

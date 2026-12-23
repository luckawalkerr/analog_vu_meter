#include "VUMeterScale.h"

#include <cmath>
#include <cstdio>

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
    return failures == 0 ? 0 : 1;
}

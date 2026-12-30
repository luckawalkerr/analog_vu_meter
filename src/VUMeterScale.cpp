#include "VUMeterScale.h"

#include <algorithm>
#include <cmath>

namespace {

bool inScaleRange(float level) {
    return std::isfinite(level) && level >= kScaleMinLevelDb && level <= kScaleMaxLevelDb;
}

VUMeterScaleTable densifyAnchors(const VUMeterScaleTable& anchors) {
    VUMeterScaleTable dense;
    dense.reserve(256);
    for (int i = 0; i + 1 < anchors.size(); ++i) {
        const float l0 = anchors[i].first;
        const float a0 = anchors[i].second;
        const float l1 = anchors[i + 1].first;
        const float a1 = anchors[i + 1].second;
        if (i == 0)
            dense.push_back(anchors[i]);
        const double v0 = std::pow(10.0, l0 / 20.0);
        const double v1 = std::pow(10.0, l1 / 20.0);
        // Integer steps avoid float precision stalls and cap iterations by
        // the validated dB range.
        const float firstStep = std::floor(l0) + 1.0f;
        for (int step = static_cast<int>(firstStep); static_cast<float>(step) < l1; ++step) {
            const float level = static_cast<float>(step);
            const double t = (std::pow(10.0, level / 20.0) - v0) / (v1 - v0);
            dense.push_back({level, static_cast<float>(a0 + t * (a1 - a0))});
        }
        dense.push_back(anchors[i + 1]);
    }
    return dense;
}

} // namespace

VUMeterScaleTable builtInDefaultScaleTable() {
    return {{-20, -47},
            {-10, -34},
            {-7, -25},
            {-6, -21},
            {-5, -16},
            {-4, -11},
            {-3, -5},
            {-2, 2},
            {-1, 9},
            {0, 18},
            {1, 27},
            {2, 38},
            {3, 47}};
}

VUMeterScaleTable filterFiniteInRange(VUMeterScaleTable table) {
    table.erase(std::remove_if(table.begin(), table.end(),
                               [](const auto& p) {
                                   return !std::isfinite(p.first) || !std::isfinite(p.second) ||
                                          !inScaleRange(p.first);
                               }),
                table.end());
    return table;
}

VUMeterScaleTable sortAndDedupeLevels(VUMeterScaleTable table) {
    std::sort(table.begin(), table.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    VUMeterScaleTable out;
    out.reserve(table.size());
    for (const auto& p : table) {
        if (out.isEmpty() || p.first > out.last().first)
            out.push_back(p);
    }
    return out;
}

bool anglesAreMonotonic(const VUMeterScaleTable& table) {
    bool increasing = true;
    bool decreasing = true;
    for (int i = 1; i < table.size(); ++i) {
        increasing = increasing && table[i].second > table[i - 1].second;
        decreasing = decreasing && table[i].second < table[i - 1].second;
    }
    return increasing || decreasing;
}

VUMeterScaleTable sanitizeScaleTable(VUMeterScaleTable table) {
    if (table.size() > kMaxScaleTablePoints)
        return builtInDefaultScaleTable();

    const VUMeterScaleTable out = sortAndDedupeLevels(filterFiniteInRange(std::move(table)));
    if (out.size() < 2 || !anglesAreMonotonic(out))
        return builtInDefaultScaleTable();

    // Imported AIMP skins carry only the min/zero/max anchors. Densify sparse
    // tables at 1 dB steps, interpolating in voltage (10^(L/20)) between the
    // printed anchors so the printed ticks stay fixed.
    if (out.size() > 4)
        return out;
    const VUMeterScaleTable dense = densifyAnchors(out);
    if (dense.size() < 2 || dense.size() > kMaxScaleTablePoints)
        return builtInDefaultScaleTable();
    return dense;
}

float vuToAngleDeg(float vuDb, const VUMeterScaleTable& table) {
    if (table.isEmpty() || !std::isfinite(vuDb)) {
        return 0.0f;
    }

    // Clamp to table range
    if (vuDb <= table.first().first) {
        return table.first().second;
    }
    if (vuDb >= table.last().first) {
        return table.last().second;
    }

    // Find segment
    for (int i = 0; i < table.size() - 1; ++i) {
        const float v0 = table[i].first;
        const float a0 = table[i].second;
        const float v1 = table[i + 1].first;
        const float a1 = table[i + 1].second;
        if (!(v1 > v0))
            continue;

        if (vuDb >= v0 && vuDb <= v1) {
            const float t = (vuDb - v0) / (v1 - v0);
            return a0 + t * (a1 - a0);
        }
    }

    return table.last().second;
}

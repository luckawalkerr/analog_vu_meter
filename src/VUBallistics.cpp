#include "VUBallistics.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr float kFrequencyHz = 2.1f;
constexpr float kDamping = 0.81f;
constexpr float kMaxStepSeconds = 0.005f;
constexpr float kPi = 3.14159265358979323846f;
} // namespace

VUBallistics::VUBallistics(float initialDeflection)
    : value_(initialDeflection), velocity_(0.0f) {}

void VUBallistics::reset(float deflection) {
    value_ = deflection;
    velocity_ = 0.0f;
}

float VUBallistics::process(float targetDeflection, float dtSeconds) {
    if (!std::isfinite(dtSeconds))
        dtSeconds = 0.000001f;
    dtSeconds = std::clamp(dtSeconds, 0.000001f, 1.0f);

    const float omega = 2.0f * kPi * kFrequencyHz;
    const float omegaSq = omega * omega;

    const int steps = std::max(1, static_cast<int>(std::ceil(dtSeconds / kMaxStepSeconds)));
    const float stepDt = dtSeconds / static_cast<float>(steps);

    for (int i = 0; i < steps; ++i) {
        const float acceleration = omegaSq * (targetDeflection - value_) -
                                   2.0f * kDamping * omega * velocity_;
        velocity_ += acceleration * stepDt;
        value_ += velocity_ * stepDt;
    }

    return value_;
}

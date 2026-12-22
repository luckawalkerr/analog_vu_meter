
#include "VUBallistics.h"

#include <algorithm>
#include <cmath>

VUBallistics::VUBallistics(float initialDb) 
    : value_(initialDb), velocity_(0.0f) {}

void VUBallistics::reset(float valueDb) {
    value_ = valueDb;
    velocity_ = 0.0f;
}

void VUBallistics::setMobility(float mobilityPos, float mobilityNeg) {
    if (!std::isfinite(mobilityPos) || !std::isfinite(mobilityNeg))
        return;
    const float mPos = std::clamp(mobilityPos, 0.01f, 1.0f);
    const float mNeg = std::clamp(mobilityNeg, 0.01f, 1.0f);

    freqPos_ = std::clamp(2.00f * std::sqrt(mPos / 0.10f), 0.8f, 6.0f);
    freqNeg_ = std::clamp(1.85f * std::sqrt(mNeg / 0.05f), 0.7f, 5.5f);

    dampPos_ = std::clamp(0.81f - 0.08f * std::log10(mPos / 0.10f), 0.65f, 1.05f);
    dampNeg_ = std::clamp(0.92f - 0.06f * std::log10(mNeg / 0.05f), 0.75f, 1.15f);
}

float VUBallistics::process(float targetDb, float dtSeconds, float minVu) {
    if (!std::isfinite(dtSeconds))
        dtSeconds = 0.000001f;
    dtSeconds = std::clamp(dtSeconds, 0.000001f, 1.0f);

    const bool isFalling = (targetDb < value_);
    const float freq = isFalling ? freqNeg_ : freqPos_;
    const float damp = isFalling ? dampNeg_ : dampPos_;

    const float omega = 2.0f * 3.14159265358979323846f * freq;
    const float omegaSq = omega * omega;

    const float maxStep = 0.005f;
    int steps = std::max(1, static_cast<int>(std::ceil(dtSeconds / maxStep)));
    float stepDt = dtSeconds / static_cast<float>(steps);

    for (int i = 0; i < steps; ++i) {
        float acceleration = omegaSq * (targetDb - value_) - 2.0f * damp * omega * velocity_;
        velocity_ += acceleration * stepDt;
        value_ += velocity_ * stepDt;
    }

    if (value_ <= minVu && velocity_ < 0.0f) {
        value_ = minVu;
        velocity_ = 0.0f;
    }

    return value_;
}

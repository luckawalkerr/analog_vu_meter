#pragma once

// Linear second-order movement in normalized coil current (1.0 = 0 VU).
// ANSI/IEC dynamics: 2.1 Hz resonance, zeta 0.81 gives ~1.3% overshoot and
// 99% settling near 305 ms for a step.
class VUBallistics final {
  public:
    explicit VUBallistics(float initialDeflection = 0.0f);

    float process(float targetDeflection, float dtSeconds);
    void reset(float deflection);

  private:
    float value_;
    float velocity_;
};


#pragma once

class VUBallistics final {
  public:
    explicit VUBallistics(float initialDb = -20.0f);

    float process(float targetDb, float dtSeconds, float minVu = -20.0f);
    void reset(float valueDb);
    void setMobility(float mobilityPos, float mobilityNeg);

  private:
    float value_;
    float velocity_;
    float freqPos_ = 2.00f;
    float dampPos_ = 0.81f;
    float freqNeg_ = 1.85f;
    float dampNeg_ = 0.92f;
};
